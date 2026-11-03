// Bluetooth (A2DP) -> FM transmitter, ESP32 only, no RF chip.
//
//   phone --A2DP--> ESP32 --APLL FM--> GPIO16 -> low-pass filter -> wire antenna
//
// Console: USB serial (115200 baud) or Bluetooth serial from a phone app; type "help".
#include <Arduino.h>
#include <Preferences.h>
#include <math.h>

#include <algorithm>

#include "BluetoothA2DPSink.h"
#include "button.h"
#include "config.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_core_dump.h"
#include "esp_ota_ops.h"
#include "esp_task_wdt.h"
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
  bool vol_fixed;  // ignore the phone's volume slider (full level; the radio's knob sets loudness)
  bool agc;        // automatic level control
  bool hf;         // treble (pre-emphasis) limiter
  bool rds;        // RDS station name + song title (uses the quieter 114 kHz engine)
  String ps;       // RDS station name, up to 8 characters
  uint16_t pi;     // RDS programme identification code
} g_set;

// ---- settings in flash ---------------------------------------------------------
// Writing flash stalls the transmitter for a few ms (an audible click), so most
// changes are saved when the music pauses, or 20 s after the last change at the latest.
static bool g_save_due = false;
static uint32_t g_save_ms = 0;

static void save_settings() {
  prefs.putFloat("mhz", g_set.mhz);
  prefs.putFloat("dev", g_set.dev_khz);
  prefs.putFloat("gain", g_set.gain);
  prefs.putInt("drive", g_set.drive);
  prefs.putBool("stereo", g_set.stereo);
  prefs.putBool("volfixed", g_set.vol_fixed);
  prefs.putBool("agc", g_set.agc);
  prefs.putBool("hf", g_set.hf);
  prefs.putBool("rds", g_set.rds);
  prefs.putString("ps", g_set.ps);
  prefs.putUShort("pi", g_set.pi);
  g_save_due = false;
}
static void request_save() {
  g_save_due = true;
  g_save_ms = millis();
}

// (isKey avoids NOT_FOUND error logs on the first boot; values are range-checked so a
// bad value in flash can't take the transmitter out of the band)
static float load_float(const char *key, float def, float lo, float hi) {
  if (!prefs.isKey(key)) return def;
  const float v = prefs.getFloat(key, def);
  return isfinite(v) && v >= lo && v <= hi ? v : def;
}
static bool load_bool(const char *key, bool def) { return prefs.isKey(key) ? prefs.getBool(key, def) : def; }

static void load_settings() {
  g_set.mhz = load_float("mhz", FM_DEFAULT_MHZ, FM_MIN_MHZ, FM_MAX_MHZ);
  g_set.dev_khz = load_float("dev", MAX_DEV_KHZ_DEFAULT, 5, 75);
  g_set.gain = load_float("gain", GAIN_DEFAULT, 0, 8);
  g_set.drive = prefs.isKey("drive") ? prefs.getInt("drive", RF_DRIVE_DEFAULT) : RF_DRIVE_DEFAULT;
  if (g_set.drive < 0 || g_set.drive > 3) g_set.drive = RF_DRIVE_DEFAULT;
  g_set.stereo = load_bool("stereo", false);
  g_set.vol_fixed = load_bool("volfixed", true);
  g_set.agc = load_bool("agc", true);
  g_set.hf = load_bool("hf", true);
  g_set.rds = load_bool("rds", false);
  g_set.ps = prefs.isKey("ps") ? prefs.getString("ps") : String("BT-FM");
  g_set.pi = prefs.isKey("pi") ? prefs.getUShort("pi", 0x3BF0) : 0x3BF0;
  if (fm_check_frequency(g_set.mhz, g_set.dev_khz)) g_set.mhz = FM_DEFAULT_MHZ;
}

// ---- restart records: why did it restart while nobody was watching? ------------
struct BootInfo {
  esp_reset_reason_t reason;
  String note;  // set by our own restarts, e.g. "transmitter stalled"
  uint32_t starts, crashes, watchdogs, dips;
  char fw[9];  // first 8 hex digits of this firmware's ELF SHA-256
  bool have_crash;
  uint32_t crash_start;  // which start found the crash record
  String crash_task, crash_fw;
  uint32_t crash_pc;
  uint32_t crash_bt[8];
  uint8_t crash_depth;
  bool crash_corrupted;
} g_boot;

static const char *reason_text(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "reset pin";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "CRASH";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT: return "WATCHDOG";
    case ESP_RST_BROWNOUT: return "POWER DIP (brownout)";
    default: return "other";
  }
}

static uint32_t bump(const char *key) {
  const uint32_t v = prefs.getUInt(key, 0) + 1;
  prefs.putUInt(key, v);
  return v;
}

// Runs once at boot, before the transmitter starts (so its flash writes can't click).
static void record_boot() {
  g_boot.reason = esp_reset_reason();
  char sha[17] = {0};
  esp_ota_get_app_elf_sha256(sha, sizeof sha);
  memcpy(g_boot.fw, sha, 8);
  g_boot.fw[8] = 0;
  // the counters start again with every newly flashed firmware
  if (!prefs.isKey("fw") || prefs.getString("fw") != g_boot.fw) {
    prefs.putString("fw", g_boot.fw);
    for (const char *k : {"starts", "crashes", "wdogs", "dips"}) prefs.putUInt(k, 0);
  }
  g_boot.starts = bump("starts");
  g_boot.crashes = prefs.getUInt("crashes", 0);
  g_boot.watchdogs = prefs.getUInt("wdogs", 0);
  g_boot.dips = prefs.getUInt("dips", 0);
  if (prefs.isKey("why")) {
    g_boot.note = prefs.getString("why");
    prefs.remove("why");
  }
  const esp_reset_reason_t r = g_boot.reason;
  const bool crashed = r == ESP_RST_PANIC, wdt = r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT;
  if (crashed) g_boot.crashes = bump("crashes");
  if (wdt || g_boot.note.length()) g_boot.watchdogs = bump("wdogs");
  if (r == ESP_RST_BROWNOUT) g_boot.dips = bump("dips");

  // A crash or watchdog leaves a core dump in flash; keep its summary in NVS so it
  // survives later power cycles (the car) until someone types 'crash'.
  if (crashed || wdt) {
    esp_core_dump_summary_t *sum = new esp_core_dump_summary_t;
    if (esp_core_dump_get_summary(sum) == ESP_OK) {
      prefs.putUInt("cr_start", g_boot.starts);
      prefs.putString("cr_task", String(sum->exc_task).substring(0, 15));
      prefs.putString("cr_fw", String((const char *)sum->app_elf_sha256).substring(0, 8));
      prefs.putUInt("cr_pc", sum->exc_pc);
      const uint8_t depth = std::min<uint32_t>(sum->exc_bt_info.depth, 8);
      prefs.putBytes("cr_bt", sum->exc_bt_info.bt, depth * sizeof(uint32_t));
      prefs.putUChar("cr_depth", depth);
      prefs.putBool("cr_bad", sum->exc_bt_info.corrupted);
    }
    delete sum;
  }
  g_boot.have_crash = prefs.isKey("cr_pc");
  if (g_boot.have_crash) {
    g_boot.crash_start = prefs.getUInt("cr_start", 0);
    g_boot.crash_task = prefs.getString("cr_task");
    g_boot.crash_fw = prefs.getString("cr_fw");
    g_boot.crash_pc = prefs.getUInt("cr_pc", 0);
    g_boot.crash_depth = prefs.getUChar("cr_depth", 0);
    prefs.getBytes("cr_bt", g_boot.crash_bt, sizeof g_boot.crash_bt);
    g_boot.crash_corrupted = prefs.getBool("cr_bad", false);
  }
}

static void print_restarts(Print &out) {
  out.printf("last start: %s%s%s; since this firmware (%s) was flashed: %u starts, %u crashes, %u watchdog "
             "restarts, %u power dips\n",
             reason_text(g_boot.reason), g_boot.note.length() ? " - " : "", g_boot.note.c_str(), g_boot.fw,
             g_boot.starts, g_boot.crashes, g_boot.watchdogs, g_boot.dips);
  if (g_boot.have_crash)
    out.printf("a crash record is stored (start #%u, task '%s'); type 'crash' for details\n", g_boot.crash_start,
               g_boot.crash_task.c_str());
}

static void print_crash(Print &out) {
  if (!g_boot.have_crash) {
    out.println("no crash recorded");
    return;
  }
  out.printf("crash found at start #%u: task '%s', PC 0x%08x, firmware %s%s\n", g_boot.crash_start,
             g_boot.crash_task.c_str(), g_boot.crash_pc, g_boot.crash_fw.c_str(),
             g_boot.crash_fw == g_boot.fw ? " (the one running now)" : " (an OLDER firmware)");
  out.print("backtrace:");
  for (int i = 0; i < g_boot.crash_depth; i++) out.printf(" 0x%08x", g_boot.crash_bt[i]);
  out.println(g_boot.crash_corrupted ? " (may be corrupted)" : "");
  out.println("decode on the laptop with that firmware's ELF:\n"
              "  ~/.platformio/packages/toolchain-xtensa-esp32/bin/xtensa-esp32-elf-addr2line -pfiaC -e "
              "firmware.elf <addresses>");
}

// ---- Bluetooth callbacks (run on core 0) ----------------------------------
// Audio arrives twice per packet: raw (before the library's volume stage) and after
// it. Only one of the two is sent on, depending on the 'volume' setting.
static volatile bool g_vol_fixed = true;
static volatile int16_t g_raw_peak = 0;  // what the phone sent (diagnostics)
static void on_raw_audio(const uint8_t *data, uint32_t len) {
  const int16_t *p = (const int16_t *)data;
  int16_t pk = g_raw_peak;
  for (uint32_t i = 0; i < len / 2; i++) {
    const int16_t v = p[i] < 0 ? (p[i] == -32768 ? 32767 : -p[i]) : p[i];
    if (v > pk) pk = v;
  }
  g_raw_peak = pk;
  if (g_vol_fixed) fm_push_audio(p, len / 4);
}
static void on_audio(const uint8_t *data, uint32_t len) {
  if (!g_vol_fixed) fm_push_audio((const int16_t *)data, len / 4);
}
static void on_rate(uint16_t rate) { fm_set_source_rate(rate); }
static volatile bool g_link_lost = false;  // set from the BT task, handled by the console
static void on_conn(esp_a2d_connection_state_t state, void *) {
  const bool was_connected = g_connected;
  g_connected = (state == ESP_A2D_CONNECTION_STATE_CONNECTED);
  // Safety net: the 114 kHz engine keeps the shared analog bus busy, which may upset
  // Bluetooth. If a working link drops in stereo/RDS mode, run mono until music plays
  // again. (Failed reconnect attempts to an absent phone also report "disconnected";
  // those must not count.)
  if (was_connected && state == ESP_A2D_CONNECTION_STATE_DISCONNECTED && (fm_stereo() || fm_rds()))
    g_link_lost = true;
  Serial.printf("[bt] %s\n", a2dp.to_str(state));
}

// Song title and artist from the phone (AVRCP), for the RDS RadioText. Title and
// artist arrive as separate callbacks; the console builds the text once they settle.
static portMUX_TYPE g_meta_mux = portMUX_INITIALIZER_UNLOCKED;
static char g_title[100], g_artist[100];
static volatile uint32_t g_meta_ms = 0;  // when metadata last changed (0 = nothing new)
static void on_metadata(uint8_t id, const uint8_t *text) {
  char *dst = id == ESP_AVRC_MD_ATTR_TITLE ? g_title : (id == ESP_AVRC_MD_ATTR_ARTIST ? g_artist : nullptr);
  if (!dst) return;
  portENTER_CRITICAL(&g_meta_mux);
  strlcpy(dst, (const char *)text, sizeof g_title);
  portEXIT_CRITICAL(&g_meta_mux);
  g_meta_ms = millis() | 1;
}
static String g_rt_manual;  // 'rds text ...' overrides the song title until cleared

static void update_radiotext() {
  if (g_rt_manual.length()) {
    fm_rds_set_text(g_rt_manual.c_str());
    return;
  }
  char title[100], artist[100], text[204];
  portENTER_CRITICAL(&g_meta_mux);
  memcpy(title, g_title, sizeof title);
  memcpy(artist, g_artist, sizeof artist);
  portEXIT_CRITICAL(&g_meta_mux);
  if (artist[0] && title[0])
    snprintf(text, sizeof text, "%s - %s", artist, title);
  else
    snprintf(text, sizeof text, "%s", title[0] ? title : artist);
  fm_rds_set_text(text);
}

static void bt_name(char *buf, size_t size, float mhz) { snprintf(buf, size, "%s %.1f", BT_NAME_PREFIX, mhz); }

static bool g_fast_suspended = false;  // stereo/RDS paused after a lost link (not saved)

static const char *mode_name() {
  return fm_stereo() ? (fm_rds() ? "STEREO + RDS" : "STEREO") : (fm_rds() ? "mono + RDS" : "mono");
}

static void print_mode(Print &out) {
  out.printf("%s: on air %.3f MHz, +/-%.0f kHz deviation\n", mode_name(), fm_on_air_mhz(), fm_deviation_khz());
}

static void set_stereo_saved(bool on, Print &out) {
  g_fast_suspended = false;
  fm_set_rds(g_set.rds);
  fm_set_stereo(on);
  g_set.stereo = on;
  save_settings();  // the mode switch interrupts the signal anyway
  print_mode(out);
}

static void set_rds_saved(bool on, Print &out) {
  g_fast_suspended = false;
  fm_set_stereo(g_set.stereo);
  fm_set_rds(on);
  g_set.rds = on;
  save_settings();
  print_mode(out);
}

static void print_rds(Print &out) {
  char ps[9], text[65];
  uint16_t pi;
  fm_rds_get(ps, text, &pi);
  out.printf("RDS %s%s: name \"%s\", PI %04X, text \"%s\"%s\n", g_set.rds ? "on" : "off",
             g_fast_suspended && g_set.rds ? " (paused until music plays)" : "", ps, pi, text,
             g_rt_manual.length() ? " (fixed with 'rds text')" : "");
}

// ---- console ---------------------------------------------------------------
static void print_help(Print &out) {
  out.println(
      "commands:\n"
      "  status | s          transmitter / Bluetooth / buffer status\n"
      "  freq <MHz>          set carrier, e.g. 'freq 107.9' (saved)\n"
      "  stereo on|off       experimental FM stereo (quieter: +/-19 kHz) or mono (saved)\n"
      "  rds on|off          station name + song title on the radio's display (saved);\n"
      "                      like stereo it needs the quieter +/-19 kHz mode\n"
      "  rds name <text>     RDS station name, up to 8 characters (saved)\n"
      "  rds text [<text>]   fixed RDS text instead of the song title; no text = song titles\n"
      "  rds pi <hex>        RDS programme code, e.g. 'rds pi 3BF0' (saved)\n"
      "  volume fixed|phone  fixed: ignore the phone's volume slider, set loudness on the radio\n"
      "                      (less hiss; default). phone: follow the slider (saved)\n"
      "  agc on|off          automatic level control: lifts quiet tracks up to +12 dB (saved)\n"
      "  hf on|off           treble limiter: loud cymbals/'s' sounds no longer duck the music (saved)\n"
      "  dev <kHz>           max deviation 5..75 (saved, default 75)\n"
      "  gain <x>            input gain 0..8 (saved, default 1.0)\n"
      "  drive <0..3>        RF pin drive strength (saved, default 3)\n"
      "  tone [on|off|Hz]    test tone instead of Bluetooth; in stereo it plays LEFT only\n"
      "  rf                  on-chip check: carrier frequency + modulation depth\n"
      "  demod               measure the deviation of whatever is on air (<50 Hz content)\n"
      "  crash               details of the last recorded crash, if any\n"
      "  play|pause|next|prev  control the phone's music\n"
      "  j                   all settings and live values as one JSON line (companion app)\n"
      "BOOT button: 1 press play/pause, 2 next track, 3 previous, 4 RDS on/off,\n"
      "             hold 1 s (LED blinks) test tone, hold 3 s (LED flickers) stereo/mono");
}

static float db(float x) { return x > 0 ? 20 * log10f(x) : -99.0f; }

// ---- companion app -----------------------------------------------------------
// The app polls 'j' a few times a second and gets everything on one line.
static void json_str(Print &out, const char *key, const char *v) {
  out.printf(",\"%s\":\"", key);
  for (const unsigned char *p = (const unsigned char *)v; *p; p++) {
    if (*p == '"' || *p == '\\') {
      out.write('\\');
      out.write(*p);
    } else if (*p < 0x20) {
      out.printf("\\u%04x", *p);
    } else {
      out.write(*p);
    }
  }
  out.write('"');
}

static void print_json(Print &out) {
  const FmStats s = fm_read_stats(false);
  const FmMeter m = fm_read_meter();
  char ps[9], text[65], title[100], artist[100];
  uint16_t pi;
  fm_rds_get(ps, text, &pi);
  portENTER_CRITICAL(&g_meta_mux);
  memcpy(title, g_title, sizeof title);
  memcpy(artist, g_artist, sizeof artist);
  portEXIT_CRITICAL(&g_meta_mux);
  title[sizeof title - 1] = artist[sizeof artist - 1] = 0;
  out.printf("{\"v\":1,\"fw\":\"%s\",\"up\":%lu", g_boot.fw, (unsigned long)(millis() / 1000));
  // transmitter
  out.printf(",\"mhz\":%.2f,\"air\":%.3f,\"st\":%d,\"rds\":%d,\"want_st\":%d,\"want_rds\":%d,\"paused\":%d",
             g_set.mhz, s.carrier_mhz, s.stereo, s.rds, g_set.stereo, g_set.rds, g_fast_suspended);
  out.printf(",\"maxdev\":%.1f,\"dev\":%.1f,\"share\":%.2f,\"gain\":%.2f,\"drive\":%d,\"tone\":%d", g_set.dev_khz,
             fm_deviation_khz(), fm_audio_share(), g_set.gain, g_set.drive, fm_tone_on());
  out.printf(",\"vol_fixed\":%d,\"agc\":%d,\"hf\":%d", g_set.vol_fixed, g_set.agc, g_set.hf);
  // RDS
  json_str(out, "ps", ps);
  json_str(out, "ps_set", g_set.ps.c_str());
  out.printf(",\"pi\":\"%04X\"", pi);
  json_str(out, "rt", text);
  json_str(out, "rt_fixed", g_rt_manual.c_str());
  out.printf(",\"groups\":%u", s.rds_groups);
  // Bluetooth and music
  out.printf(",\"bt\":%d,\"play\":%d,\"rate\":%u,\"btvol\":%d", g_connected, s.playing, s.src_rate,
             a2dp.get_volume());
  json_str(out, "title", title);
  json_str(out, "artist", artist);
  // levels (dB) since the last 'j'
  out.printf(",\"peak\":%.1f,\"agc_db\":%.1f,\"lim_db\":%.1f,\"hf_db\":%.1f", db(m.peak), db(s.agc_gain),
             db(m.min_gain), db(m.min_hf_gain));
  // health
  out.printf(",\"buf_ms\":%.0f,\"ppm\":%.0f,\"under\":%u,\"drop\":%u,\"resync\":%u,\"resync_music\":%u",
             s.src_rate ? s.fill * 1000.0f / s.src_rate : 0.0f, s.trim_ppm, s.underruns, s.overflows, s.late,
             s.late_playing);
  out.printf(",\"heap\":%u,\"starts\":%u,\"crashes\":%u,\"wdogs\":%u,\"dips\":%u,\"crash\":%d",
             (unsigned)esp_get_free_heap_size(), g_boot.starts, g_boot.crashes, g_boot.watchdogs, g_boot.dips,
             g_boot.have_crash);
  json_str(out, "reset", reason_text(g_boot.reason));
  json_str(out, "note", g_boot.note.c_str());
  out.print("}\n");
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
  out.printf("FM %.3f MHz %s, deviation %.0f kHz, gain %.2f, drive %d%s\n", s.carrier_mhz, mode_name(),
             fm_deviation_khz(), g_set.gain, g_set.drive, fm_tone_on() ? "  [TEST TONE]" : "");
  out.printf("bluetooth: %s, %s, source %u Hz; phone volume slider %s (BT volume %d/127)\n",
             g_connected ? "connected" : "waiting for a phone", s.playing ? "streaming" : "idle", s.src_rate,
             g_set.vol_fixed ? "ignored" : "followed", a2dp.get_volume());
  out.printf("buffer %u samples (%.0f ms), drift trim %+.0f ppm, underruns %u, dropped %u\n", s.fill,
             s.fill * 1000.0f / s.src_rate, s.trim_ppm, s.underruns, s.overflows);
  const float raw = g_raw_peak / 32768.0f;
  g_raw_peak = 0;
  out.printf("level peak %.1f dBFS (phone sent %.1f dBFS); AGC %s %+.1f dB; limiter %.1f dB, treble limiter %s %.1f dB\n",
             db(s.peak), db(raw), g_set.agc ? "on" : "off", db(s.agc_gain), db(s.min_gain), g_set.hf ? "on" : "off",
             db(s.min_hf_gain));
  out.printf("memory free %u bytes (lowest since boot %u)\n", (unsigned)esp_get_free_heap_size(),
             (unsigned)esp_get_minimum_free_heap_size());
  out.printf("modulator %.0f samples/s, work avg %.1f / max %.1f us of %.1f us, write jitter max %.1f us\n", rate,
             s.work_avg_us, s.work_max_us, 1e6f / (s.stereo ? 114000 : MOD_RATE_HZ), s.lag_max_us);
  out.printf("late writes >5us %.0f/s, >20us %.1f/s (compensated), write section max %.1f us\n", s.late5 / secs,
             s.late20 / secs, s.wsec_max_us);
  if (s.fast) out.printf("%u RDS groups sent; ", s.rds_groups);
  if (s.fast)
    out.printf("stereo slots skipped %.0f/s (to stay phase-locked), producer underruns %.0f/s, resyncs %u "
               "(%u during music)\n",
               s.skips / secs, s.mpx_underruns / secs, s.late, s.late_playing);
  else
    out.printf("byte crossings %.0f/s (uncancelled %.0f/s), resyncs %u (%u during music)\n", s.crossings / secs,
               s.residuals / secs, s.late, s.late_playing);
  print_rds(out);
  print_restarts(out);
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
  // 80% of full deviation, times the audio's share of the multiplex in stereo/RDS mode.
  // In stereo the tone is left-only, so the 4 ms windows see only M = L/2.
  const float expect = fm_audio_share() * (fm_stereo() ? 0.4f : 0.8f) * fm_deviation_khz();
  out.printf("10 Hz test tone: deviation %+.1f / %+.1f kHz (expected +/-%.1f kHz)\n", hi / 1e3, lo / 1e3, expect);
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

// A whole, finite number ("nan", "inf" and "12abc" are refused).
static bool parse_num(const char *s, float &v) {
  if (!s) return false;
  char *end;
  v = strtof(s, &end);
  return end != s && *end == 0 && isfinite(v);
}

// "on"/"off" style switch; returns false if arg is neither.
static bool parse_switch(const char *arg, const char *on_word, const char *off_word, bool &v) {
  if (!arg) return false;
  String a(arg);
  a.toLowerCase();
  if (a == on_word || a == "on" || a == "1") v = true;
  else if (a == off_word || a == "off" || a == "0") v = false;
  else return false;
  return true;
}

// Runs one command; replies go to `out` (USB serial or the phone).
static void handle_line(char *line, Print &out) {
  char *cmd = strtok(line, " \t");
  char *arg = strtok(nullptr, " \t");
  char *rest = strtok(nullptr, "");  // everything after the second word
  while (rest && (*rest == ' ' || *rest == '\t')) rest++;
  if (!cmd) return;
  String c(cmd);
  c.toLowerCase();
  float v = 0;
  bool b = false;
  if (c == "help" || c == "h" || c == "?") {
    print_help(out);
  } else if (c == "status" || c == "s") {
    print_status(out);
  } else if (c == "freq" || c == "f") {
    if (!parse_num(arg, v)) {
      out.println("usage: freq <MHz>, e.g. 'freq 107.9'");
    } else if (const char *why = fm_check_frequency(v, g_set.dev_khz)) {
      out.printf("can't use %.2f MHz: %s\n", v, why);
    } else {
      fm_set_frequency(v);
      g_set.mhz = v;
      save_settings();  // retuning interrupts the signal anyway
      char name[32];
      bt_name(name, sizeof name, v);
      esp_bt_dev_set_device_name(name);
      out.printf("now on %.3f MHz%s; Bluetooth name \"%s\" (paired phones may show the old name for a while)\n",
                 fm_on_air_mhz(), fm_stereo() ? " (stereo centre)" : "", name);
    }
  } else if (c == "dev" || c == "d") {
    if (!parse_num(arg, v)) {
      out.println("usage: dev <kHz>, 5..75");
    } else {
      const float khz = constrain(v, 5.0f, 75.0f);
      if (const char *why = fm_check_frequency(g_set.mhz, khz)) {
        out.printf("can't use %.0f kHz at %.2f MHz: %s\n", khz, g_set.mhz, why);
      } else {
        g_set.dev_khz = khz;
        fm_set_deviation_khz(khz);
        request_save();
        out.printf("deviation %.0f kHz\n", khz);
      }
    }
  } else if (c == "gain" || c == "g") {
    if (!parse_num(arg, v)) {
      out.println("usage: gain <x>, 0..8");
    } else {
      g_set.gain = constrain(v, 0.0f, 8.0f);
      fm_set_gain(g_set.gain);
      request_save();
      out.printf("gain %.2f\n", g_set.gain);
    }
  } else if (c == "drive") {
    if (!parse_num(arg, v)) {
      out.println("usage: drive <0..3>");
    } else {
      g_set.drive = constrain((int)v, 0, 3);
      fm_set_drive(g_set.drive);
      request_save();
      out.printf("drive %d\n", g_set.drive);
    }
  } else if (c == "volume" || c == "vol") {
    if (!parse_switch(arg, "fixed", "phone", b)) {
      out.printf("phone volume slider is %s; use 'volume fixed' or 'volume phone'\n",
                 g_set.vol_fixed ? "ignored (fixed)" : "followed (phone)");
    } else {
      g_set.vol_fixed = g_vol_fixed = b;
      request_save();
      out.println(b ? "volume fixed: full level always, set loudness with the radio's knob"
                    : "volume phone: the phone's volume slider sets the level (lower = more hiss)");
    }
  } else if (c == "agc") {
    if (!parse_switch(arg, "on", "off", b)) {
      out.printf("agc is %s; use 'agc on' or 'agc off'\n", g_set.agc ? "on" : "off");
    } else {
      g_set.agc = b;
      fm_set_agc(b);
      request_save();
      out.printf("automatic level control %s\n", b ? "on" : "off");
    }
  } else if (c == "hf") {
    if (!parse_switch(arg, "on", "off", b)) {
      out.printf("treble limiter is %s; use 'hf on' or 'hf off'\n", g_set.hf ? "on" : "off");
    } else {
      g_set.hf = b;
      fm_set_hf_limiter(b);
      request_save();
      out.printf("treble limiter %s\n", b ? "on" : "off (whole-signal limiter only, as before)");
    }
  } else if (c == "tone" || c == "t") {
    String a = arg ? String(arg) : String("on");
    a.toLowerCase();
    if (a == "off" || a == "0") {
      fm_set_tone(0, 0);
    } else {
      // "tone", "tone on" -> 1 kHz; "tone 440" -> 440 Hz
      fm_set_tone(parse_num(arg, v) && v >= 20 && v <= 15000 ? v : 1000, 0.5f);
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
  } else if (c == "rds") {
    String a = arg ? String(arg) : String("");
    a.toLowerCase();
    if (a == "on" || a == "off") {
      set_rds_saved(a == "on", out);
      if (a == "on") out.println("(like stereo: about 12 dB quieter than mono, turn the radio up)");
    } else if ((a == "name" || a == "ps") && rest && *rest) {
      g_set.ps = String(rest).substring(0, 24);  // UTF-8; cut to 8 characters when sent
      fm_rds_set_ps(g_set.ps.c_str());
      request_save();
      print_rds(out);
    } else if (a == "text" || a == "rt") {
      g_rt_manual = rest ? String(rest) : String("");
      update_radiotext();
      print_rds(out);
    } else if (a == "pi") {
      char *end = nullptr;
      const long v = rest && *rest ? strtol(rest, &end, 16) : -1;
      if (v < 0 || v > 0xFFFF || (end && *end)) {
        out.println("usage: rds pi <hex>, e.g. 'rds pi 3BF0'");
      } else {
        g_set.pi = (uint16_t)v;
        fm_rds_set_pi(g_set.pi);
        request_save();
        print_rds(out);
      }
    } else {
      print_rds(out);
      out.println("use: rds on|off, rds name <text>, rds text [<text>], rds pi <hex>");
    }
  } else if (c == "btscan") {
    // Diagnostic: while waiting for a phone, Bluetooth listens for pairing/connections
    // (page + inquiry scans); the radio's calibration then holds the analog bus for up to
    // ~0.5 ms. Connected phones turn scanning off by themselves.
    bool on = true;
    if (!parse_switch(arg, "on", "off", on)) {
      out.println("usage: btscan on|off  (off = invisible to phones until restart)");
    } else {
      esp_bt_gap_set_scan_mode(on ? ESP_BT_CONNECTABLE : ESP_BT_NON_CONNECTABLE,
                               on ? ESP_BT_GENERAL_DISCOVERABLE : ESP_BT_NON_DISCOVERABLE);
      out.printf("Bluetooth scanning %s\n", on ? "on (visible, connectable)" : "off");
    }
  } else if (c == "bus") {
    float worst = 0;
    const float avg = fm_measure_bus_write_us(500, &worst);
    out.printf("analog bus write from core 0: avg %.2f us, worst %.1f us (500 writes)\n", avg, worst);
  } else if (c == "rf") {
    rf_check(out);
  } else if (c == "demod") {
    demod_check(out);
  } else if (c == "crash") {
    print_crash(out);
  } else if (c == "j" || c == "json") {
    print_json(out);
  } else if (c == "play" || c == "pause" || c == "next" || c == "prev") {
    if (!g_connected) {
      out.println("no phone connected");
    } else {
      if (c == "play") a2dp.play();
      else if (c == "pause") a2dp.pause();
      else if (c == "next") a2dp.next();
      else a2dp.previous();
      out.printf("%s sent to the phone\n", c.c_str());
    }
  } else {
    out.println("unknown command, type 'help'");
  }
}

// ---- BOOT button -------------------------------------------------------------
static void on_gesture(Gesture g) {
  switch (g) {
    case Gesture::Single:
    case Gesture::Double:
    case Gesture::Triple:
      if (!g_connected) {
        Serial.println("[button] no phone connected");
      } else if (g == Gesture::Double) {
        Serial.println("[button] next track");
        a2dp.next();
      } else if (g == Gesture::Triple) {
        Serial.println("[button] previous track");
        a2dp.previous();
      } else if (a2dp.get_audio_state() == ESP_A2D_AUDIO_STATE_STARTED) {
        Serial.println("[button] pause");
        a2dp.pause();
      } else {
        Serial.println("[button] play");
        a2dp.play();
      }
      break;
    case Gesture::Quad:
      Serial.print("[button] RDS ");
      set_rds_saved(!g_set.rds, Serial);
      break;
    case Gesture::Hold:
      fm_set_tone(fm_tone_on() ? 0 : 1000, 0.5f);
      Serial.println(fm_tone_on() ? "[button] test tone on" : "[button] test tone off");
      break;
    case Gesture::LongHold:
      Serial.print("[button] ");
      set_stereo_saved(!fm_stereo(), Serial);
      break;
    default:
      break;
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

  // Watchdogs. (1) If the transmitter stops producing samples for 3 s, restart cleanly
  // (and say why at the next start). (2) If this task itself hangs for 8 s, the task
  // watchdog restarts the chip and leaves a core dump.
  esp_task_wdt_init(8, true);
  esp_task_wdt_add(nullptr);
  uint32_t last_samples = fm_samples_out(), progress_ms = millis();

  char line[160];
  size_t len = 0;
  ButtonDecoder btn;
  uint32_t blink_ms = 0, reconnect_at = 0, playing_since = 0;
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
    char pl[160];
    while (spp_console_read_line(pl, sizeof pl)) {
      if (strcmp(pl, "j") != 0) Serial.printf("[spp] > %s\n", pl);  // (the app polls 'j' constantly)
      handle_line(pl, spp_out());
      spp_out().flush();
    }
    if (g_link_lost) {
      g_link_lost = false;
      Serial.println("[bt] link lost in stereo/RDS mode -> mono until music plays again; reconnecting");
      fm_set_stereo(false);
      fm_set_rds(false);
      g_fast_suspended = true;
      reconnect_at = millis() + 1500;
    }
    if (g_fast_suspended && fm_playing()) {  // music again for 2 s: back to the saved mode
      if (!playing_since) playing_since = millis() | 1;
      if (millis() - playing_since > 2000) {
        g_fast_suspended = false;
        fm_set_stereo(g_set.stereo);
        fm_set_rds(g_set.rds);
        Serial.print("[bt] music is playing again -> ");
        print_mode(Serial);
      }
    } else {
      playing_since = 0;
    }
    // new song title: wait until title and artist have both arrived
    if (g_meta_ms && millis() - g_meta_ms > 300) {
      g_meta_ms = 0;
      update_radiotext();
      char ps[9], text[65];
      uint16_t pi;
      fm_rds_get(ps, text, &pi);
      Serial.printf("[rds] text \"%s\"\n", text);
    }
    if (reconnect_at && (int32_t)(millis() - reconnect_at) >= 0) {  // phone dropped us; call it back
      reconnect_at = 0;
      if (!g_connected) a2dp.reconnect();
    }
    const uint32_t now = millis();
    on_gesture(btn.update(!digitalRead(BUTTON_PIN), now));

    // LED: solid = connected, blinking = test tone. While BOOT is held: off, then
    // blinking after 1 s (let go: test tone), flickering after 3 s (let go: stereo/mono).
    const uint32_t held = btn.held_ms(now);
    if (held >= ButtonDecoder::kLongHoldMs) {
      digitalWrite(LED_PIN, (now / 60) & 1);
    } else if (held >= ButtonDecoder::kHoldMs) {
      digitalWrite(LED_PIN, (now / 250) & 1);
    } else if (held > 0) {
      digitalWrite(LED_PIN, LOW);
    } else if (fm_tone_on()) {
      if (now - blink_ms > 250) {
        blink_ms = now;
        digitalWrite(LED_PIN, !digitalRead(LED_PIN));
      }
    } else {
      digitalWrite(LED_PIN, g_connected);
    }

    if (g_save_due && (!fm_playing() || now - g_save_ms > 20000)) save_settings();

    const uint32_t samples = fm_samples_out();
    if (samples != last_samples) {
      last_samples = samples;
      progress_ms = now;
    } else if (now - progress_ms > 3000) {
      Serial.println("[watchdog] the transmitter stopped for 3 s -> restarting");
      prefs.putString("why", "transmitter stalled");
      Serial.flush();
      esp_restart();
    }
    esp_task_wdt_reset();
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

void setup() {
  xTaskCreatePinnedToCore(console_task, "console", 6144, nullptr, 2, nullptr, 0);
  while (!g_console_ready) delay(1);
  pinMode(LED_PIN, OUTPUT);
  pinMode(BUTTON_PIN, INPUT_PULLUP);

  prefs.begin("btfm", false);
  record_boot();
  load_settings();
  g_vol_fixed = g_set.vol_fixed;
  fm_set_agc(g_set.agc);
  fm_set_hf_limiter(g_set.hf);
  fm_rds_set_ps(g_set.ps.c_str());
  fm_rds_set_pi(g_set.pi);

  char name[32];
  bt_name(name, sizeof name, g_set.mhz);
  a2dp.set_stream_reader(on_audio, false);  // we consume PCM ourselves; no I2S
  a2dp.set_raw_stream_reader(on_raw_audio);
  a2dp.set_sample_rate_callback(on_rate);
  a2dp.set_on_connection_state_changed(on_conn);
  a2dp.set_avrc_metadata_attribute_mask(ESP_AVRC_MD_ATTR_TITLE | ESP_AVRC_MD_ATTR_ARTIST);
  a2dp.set_avrc_metadata_callback(on_metadata);
  a2dp.set_task_core(0);  // core 1 belongs to the FM modulator
  a2dp.start(name, true);  // true = reconnect to the last phone automatically
  spp_console_begin("BT-FM console");  // phone control over Bluetooth serial

  fm_begin(g_set.mhz, g_set.dev_khz, g_set.gain, g_set.drive, g_set.stereo);  // carrier is on
  fm_set_rds(g_set.rds);
  g_rf_ready = true;

  Serial.printf("\nBT-FM ready: Bluetooth name \"%s\", carrier %.1f MHz on GPIO%d. Type 'help'.\n", name,
                fm_frequency_mhz(), RF_PIN);
  print_restarts(Serial);

  // Must be last: the modulator busy-loops on core 1 at high priority, so this
  // (Arduino setup/loop) task never runs again once it starts.
  fm_run();
}

void loop() { vTaskDelete(nullptr); }
