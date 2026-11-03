// Bluetooth (A2DP) -> FM transmitter, ESP32 only, no RF chip.
//
//   phone --A2DP--> ESP32 --APLL FM--> GPIO16 -> low-pass filter -> wire antenna
//
// Console: USB serial (115200 baud) or Bluetooth serial from a phone app; type "help".
#include <Arduino.h>
#include <Preferences.h>

#include <algorithm>

#include "BluetoothA2DPSink.h"
#include "config.h"
#include "fm_tx.h"
#include "rf_meter.h"
#include "spp_console.h"

// The library's default output drives I2S. We consume PCM through the stream
// reader instead, and this no-op output guarantees the library never touches the
// I2S peripheral (which shares the APLL with our transmitter).
class NullOutput : public BluetoothA2DPOutput {
 public:
  bool begin() override { return true; }
  size_t write(const uint8_t *, size_t len) override { return len; }
  void end() override {}
  void set_sample_rate(int) override {}
  void set_output_active(bool) override {}
};
static NullOutput null_output;
static BluetoothA2DPSink a2dp(null_output);
static Preferences prefs;
static volatile bool g_connected = false;
static volatile bool g_rf_ready = false;  // RF pin configured; the PCNT meter may attach

struct Settings {
  float mhz, dev_khz, gain;
  int drive;
  bool stereo;
} g_set;

static void save_settings() {
  prefs.putFloat("mhz", g_set.mhz);
  prefs.putFloat("dev", g_set.dev_khz);
  prefs.putFloat("gain", g_set.gain);
  prefs.putInt("drive", g_set.drive);
  prefs.putBool("stereo", g_set.stereo);
}

// ---- Bluetooth callbacks (run on core 0) ----------------------------------
static volatile int16_t g_raw_peak = 0;  // before the library's volume stage (diagnostics)
static void on_raw_audio(const uint8_t *data, uint32_t len) {
  const int16_t *p = (const int16_t *)data;
  int16_t pk = g_raw_peak;
  for (uint32_t i = 0; i < len / 2; i++) {
    const int16_t v = p[i] < 0 ? (p[i] == -32768 ? 32767 : -p[i]) : p[i];
    if (v > pk) pk = v;
  }
  g_raw_peak = pk;
}
static void on_audio(const uint8_t *data, uint32_t len) { fm_push_audio((const int16_t *)data, len / 4); }
static void on_rate(uint16_t rate) { fm_set_source_rate(rate); }
static volatile bool g_stereo_fallback = false;  // set from the BT task, handled by the console
static void on_conn(esp_a2d_connection_state_t state, void *) {
  g_connected = (state == ESP_A2D_CONNECTION_STATE_CONNECTED);
  // Safety net: stereo keeps the shared analog bus busy, which may upset Bluetooth.
  // If the link drops while in stereo, go back to mono so the phone can reconnect.
  if (state == ESP_A2D_CONNECTION_STATE_DISCONNECTED && fm_stereo()) g_stereo_fallback = true;
  Serial.printf("[bt] %s\n", a2dp.to_str(state));
}

static void set_stereo_saved(bool on, Print &out) {
  fm_set_stereo(on);
  g_set.stereo = on;
  save_settings();
  out.printf("%s: on air %.3f MHz, +/-%.0f kHz deviation\n", on ? "STEREO (experimental)" : "mono",
             fm_on_air_mhz(), fm_deviation_khz());
}

// ---- console ---------------------------------------------------------------
static void print_help(Print &out) {
  out.println(
      "commands:\n"
      "  status | s          transmitter / Bluetooth / buffer status\n"
      "  freq <MHz>          set carrier, e.g. 'freq 107.9' (saved)\n"
      "  stereo on|off       experimental FM stereo (quieter: +/-19 kHz) or mono (saved);\n"
      "                      BOOT held 1.5 s toggles it too\n"
      "  dev <kHz>           max deviation 5..75 (saved, default 75)\n"
      "  gain <x>            input gain 0..8 (saved, default 1.0)\n"
      "  drive <0..3>        RF pin drive strength (saved, default 3)\n"
      "  tone [on|off|Hz]    test tone instead of Bluetooth (BOOT short press = 1 kHz);\n"
      "                      in stereo mode it plays in the LEFT channel only\n"
      "  rf                  on-chip check: carrier frequency + modulation depth\n"
      "  demod               measure the deviation of whatever is on air (<50 Hz content)\n");
}

static void print_status(Print &out) {
  FmStats s = fm_read_stats();
  static uint64_t last_out = 0;
  static uint32_t last_ms = 0;
  const uint32_t now = millis();
  const float rate = last_ms ? (s.samples_out - last_out) * 1000.0f / (now - last_ms) : 0;
  const float secs = last_ms ? (now - last_ms) / 1000.0f : 1;
  last_out = s.samples_out;
  last_ms = now;
  out.printf("FM %.3f MHz %s, deviation %.0f kHz, gain %.2f, drive %d%s\n", s.carrier_mhz,
             s.stereo ? "STEREO (experimental)" : "mono", fm_deviation_khz(), g_set.gain, g_set.drive,
             fm_tone_on() ? "  [TEST TONE]" : "");
  out.printf("bluetooth: %s, %s, source %u Hz\n", g_connected ? "connected" : "waiting for a phone",
                s.playing ? "streaming" : "idle", s.src_rate);
  out.printf("buffer %u samples (%.0f ms), drift trim %+.0f ppm, underruns %u, dropped %u\n", s.fill,
                s.fill * 1000.0f / s.src_rate, s.trim_ppm, s.underruns, s.overflows);
  const float raw = g_raw_peak / 32768.0f;
  g_raw_peak = 0;
  out.printf("level peak %.1f dBFS (phone sent %.1f dBFS, BT volume %d/127), limiter %.1f dB\n",
                s.peak > 0 ? 20 * log10f(s.peak) : -99.0f, raw > 0 ? 20 * log10f(raw) : -99.0f, a2dp.get_volume(),
                20 * log10f(s.min_gain));
  out.printf("memory free %u bytes (lowest since boot %u)\n", (unsigned)esp_get_free_heap_size(),
             (unsigned)esp_get_minimum_free_heap_size());
  out.printf("modulator %.0f samples/s, work avg %.1f / max %.1f us of %.1f us, write jitter max %.1f us\n",
                rate, s.work_avg_us, s.work_max_us, 1e6f / (s.stereo ? 114000 : MOD_RATE_HZ), s.lag_max_us);
  out.printf("late writes >5us %.0f/s, >20us %.1f/s (compensated), write section max %.1f us\n",
                s.late5 / secs, s.late20 / secs, s.wsec_max_us);
  if (s.stereo)
    out.printf("stereo slots skipped %.0f/s (to stay phase-locked), producer underruns %.0f/s, resyncs %u\n",
               s.skips / secs, s.mpx_underruns / secs, s.late);
  else
    out.printf("byte crossings %.0f/s (uncancelled %.0f/s), resyncs %u\n", s.crossings / secs,
               s.residuals / secs, s.late);
}

static void rf_check(Print &out) {
  const double nominal = fm_on_air_mhz() * 1e6;
  const double carrier = rf_measure_carrier_hz(1000, nominal);
  out.printf("carrier on GPIO%d: %.4f MHz (expected %.4f MHz, error %+.1f kHz)\n", RF_PIN, carrier / 1e6,
                nominal / 1e6, (carrier - nominal) / 1e3);

  // Modulation check: 10 Hz tone at 80% and a crude FM demodulator (4 ms frequency windows).
  const bool had_tone = fm_tone_on();
  fm_set_tone(10, 0.8f);
  delay(400);
  static float w[150];
  const int n = rf_measure_windows(w, 150, 4000, nominal);
  std::sort(w, w + n);
  const float lo = w[n * 2 / 100], hi = w[n * 98 / 100];
  // mono: 80% of full deviation. stereo: the tone is left-only, so the 4 ms windows see
  // only M = L/2, scaled by the 90% audio share of the multiplex.
  const float expect = fm_stereo() ? 0.9f * 0.4f * fm_deviation_khz() : 0.8f * fm_deviation_khz();
  out.printf("10 Hz test tone: deviation %+.1f / %+.1f kHz (expected +/-%.1f kHz)\n", hi / 1e3, lo / 1e3,
                expect);
  const bool ok = fabs(carrier - nominal) < 5e3 && fabsf(hi / 1e3f - expect) < 0.1f * expect &&
                  fabsf(-lo / 1e3f - expect) < 0.1f * expect;
  out.println(ok ? "RF check PASS" : "RF check FAIL");
  if (had_tone)
    fm_set_tone(1000, 0.5f);
  else
    fm_set_tone(0, 0);
}

// Demodulate whatever is on air right now (only meaningful for content below ~50 Hz,
// since each window averages 4 ms).
static void demod_check(Print &out) {
  const double nominal = fm_on_air_mhz() * 1e6;
  static float w[250];
  const int n = rf_measure_windows(w, 250, 4000, nominal);
  std::sort(w, w + n);
  out.printf("on-air deviation over 1 s: %+.1f / %+.1f kHz (2nd/98th percentile), median %+.1f kHz\n",
                w[n * 98 / 100] / 1e3, w[n * 2 / 100] / 1e3, w[n / 2] / 1e3);
}

// Runs one command; replies go to `out` (USB serial or the phone).
static void handle_line(char *line, Print &out) {
  char *cmd = strtok(line, " \t");
  char *arg = strtok(nullptr, " \t");
  if (!cmd) return;
  String c(cmd);
  c.toLowerCase();
  if (c == "help" || c == "h" || c == "?") {
    print_help(out);
  } else if (c == "status" || c == "s") {
    print_status(out);
  } else if ((c == "freq" || c == "f") && arg) {
    const float mhz = atof(arg);
    const char *why = fm_check_frequency(mhz, g_set.dev_khz);
    if (why) {
      out.printf("can't use %.2f MHz: %s\n", mhz, why);
    } else {
      fm_set_frequency(mhz);
      g_set.mhz = mhz;
      save_settings();
      out.printf("now on %.3f MHz%s (Bluetooth name updates after a reboot)\n", fm_on_air_mhz(),
                 fm_stereo() ? " (stereo centre)" : "");
    }
  } else if ((c == "dev" || c == "d") && arg) {
    const float khz = constrain(atof(arg), 5.0f, 75.0f);
    if (const char *why = fm_check_frequency(g_set.mhz, khz)) {
      out.printf("can't use %.0f kHz at %.2f MHz: %s\n", khz, g_set.mhz, why);
    } else {
      g_set.dev_khz = khz;
      fm_set_deviation_khz(khz);
      save_settings();
      out.printf("deviation %.0f kHz\n", khz);
    }
  } else if ((c == "gain" || c == "g") && arg) {
    g_set.gain = constrain(atof(arg), 0.0f, 8.0f);
    fm_set_gain(g_set.gain);
    save_settings();
    out.printf("gain %.2f\n", g_set.gain);
  } else if (c == "drive" && arg) {
    g_set.drive = constrain(atoi(arg), 0, 3);
    fm_set_drive(g_set.drive);
    save_settings();
    out.printf("drive %d\n", g_set.drive);
  } else if (c == "tone" || c == "t") {
    String a = arg ? String(arg) : String("on");
    a.toLowerCase();
    if (a == "off" || a == "0") {
      fm_set_tone(0, 0);
    } else {
      const float hz = atof(arg ? arg : "");  // "tone", "tone on" -> 1 kHz; "tone 440" -> 440 Hz
      fm_set_tone(hz >= 20 && hz <= 15000 ? hz : 1000, 0.5f);
    }
    out.println(fm_tone_on() ? "test tone on (Bluetooth muted)" : "test tone off");
  } else if (c == "stereo" || c == "mono") {
    bool on = (c == "stereo");
    if (c == "stereo" && arg) on = !(String(arg) == "off" || String(arg) == "0");
    if (c == "stereo" && !arg) {
      out.printf("%s; use 'stereo on' or 'stereo off'\n", fm_stereo() ? "stereo" : "mono");
    } else {
      set_stereo_saved(on, out);
      if (on) out.println("(about 12 dB quieter than mono: turn the radio up; check its STEREO light)");
    }
  } else if (c == "bus") {
    float worst = 0;
    const float avg = fm_measure_bus_write_us(500, &worst);
    out.printf("analog bus write from core 0: avg %.2f us, worst %.1f us (500 writes)\n", avg, worst);
  } else if (c == "rf") {
    rf_check(out);
  } else if (c == "demod") {
    demod_check(out);
  } else {
    out.println("unknown command, type 'help'");
  }
}

static volatile bool g_console_ready = false;

static void console_task(void *) {
  // Started first and on core 0 so the UART and PCNT interrupts land on core 0,
  // away from the modulator.
  Serial.begin(115200);
  g_console_ready = true;
  while (!g_rf_ready) vTaskDelay(1);
  rf_meter_begin(RF_PIN);
  char line[64];
  size_t len = 0;
  bool btn_prev = true;
  uint32_t btn_ms = 0, blink_ms = 0, reconnect_at = 0;
  for (;;) {
    while (Serial.available()) {
      const int ch = Serial.read();
      if (ch == '\r' || ch == '\n') {
        if (len) {
          line[len] = 0;
          Serial.println();
          handle_line(line, Serial);
          len = 0;
        }
      } else if (len < sizeof(line) - 1) {
        line[len++] = (char)ch;
        Serial.write((char)ch);
      }
    }
    // commands from the phone (Bluetooth serial)
    char pl[64];
    while (spp_console_read_line(pl, sizeof pl)) {
      Serial.printf("[spp] > %s\n", pl);
      handle_line(pl, spp_out());
      spp_out().flush();
    }
    if (g_stereo_fallback) {
      g_stereo_fallback = false;
      Serial.println("[bt] link lost while in stereo -> switching back to mono, reconnecting");
      set_stereo_saved(false, Serial);
      reconnect_at = millis() + 1500;
    }
    if (reconnect_at && (int32_t)(millis() - reconnect_at) >= 0) {  // phone dropped us; call it back
      reconnect_at = 0;
      if (!g_connected) a2dp.reconnect();
    }
    // BOOT button: short press = 1 kHz test tone on/off, hold 1.5 s = stereo/mono
    const bool btn = digitalRead(BUTTON_PIN);
    if (!btn && btn_prev) btn_ms = millis();  // pressed
    if (btn && !btn_prev) {                   // released
      const uint32_t held = millis() - btn_ms;
      if (held >= 1500) {
        Serial.print("[button] ");
        set_stereo_saved(!fm_stereo(), Serial);
      } else if (held >= 30) {
        fm_set_tone(fm_tone_on() ? 0 : 1000, 0.5f);
        Serial.println(fm_tone_on() ? "[button] test tone on" : "[button] test tone off");
      }
    }
    btn_prev = btn;
    // LED: solid = connected, blinking = test tone
    if (fm_tone_on()) {
      if (millis() - blink_ms > 250) {
        blink_ms = millis();
        digitalWrite(LED_PIN, !digitalRead(LED_PIN));
      }
    } else {
      digitalWrite(LED_PIN, g_connected);
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

void setup() {
  xTaskCreatePinnedToCore(console_task, "console", 6144, nullptr, 2, nullptr, 0);
  while (!g_console_ready) delay(1);
  pinMode(LED_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  prefs.begin("btfm", false);
  // (isKey avoids NOT_FOUND error logs on the first boot)
  g_set.mhz = prefs.isKey("mhz") ? prefs.getFloat("mhz") : FM_DEFAULT_MHZ;
  g_set.dev_khz = prefs.isKey("dev") ? prefs.getFloat("dev") : MAX_DEV_KHZ_DEFAULT;
  g_set.gain = prefs.isKey("gain") ? prefs.getFloat("gain") : GAIN_DEFAULT;
  g_set.drive = prefs.isKey("drive") ? prefs.getInt("drive") : RF_DRIVE_DEFAULT;
  g_set.stereo = prefs.isKey("stereo") ? prefs.getBool("stereo") : false;
  if (fm_check_frequency(g_set.mhz, g_set.dev_khz)) g_set.mhz = FM_DEFAULT_MHZ;

  char name[32];
  snprintf(name, sizeof name, "%s %.1f", BT_NAME_PREFIX, g_set.mhz);
  a2dp.set_stream_reader(on_audio, false);  // we consume PCM ourselves; no I2S
  a2dp.set_raw_stream_reader(on_raw_audio);
  a2dp.set_sample_rate_callback(on_rate);
  a2dp.set_on_connection_state_changed(on_conn);
  a2dp.set_task_core(0);  // core 1 belongs to the FM modulator
  a2dp.start(name, true);  // true = reconnect to the last phone automatically
  spp_console_begin("BT-FM console");  // phone control over Bluetooth serial

  fm_begin(g_set.mhz, g_set.dev_khz, g_set.gain, g_set.drive, g_set.stereo);  // carrier is on
  g_rf_ready = true;

  Serial.printf("\nBT-FM ready: Bluetooth name \"%s\", carrier %.1f MHz on GPIO%d. Type 'help'.\n", name,
                fm_frequency_mhz(), RF_PIN);

  // Must be last: the modulator busy-loops on core 1 at high priority, so this
  // (Arduino setup/loop) task never runs again once it starts.
  fm_run();
}

void loop() { vTaskDelete(nullptr); }
