// FM modulator: retunes the ESP32's audio PLL (APLL) many times per second.
//
// RF path: APLL (o_div = 0, VCO 350..432 MHz, /4) -> EMAC_CLK_OUT -> GPIO16.
//   f = 40 MHz * (4 + sdm2 + frac/65536) / 4, so one frac LSB = 152.59 Hz and
//   +/-75 kHz deviation is about +/-491 LSB.
//
// Two modes, both running on core 1:
//
// MONO (default, full loudness): one update per 44.1 kHz audio sample, +/-75 kHz.
//   Hardware quirk: frac lives in two analog-bus registers (DSDM1:DSDM0), each
//   write takes ~3.3 us, and the half-written value really does reach the VCO.
//   Whenever the high byte changes we use three writes whose two intermediate
//   states are equally far above and below the target, so their phase errors
//   cancel. Anything left over is carried into later samples by error feedback.
//
// STEREO (experimental): a real FM-stereo multiplex signal, updated at 114 kHz
//   (6 x the 19 kHz pilot): 0.9 * (M + S * sin(38 kHz)) + 0.1 * pilot. At 8.8 us
//   per update (a write takes ~5.4 us with Bluetooth on) there is only time for ONE
//   register write, so the swing must stay
//   inside the low byte: +/-125 LSB = +/-19 kHz deviation (about 12 dB quieter
//   than mono), and the carrier sits on the nearest centre with low byte 0x80
//   (up to +/-19.5 kHz from the set frequency).
#include "fm_tx.h"

#include <Arduino.h>
#include <math.h>

#include <atomic>

#include "config.h"
#include "driver/dac.h"
#include "dsp.h"
#include "rds.h"
#include "tuning.h"
#include "driver/gpio.h"
#include "driver/periph_ctrl.h"
#include "soc/emac_ext_struct.h"
#include "soc/io_mux_reg.h"
#include "soc/rtc.h"
#include "soc/rtc_io_reg.h"

extern "C" void regi2c_ctrl_write_reg(uint8_t block, uint8_t host_id, uint8_t reg_add, uint8_t data);

namespace {

constexpr uint8_t I2C_APLL = 0x6D;
constexpr uint8_t I2C_APLL_HOSTID = 3;
constexpr uint8_t REG_DSDM1 = 8;
constexpr uint8_t REG_DSDM0 = 9;

constexpr double XTAL_HZ = 40e6;
constexpr double LSB_HZ = XTAL_HZ / (4.0 * 65536.0);
// Nominal duration of one analog-bus write (measured 3.3 us), and as a fraction of a sample.
constexpr float W_US = 3.3f;
constexpr float W_OVER_T = W_US * 1e-6f * MOD_RATE_HZ;
constexpr int FRAC_MARGIN = 64;  // headroom (LSB) beyond max deviation

// Memory is tight: the Bluetooth stack allocates incoming packets from the heap and
// asserts if that fails (seen once with a 64 KB ring), so keep these buffers lean.
constexpr uint32_t RING_SIZE = 8192;  // stereo frames (32 KB), power of two
constexpr uint32_t RING_MASK = RING_SIZE - 1;
constexpr uint32_t RING_TARGET = 4096;  // ~93 ms of buffering against BT jitter
constexpr float TRIM_KP = 0.002f;
constexpr float TRIM_MAX = 0.003f;

// ---- mono filters (44.1 kHz) ----
// 4th-order elliptic low-pass, DC gain 1: 0..+0.3 dB up to 15 kHz, -56 dB at 19 kHz
// (keeps the stereo-pilot region clean so receivers don't flip into stereo on music).
constexpr float LPF_SOS[2][6] = {
    {0.265370341f, 0.520117203f, 0.265370341f, 1.0f, 0.267935016f, 0.167973866f},
    {1.0f, 1.79386649f, 1.0f, 1.0f, 1.01661331f, 0.759896095f},
};

// ---- stereo constants ----
// 114 kHz = 6 x the 19 kHz pilot. (152 kHz was tried first: with Bluetooth running an
// analog-bus write takes ~5.4 us, so 6.6 us slots kept the bus ~82% busy, missed
// deadlines and made Bluetooth drop. 8.8 us slots leave room for both.)
constexpr uint32_t ST_RATE = 114000;
constexpr int ST_UP = 3;                    // 38 kHz audio -> 114 kHz multiplex
constexpr uint32_t ST_AUDIO = ST_RATE / ST_UP;
constexpr float ST_DEV_LSB = 125.0f;  // +/-19.07 kHz; must stay inside one register byte
// 5th-order elliptic low-pass @38 kHz, DC gain 1: -0.2 dB at 15 kHz, -52 dB at 17 kHz.
constexpr float ST_LPF[3][6] = {
    {0.354338665f, 0.354338665f, 0.0f, 1.0f, 0.218684593f, 0.0f},
    {1.0f, 1.9266169f, 1.0f, 1.0f, 1.05580524f, 0.514792343f},
    {1.0f, 1.83569993f, 1.0f, 1.0f, 1.52051452f, 0.886596467f},
};
// x3 interpolation 38 -> 114 kHz: 48-tap equiripple FIR, passband 0-15 kHz (+/-0.03 dB),
// stopband 23-57 kHz (-69 dB), so the M and S image bands can't leak into each other.
constexpr int ST_TAPS = 48;
constexpr int ST_PHASE_TAPS = ST_TAPS / ST_UP;
constexpr float ST_FIR[ST_TAPS] = {
    -0.00123953495f, -0.000635745253f, 0.00250322201f, 0.00677348304f, 0.00699772578f, -0.000669137879f,
    -0.0120509828f,  -0.0151281506f,   -0.00120109707f, 0.0217679387f, 0.0302501677f,  0.00669652508f,
    -0.0358723255f,  -0.0554201667f,   -0.0182621193f, 0.0572764043f,  0.0995154332f,  0.0427688614f,
    -0.0953075335f,  -0.194460128f,    -0.108994242f,  0.206802236f,   0.630517448f,   0.932594706f,
    0.932594706f,    0.630517448f,     0.206802236f,   -0.108994242f,  -0.194460128f,  -0.0953075335f,
    0.0427688614f,   0.0995154332f,    0.0572764043f,  -0.0182621193f, -0.0554201667f, -0.0358723255f,
    0.00669652508f,  0.0302501677f,    0.0217679387f,  -0.00120109707f, -0.0151281506f, -0.0120509828f,
    -0.000669137879f, 0.00699772578f,  0.00677348304f, 0.00250322201f, -0.000635745253f, -0.00123953495f,
};
// pilot = sin(2 pi k/6); subcarrier = sin(2 x pilot phase) = sin(2 pi k/3), in phase with the pilot
constexpr float PILOT[6] = {0.0f, 0.8660254f, 0.8660254f, 0.0f, -0.8660254f, -0.8660254f};
constexpr float SUB38[3] = {0.0f, 0.8660254f, -0.8660254f};

// ---- shared state ---------------------------------------------------------
struct Frame {
  int16_t l, r;
};
Frame s_ring[RING_SIZE];
std::atomic<uint32_t> s_wr{0};
// The reader publishes its position minus one, so the writer never overwrites the
// oldest frame the cubic interpolator still needs. Starts at "position 0".
std::atomic<uint32_t> s_rd{0xFFFFFFFFu};
std::atomic<uint32_t> s_src_rate{44100};
std::atomic<uint32_t> s_overflows{0};
std::atomic<uint64_t> s_samples_in{0};

volatile float s_gain = GAIN_DEFAULT;
volatile float s_dev_lsb = MAX_DEV_KHZ_DEFAULT * 1000.0 / LSB_HZ;
volatile float s_tone_hz = 0;
volatile float s_tone_level = 0;
volatile bool s_stereo = false;
volatile bool s_rds = false;  // RDS also needs the 114 kHz engine
volatile bool s_agc_on = true;
volatile bool s_hf_on = true;

struct Tuning {
  uint8_t sdm2;
  uint16_t frac;
  float mhz;
};
volatile Tuning s_tuning;
volatile bool s_retune = false;

// stats written by the modulator (core 1), read by the console (core 0)
volatile uint32_t st_fill, st_underruns, st_crossings, st_residuals, st_late, st_work_max, st_lag_max;
volatile uint32_t st_late5, st_late20;  // samples whose writes were >5 / >20 us late
volatile uint32_t st_wsec_max;          // longest register-write section (cycles)
volatile uint32_t st_skips;             // stereo: update slots skipped to stay phase-locked
volatile uint32_t st_late_playing;      // resyncs while Bluetooth music was playing
volatile uint64_t st_work_sum;
volatile float st_trim, st_peak, st_min_gain = 1.0f, st_min_hf = 1.0f, st_agc = 1.0f;
// The same three, read separately by the companion app's level meter (fm_read_meter),
// so its polling doesn't reset what the 'status' command reports.
volatile float st_m_peak, st_m_min_gain = 1.0f, st_m_min_hf = 1.0f;
volatile uint64_t st_samples_out;
volatile bool st_playing;
volatile uint16_t st_on_air_frac;  // centre fraction actually on air (stereo shifts it)

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

// RDS content, handed from the console/Bluetooth tasks to the multiplex producer.
struct RdsConfig {
  char ps[8];
  uint8_t ps_n;
  char rt[64];
  uint8_t rt_n;
  uint16_t pi;
};
RdsConfig s_rds_cfg = {{'B', 'T', '-', 'F', 'M'}, 5, {}, 0, 0x3BF0};
std::atomic<uint32_t> s_rds_ver{1};
portMUX_TYPE s_rds_mux = portMUX_INITIALIZER_UNLOCKED;
volatile uint32_t st_rds_groups;

// core-1 private
Tuning g_tun;
uint16_t g_reg;  // value currently in DSDM1:DSDM0

bool tuning_for(float mhz, float dev_khz, Tuning &t) {
  // 4 + sdm2 + frac/65536, nudged (<= a few kHz) off fractions whose synthesizer beat
  // would buzz in the audio band (see tuning.h; 108.0 MHz buzzed at 610 Hz).
  const tuning::Carrier c = tuning::carrier_for(mhz);
  const int whole = c.whole;
  const long frac = c.frac;
  int dev = (int)ceil(dev_khz * 1000.0 / LSB_HZ) + FRAC_MARGIN;
  if (whole - 4 < 0 || whole - 4 > 63 || frac < dev || frac > 65535 - dev) return false;
  t.sdm2 = whole - 4;
  t.frac = frac;
  t.mhz = (float)(XTAL_HZ * (whole + frac / 65536.0) / 4.0 / 1e6);
  return true;
}

// Stereo centre: nearest fraction whose low byte is 0x80, so +/-127 LSB fits in DSDM0.
uint16_t stereo_center(uint16_t frac) {
  int c = (frac & 0xFF00) | 0x80;
  if ((int)frac - c > 128) c += 256;
  if (c - (int)frac > 128) c -= 256;
  return (uint16_t)c;
}

void apll_program(const Tuning &t) {
  // Full enable + VCO calibration; needed when jumping across the band.
  rtc_clk_apll_enable(true, t.frac & 0xFF, t.frac >> 8, t.sdm2, 0);
}

inline void IRAM_ATTR reg_write(uint8_t reg, uint8_t val) {
  regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, reg, val);
}

inline void IRAM_ATTR dac_write(uint8_t v) {
  SET_PERI_REG_BITS(RTC_IO_PAD_DAC1_REG, RTC_IO_PDAC1_DAC_V, v, RTC_IO_PDAC1_DAC_S);
}

// The 114 kHz engine runs for stereo, RDS or both; plain mono uses the 44.1 kHz one.
inline bool IRAM_ATTR fast_mode() { return s_stereo || s_rds; }
inline bool IRAM_ATTR should_leave(bool fast) { return s_retune || fast_mode() != fast; }

inline void IRAM_ATTR note_timing(int32_t lag, uint32_t work, uint32_t cpu_mhz) {
  if (work > st_work_max) st_work_max = work;
  st_work_sum = st_work_sum + work;
  if ((uint32_t)lag > st_lag_max) st_lag_max = lag;
  if (lag > (int32_t)(5 * cpu_mhz)) {
    st_late5 = st_late5 + 1;
    if (lag > (int32_t)(20 * cpu_mhz)) st_late20 = st_late20 + 1;
  }
  st_samples_out = st_samples_out + 1;
}

// ---- Bluetooth ring reader with clock-drift tracking (shared by both modes) ----
// The phone's and the ESP32's crystals differ by some ppm, so the buffer slowly fills
// or drains. A slow control loop on the buffer fill corrects for it:
//  - "direct" (mono, phone at 44.1 kHz): samples are taken 1:1 and the *modulator*
//    speeds up or slows down by `trim` instead. No interpolation at all, so the
//    audio stays bit-exact. (The old linear interpolation swept its fraction from 0
//    to 1 about once a second and dulled the treble by up to 6 dB at 15 kHz.)
//  - otherwise (48 kHz phones, and stereo's 38 kHz rate): 4-point cubic resampling.
// It also applies the input gain and the automatic level control.
struct Reader {
  uint32_t rd;
  float pos = 0, trim = 0, fill_avg = 0, step = 1, inv_rate = 1;
  uint32_t out_rate = MOD_RATE_HZ;
  bool waiting = true;
  bool can_retime = false;  // caller can follow `trim` with its output clock
  bool direct = false;      // taking samples 1:1 right now (caller follows `trim`)
  uint32_t ctl = 0;
  dsp::Agc agc;

  void begin(uint32_t rate, bool retime) {
    rd = s_rd.load(std::memory_order_relaxed) + 1;
    out_rate = rate;
    inv_rate = 1.0f / rate;
    can_retime = retime;
    trim = 0;
    set_step();
    waiting = true;
    agc.init(rate);
  }
  void IRAM_ATTR set_step() {
    const uint32_t src = s_src_rate.load(std::memory_order_relaxed);
    direct = can_retime && src == out_rate;
    step = direct ? 1.0f : src * inv_rate * (1.0f + trim);
  }
  inline void IRAM_ATTR publish() { s_rd.store(rd - 1, std::memory_order_release); }
  void drain() {  // while a test tone plays: keep the ring empty, re-buffer afterwards
    rd = s_wr.load(std::memory_order_acquire);
    publish();
    waiting = true;
    st_playing = false;
  }
  // Next frame at the output rate; false = nothing to play (silence).
  inline bool IRAM_ATTR next(float &l, float &r, float gain) {
    const uint32_t avail = s_wr.load(std::memory_order_acquire) - rd;
    if (waiting) {
      if (avail >= RING_TARGET) {
        waiting = false;
        pos = 0;
        fill_avg = avail;
      }
    } else if (avail < 3) {  // phone paused/stopped, or a real dropout
      waiting = true;
      st_underruns = st_underruns + 1;
      trim = 0;  // the fill estimate is meaningless while empty; restart drift tracking
      set_step();
      st_trim = 0;
    }
    st_playing = !waiting;
    if (waiting) {
      st_fill = avail;
      return false;
    }
    const float g = gain * (1.0f / 32768.0f);
    if (direct) {
      const Frame a = s_ring[rd & RING_MASK];
      l = a.l * g;
      r = a.r * g;
      rd++;
    } else {
      const Frame a = s_ring[(rd - 1) & RING_MASK], b = s_ring[rd & RING_MASK], c = s_ring[(rd + 1) & RING_MASK],
                  d = s_ring[(rd + 2) & RING_MASK];
      l = dsp::cubic(a.l, b.l, c.l, d.l, pos) * g;
      r = dsp::cubic(a.r, b.r, c.r, d.r, pos) * g;
      pos += step;
      while (pos >= 1.0f) {
        pos -= 1.0f;
        rd++;
      }
    }
    publish();
    if (s_agc_on) {
      const float k = agc.process(0.5f * (l * l + r * r));
      l *= k;
      r *= k;
      st_agc = k;
    }
    // slow P-control of the buffer fill absorbs the BT-vs-ESP32 clock drift
    fill_avg += 0.01f * ((float)avail - fill_avg);
    if (++ctl >= 256) {
      ctl = 0;
      const float t = TRIM_KP * (fill_avg - RING_TARGET) / RING_TARGET;
      trim = t > TRIM_MAX ? TRIM_MAX : (t < -TRIM_MAX ? -TRIM_MAX : t);
      set_step();
      st_trim = trim;
      st_fill = avail;
    }
    return true;
  }
};

// ======================= MONO =======================

struct Plan {
  uint8_t n;
  uint8_t reg[3];
  uint8_t val[3];
  int16_t err[2];  // error (LSB) of the state left after write 1 and write 2, vs the target
  uint16_t from, to;
};

// Plan the register writes that move the APLL fraction from `cur` to `q`.
// Returns the uncancelled phase error in units of (LSB x one write duration).
inline int IRAM_ATTR plan_transition(uint16_t cur, uint16_t q, Plan &p) {
  const int hc = cur >> 8, lc = cur & 0xFF, hq = q >> 8, lq = q & 0xFF;
  p.n = 0;
  p.from = cur;
  p.to = q;
  if (hc == hq) {
    if (lc != lq) {
      p.reg[0] = REG_DSDM0;
      p.val[0] = lq;
      p.n = 1;
    }
    return 0;
  }
  // A: L=lx, H=hq, L=lq -> states (hc,lx), (hq,lx); zero error when lx = lq + 128*(hq-hc)
  int lx = lq + 128 * (hq - hc);
  lx = lx < 0 ? 0 : (lx > 255 ? 255 : lx);
  const int errA = 256 * (hc - hq) + 2 * (lx - lq);
  // B: H=hq, L=lq -> state (hq,lc).   C: L=lq, H=hq -> state (hc,lq).
  const int errB = lc - lq;
  const int errC = 256 * (hc - hq);
  if (abs(errA) <= abs(errB) && abs(errA) <= abs(errC)) {
    p.reg[0] = REG_DSDM0, p.val[0] = lx;
    p.reg[1] = REG_DSDM1, p.val[1] = hq;
    p.reg[2] = REG_DSDM0, p.val[2] = lq;
    p.err[0] = 256 * (hc - hq) + (lx - lq);
    p.err[1] = lx - lq;
    p.n = 3;
    return errA;
  }
  if (abs(errB) <= abs(errC)) {
    p.reg[0] = REG_DSDM1, p.val[0] = hq;
    p.reg[1] = REG_DSDM0, p.val[1] = lq;
    p.err[0] = errB;
    p.n = 2;
    return errB;
  }
  p.reg[0] = REG_DSDM0, p.val[0] = lq;
  p.reg[1] = REG_DSDM1, p.val[1] = hq;
  p.err[0] = errC;
  p.n = 2;
  return errC;
}

void IRAM_ATTR run_mono() {
  const uint32_t cpu_hz = getCpuFrequencyMhz() * 1000000u;
  const uint32_t cpu_mhz = cpu_hz / 1000000u;
  const float inv_cyc_per_sample = (float)MOD_RATE_HZ / cpu_hz;
  const int32_t w_cycles = (int32_t)(W_US * cpu_hz / 1e6f);

  const uint16_t center = g_tun.frac;
  st_on_air_frac = center;
  uint16_t cur = g_reg;
  float e_acc = 0;  // accumulated (actual - ideal) area, LSB * samples
  Reader rdr;
  rdr.begin(MOD_RATE_HZ, true);
  dsp::Emphasis<1> emph;
  emph.init(MOD_RATE_HZ, PREEMPH_US, LIMIT_THRESHOLD);
  float tone_phase = 0;
  float z[2][2] = {{0, 0}, {0, 0}};
  Plan plan = {0, {0, 0, 0}, {0, 0, 0}, {0, 0}, 0, 0};
  uint8_t dac_val = 128;

  // Sample clock: period in 1/65536 CPU cycles, so it can follow the phone's clock
  // (Reader "direct" mode) by a few ppm without any drift of its own.
  const float nominal_period = (float)cpu_hz / MOD_RATE_HZ;
  uint32_t period_q16 = (uint32_t)(nominal_period * 65536.0f);
  float applied_trim = 0;
  uint32_t target = xthal_get_ccount(), frac_acc = 0;

  while (!should_leave(false)) {
    // ---- 1. wait for this sample's slot, then commit the planned writes ----
    int32_t lag;
    while ((lag = (int32_t)(xthal_get_ccount() - target)) < 0) {
    }
    bool resynced = false;
    if (lag > (int32_t)(10 * (cpu_hz / MOD_RATE_HZ))) {  // e.g. stalled by a flash write
      st_late = st_late + 1;
      if (st_playing) st_late_playing = st_late_playing + 1;
      target = xthal_get_ccount();
      frac_acc = 0;
      resynced = true;
    }
    const uint32_t t_start = xthal_get_ccount();
    uint32_t ts[3];
    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < plan.n; i++) {
      reg_write(plan.reg[i], plan.val[i]);
      ts[i] = xthal_get_ccount();
    }
    portEXIT_CRITICAL(&s_mux);
    g_reg = cur;
    dac_write(dac_val);

    // Timing compensation. The analog-bus lock is shared with the Bluetooth radio
    // on core 0, so a write sometimes lands tens of us late, or a crossing's
    // intermediate state lasts longer than planned. We timestamp every write and
    // book the resulting phase error into e_acc; the quantizer pays it back on the
    // next samples. (A constant offset, like the normal write time, only shifts the
    // carrier phase, so it is subtracted to keep e_acc centred.)
    if (plan.n && !resynced) {
      const float late = (float)((int32_t)(ts[0] - target) - w_cycles) * inv_cyc_per_sample;
      float corr = ((int)plan.from - (int)plan.to) * late;  // old value held that much longer
      for (int j = 0; j + 1 < plan.n; j++)
        corr += plan.err[j] * (float)((int32_t)(ts[j + 1] - ts[j]) - w_cycles) * inv_cyc_per_sample;
      e_acc += corr;
      const uint32_t wsec = ts[plan.n - 1] - t_start;
      if (wsec > st_wsec_max) st_wsec_max = wsec;
    } else if (resynced) {
      e_acc = 0;
    }

    // ---- 2. produce the next input sample ----
    float in = 0;
    const float tone_hz = s_tone_hz;
    if (tone_hz > 0) {
      tone_phase += 6.28318531f * tone_hz / MOD_RATE_HZ;
      if (tone_phase > 6.28318531f) tone_phase -= 6.28318531f;
      in = s_tone_level * sinf(tone_phase);
      rdr.drain();
    } else {
      float l, r;
      if (rdr.next(l, r, s_gain)) in = 0.5f * (l + r);
    }
    const float mag_in = fabsf(in);
    if (mag_in > st_peak) st_peak = mag_in;
    if (mag_in > st_m_peak) st_m_peak = mag_in;

    // ---- 3. pre-emphasis, limiters, 15 kHz low-pass ----
    float y = in;
    emph.process(&y, s_hf_on);
    if (emph.gain < st_min_gain) st_min_gain = emph.gain;
    if (emph.hf_gain < st_min_hf) st_min_hf = emph.hf_gain;
    if (emph.gain < st_m_min_gain) st_m_min_gain = emph.gain;
    if (emph.hf_gain < st_m_min_hf) st_m_min_hf = emph.hf_gain;
    for (int s = 0; s < 2; s++) {  // transposed direct form II
      const float *c = LPF_SOS[s];
      const float out = c[0] * y + z[s][0];
      z[s][0] = c[1] * y - c[4] * out + z[s][1];
      z[s][1] = c[2] * y - c[5] * out;
      y = out;
    }
    y = y > 1.0f ? 1.0f : (y < -1.0f ? -1.0f : y);
    dac_val = (uint8_t)(128.0f + y * 120.0f);

    // ---- 4. quantize with error feedback, plan the register writes ----
    const float x = center + y * s_dev_lsb;
    int q = (int)(x - e_acc + 0.5f);  // x is always positive (frac ~ 52429 +/- 600)
    // Hard limit: whatever happens upstream, never leave the channel. (tuning_for()
    // guarantees centre +/- this stays inside the register.)
    const int lim = (int)s_dev_lsb + FRAC_MARGIN;
    q = q < (int)center - lim ? (int)center - lim : (q > (int)center + lim ? (int)center + lim : q);
    const int resid = plan_transition(cur, (uint16_t)q, plan);
    if (plan.n == 3) st_crossings = st_crossings + 1;
    if (resid != 0) st_residuals = st_residuals + 1;
    e_acc += (q + resid * W_OVER_T) - x;
    e_acc = e_acc > 2048 ? 2048 : (e_acc < -2048 ? -2048 : e_acc);
    cur = (uint16_t)q;

    note_timing(lag, xthal_get_ccount() - t_start, cpu_mhz);

    // ---- 5. next slot; in direct mode the rate follows the phone's clock ----
    const float want_trim = rdr.direct ? rdr.trim : 0.0f;
    if (want_trim != applied_trim) {  // changes at most every 256 samples
      applied_trim = want_trim;
      period_q16 = (uint32_t)(nominal_period / (1.0f + want_trim) * 65536.0f);
    }
    frac_acc += period_q16;
    target += frac_acc >> 16;
    frac_acc &= 0xFFFF;
  }
}

// ======================= STEREO / RDS (114 kHz) =======================
// Multiplex: audio + (stereo) 19 kHz pilot and 38 kHz L-R subcarrier + (RDS) 57 kHz
// data subcarrier, each taking a share of the +/-19 kHz deviation.
//
// Split across both cores so the 6.6 us update slots stay on time:
//   core 0 (producer): Bluetooth audio -> 38 kHz L/R DSP -> x4 interpolation ->
//                      multiplex, written as fractional register values into s_mpx.
//   core 1 (consumer): one slot every 8.77 us: round with error feedback, write DSDM0.
// Slot k of the buffer always belongs to time slot k, so if core 1 has to skip
// slots (bus held by the radio) the pilot and subcarrier stay phase-locked.

constexpr uint32_t MPX_SIZE = 2048;  // ~18 ms of slots (8 KB)
constexpr uint32_t MPX_MASK = MPX_SIZE - 1;
constexpr uint32_t MPX_LEAD = 1536;  // how far ahead the producer works (13 ms; it wakes every 1 ms)
constexpr uint32_t MPX_START = 768;  // slots buffered before the consumer starts
float s_mpx[MPX_SIZE];               // low-byte register value (128 = centre), unrounded
std::atomic<uint32_t> s_mpx_wr{0};   // next slot the producer will write
std::atomic<uint32_t> s_mpx_rd{0};   // slot the consumer is at
std::atomic<uint32_t> s_st_epoch{0};  // bumped by the consumer to (re)start the producer
std::atomic<bool> s_mpx_ready{false};
volatile uint32_t st_mpx_underruns;

// Producer DSP state and one slot of output.
struct StereoDsp {
  dsp::Emphasis<2> emph;  // stereo-linked: the same gains on both sides keep the image stable
  float tone_phase = 0;
  float zl[3][2] = {}, zr[3][2] = {};
  // newest-first history of M and S at 38 kHz, stored twice so a window never wraps
  float hm[2 * ST_PHASE_TAPS] = {}, hs[2 * ST_PHASE_TAPS] = {};
  int hpos = 0;
  int p3 = 0, p6 = 0;  // slot phase within the 38 kHz frame / the pilot cycle
  Reader rdr;

  bool active = false;  // false = nothing to send: hold the carrier still (no bus writes)

  rds::Encoder rds;
  uint32_t rds_ver = 0;

  StereoDsp() {
    emph.init(ST_AUDIO, PREEMPH_US, LIMIT_THRESHOLD);
    rds.init();
  }

  void apply_rds_config() {
    RdsConfig c;
    portENTER_CRITICAL(&s_rds_mux);
    c = s_rds_cfg;
    rds_ver = s_rds_ver.load(std::memory_order_relaxed);
    portEXIT_CRITICAL(&s_rds_mux);
    rds.pi = c.pi;
    rds.set_ps(c.ps, c.ps_n);
    rds.set_rt(c.rt, c.rt_n);
  }

  void audio_frame() {
    float l = 0, r = 0;
    const float tone_hz = s_tone_hz;
    if (tone_hz > 0) {  // test tone; in stereo LEFT channel only (checks separation by ear)
      tone_phase += 6.28318531f * tone_hz / ST_AUDIO;
      if (tone_phase > 6.28318531f) tone_phase -= 6.28318531f;
      l = s_tone_level * sinf(tone_phase);
      if (!s_stereo) r = l;
      rdr.drain();
      active = true;
    } else {
      active = rdr.next(l, r, s_gain);
    }
    const float pk = fabsf(l) > fabsf(r) ? fabsf(l) : fabsf(r);
    if (pk > st_peak) st_peak = pk;
    if (pk > st_m_peak) st_m_peak = pk;
    float lr[2] = {l, r};
    emph.process(lr, s_hf_on);
    if (emph.gain < st_min_gain) st_min_gain = emph.gain;
    if (emph.hf_gain < st_min_hf) st_min_hf = emph.hf_gain;
    if (emph.gain < st_m_min_gain) st_m_min_gain = emph.gain;
    if (emph.hf_gain < st_m_min_hf) st_m_min_hf = emph.hf_gain;
    float yl = lr[0], yr = lr[1];
    for (int s = 0; s < 3; s++) {
      const float *c = ST_LPF[s];
      float o = c[0] * yl + zl[s][0];
      zl[s][0] = c[1] * yl - c[4] * o + zl[s][1];
      zl[s][1] = c[2] * yl - c[5] * o;
      yl = o;
      o = c[0] * yr + zr[s][0];
      zr[s][0] = c[1] * yr - c[4] * o + zr[s][1];
      zr[s][1] = c[2] * yr - c[5] * o;
      yr = o;
    }
    yl = yl > 1.0f ? 1.0f : (yl < -1.0f ? -1.0f : yl);
    yr = yr > 1.0f ? 1.0f : (yr < -1.0f ? -1.0f : yr);
    hpos = hpos == 0 ? ST_PHASE_TAPS - 1 : hpos - 1;
    hm[hpos] = hm[hpos + ST_PHASE_TAPS] = 0.5f * (yl + yr);
    hs[hpos] = hs[hpos + ST_PHASE_TAPS] = 0.5f * (yl - yr);
  }

  // Multiplex for the next slot, as a low-byte register value (centre 128).
  float slot() {
    const int p = p3;
    if (p == 0) audio_frame();
    // polyphase x3 interpolation: y[3m+p] = sum_j h[3j+p] * x[m-j]
    const float *hmw = &hm[hpos], *hsw = &hs[hpos];
    float m = 0;
    for (int j = 0; j < ST_PHASE_TAPS; j++) m += ST_FIR[ST_UP * j + p] * hmw[j];
    const bool stereo = s_stereo, use_rds = s_rds;
    const float pilot_share = stereo ? 0.1f : 0.0f, rds_share = use_rds ? 0.1f : 0.0f;
    const float audio = 1.0f - pilot_share - rds_share;
    float mpx = audio * m;
    if (stereo) {
      mpx += pilot_share * PILOT[p6];
      if (p != 0) {  // the 38 kHz subcarrier is zero on every third slot
        float s = 0;
        for (int j = 0; j < ST_PHASE_TAPS; j++) s += ST_FIR[ST_UP * j + p] * hsw[j];
        mpx += audio * s * SUB38[p];
      }
    }
    if (use_rds && active) {  // (no audio = bare carrier, see below: no RDS either)
      if (rds_ver != s_rds_ver.load(std::memory_order_relaxed)) apply_rds_config();
      rds.stereo = stereo;
      // 57 kHz at 114 kHz updates is (-1)^n: 90 degrees from the pilot's third harmonic
      // (which is zero on every slot), the "quadrature" phase the standard allows.
      const float d = rds.next();
      mpx += rds_share * ((p6 & 1) ? -d : d);
      st_rds_groups = rds.groups_sent;
    }
    p3 = p3 == 2 ? 0 : p3 + 1;
    p6 = p6 == 5 ? 0 : p6 + 1;
    // No audio: send a bare carrier instead of the pilot. Then the consumer writes
    // nothing and the analog bus stays free while Bluetooth sets up a stream (the
    // phase in which stereo's ~60% bus load made the link drop in tests).
    if (!active) return 128.0f;
    return 128.0f + mpx * ST_DEV_LSB;
  }
};

void stereo_producer_task(void *) {
  uint32_t epoch = s_st_epoch.load();
  StereoDsp *dsp = nullptr;
  uint32_t k = 0;
  for (;;) {
    if (!fast_mode()) {
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }
    const uint32_t e = s_st_epoch.load(std::memory_order_acquire);
    if (e != epoch || !dsp) {  // consumer (re)started: fresh state, slot 0
      epoch = e;
      delete dsp;
      dsp = new StereoDsp();
      dsp->rdr.begin(ST_AUDIO, false);  // the pilot fixes this clock: resample instead
      k = 0;
      s_mpx_wr.store(0, std::memory_order_release);
      s_mpx_ready.store(true, std::memory_order_release);
    }
    const uint32_t rd = s_mpx_rd.load(std::memory_order_acquire);
    if ((int32_t)(k - rd) >= (int32_t)MPX_LEAD) {
      vTaskDelay(1);  // far enough ahead; the 1 ms tick is plenty
      continue;
    }
    for (int i = 0; i < 64; i++, k++) s_mpx[k & MPX_MASK] = dsp->slot();
    s_mpx_wr.store(k, std::memory_order_release);
  }
}

void IRAM_ATTR run_stereo() {
  const uint32_t cpu_hz = getCpuFrequencyMhz() * 1000000u;
  const uint32_t cpu_mhz = cpu_hz / 1000000u;
  const float inv_cyc_per_sample = (float)ST_RATE / cpu_hz;
  const int32_t w_cycles = (int32_t)(W_US * cpu_hz / 1e6f);
  const uint32_t period = cpu_hz / ST_RATE, period_rem = cpu_hz % ST_RATE;

  // Park the high byte at the stereo centre once; from now on only DSDM0 changes.
  const uint16_t center = stereo_center(g_tun.frac);
  const uint8_t hi = center >> 8;
  reg_write(REG_DSDM1, hi);
  reg_write(REG_DSDM0, 0x80);
  g_reg = center;
  st_on_air_frac = center;
  uint8_t cur_lo = 0x80;
  float e_acc = 0;

  // (Re)start the producer and let it build a head start.
  s_mpx_ready.store(false);
  s_mpx_rd.store(0, std::memory_order_release);
  s_st_epoch.fetch_add(1, std::memory_order_release);
  while (!(s_mpx_ready.load(std::memory_order_acquire) && s_mpx_wr.load(std::memory_order_acquire) >= MPX_START)) {
    if (should_leave(true)) return;
  }

  uint32_t n = 0;  // slot index (wraps after ~7.8 h; all comparisons are modular)
  uint32_t target = xthal_get_ccount(), acc = 0;
  while (!should_leave(true)) {
    int32_t lag;
    while ((lag = (int32_t)(xthal_get_ccount() - target)) < 0) {
    }
    if (lag > (int32_t)(2 * period)) {  // fell behind: jump to the slot that is due now
      const uint32_t behind = (uint32_t)lag / period;  // close enough; the clock re-anchors below
      if (lag > (int32_t)(cpu_hz / 100)) {  // >10 ms (flash write)
        st_late = st_late + 1;
        if (st_playing) st_late_playing = st_late_playing + 1;
      }
      st_skips = st_skips + behind;
      n += behind;
      target += behind * period;
      lag = (int32_t)(xthal_get_ccount() - target);
      e_acc = 0;
    }
    const uint32_t t_start = xthal_get_ccount();
    float x = 128.0f;
    if ((int32_t)(s_mpx_wr.load(std::memory_order_acquire) - n) > 0)
      x = s_mpx[n & MPX_MASK];
    else
      st_mpx_underruns = st_mpx_underruns + 1;
    int q = (int)(x - e_acc + 0.5f);
    q = q < 0 ? 0 : (q > 255 ? 255 : q);
    if (q != cur_lo) {
      portENTER_CRITICAL(&s_mux);
      reg_write(REG_DSDM0, (uint8_t)q);
      const uint32_t ts = xthal_get_ccount();
      portEXIT_CRITICAL(&s_mux);
      // a late landing holds the old value longer; book it (helps the low frequencies)
      e_acc += ((int)cur_lo - q) * (float)((int32_t)(ts - target) - w_cycles) * inv_cyc_per_sample;
      cur_lo = (uint8_t)q;
    }
    e_acc += q - x;
    e_acc = e_acc > 16 ? 16 : (e_acc < -16 ? -16 : e_acc);
    s_mpx_rd.store(n, std::memory_order_release);

    note_timing(lag, xthal_get_ccount() - t_start, cpu_mhz);
    n++;
    target += period;  // exact average rate without 64-bit math
    acc += period_rem;
    if (acc >= ST_RATE) {
      acc -= ST_RATE;
      target++;
    }
  }
  g_reg = (hi << 8) | cur_lo;
}

void IRAM_ATTR modulator_task(void *) {
  g_tun.sdm2 = s_tuning.sdm2;
  g_tun.frac = s_tuning.frac;
  g_reg = g_tun.frac;
  for (;;) {
    if (s_retune) {
      g_tun.sdm2 = s_tuning.sdm2;
      g_tun.frac = s_tuning.frac;
      apll_program(g_tun);
      g_reg = g_tun.frac;
      s_retune = false;
    }
    if (fast_mode())
      run_stereo();
    else
      run_mono();
  }
}

}  // namespace

const char *fm_check_frequency(float mhz, float dev_khz) {
  if (!isfinite(mhz) || !isfinite(dev_khz)) return "not a number";
  if (!(mhz >= FM_MIN_MHZ && mhz <= FM_MAX_MHZ)) return "outside 87.5-108.0 MHz";
  Tuning t;
  if (!tuning_for(mhz, dev_khz, t))
    return "too close to 90.0/100.0 MHz (the PLL fraction would wrap during modulation)";
  return nullptr;
}

void fm_begin(float mhz, float dev_khz, float gain, int drive, bool stereo) {
  Tuning t;
  if (fm_check_frequency(mhz, dev_khz) || !tuning_for(mhz, dev_khz, t)) {
    mhz = FM_DEFAULT_MHZ;
    tuning_for(mhz, dev_khz, t);
  }
  s_tuning.sdm2 = t.sdm2;
  s_tuning.frac = t.frac;
  s_tuning.mhz = t.mhz;
  st_on_air_frac = t.frac;
  s_stereo = stereo;
  fm_set_deviation_khz(dev_khz);
  fm_set_gain(gain);
  apll_program(t);

  // APLL -> EMAC_CLK_OUT -> RF_PIN (undivided, verified with the clock probe)
  periph_module_enable(PERIPH_EMAC_MODULE);
  EMAC_EXT.ex_clk_ctrl.ext_en = 0;
  EMAC_EXT.ex_clk_ctrl.int_en = 1;
  EMAC_EXT.ex_oscclk_conf.clk_sel = 0;
  EMAC_EXT.ex_clkout_conf.div_num = 0;
  EMAC_EXT.ex_clkout_conf.h_div_num = 0;
  gpio_set_direction((gpio_num_t)RF_PIN, GPIO_MODE_OUTPUT);
  PIN_FUNC_SELECT(GPIO_PIN_MUX_REG[RF_PIN], FUNC_GPIO16_EMAC_CLK_OUT);
  fm_set_drive(drive);

  dac_output_enable(DAC_CHANNEL_1);
  dac_output_voltage(DAC_CHANNEL_1, 128);
}

void fm_run() {
  // Stereo multiplex producer on core 0 (idles while in mono).
  xTaskCreatePinnedToCore(stereo_producer_task, "fm_mpx", 4096, nullptr, 5, nullptr, 0);
  // Highest priority below the IPC tasks (24), so flash operations can still pause it.
  xTaskCreatePinnedToCore(modulator_task, "fm_mod", 4096, nullptr, configMAX_PRIORITIES - 2, nullptr, 1);
}

bool fm_set_frequency(float mhz) {
  if (fm_check_frequency(mhz, s_dev_lsb * LSB_HZ / 1000.0)) return false;
  Tuning t;
  tuning_for(mhz, s_dev_lsb * LSB_HZ / 1000.0, t);
  s_tuning.sdm2 = t.sdm2;
  s_tuning.frac = t.frac;
  s_tuning.mhz = t.mhz;
  s_retune = true;
  while (s_retune) vTaskDelay(1);
  return true;
}

float fm_frequency_mhz() { return s_tuning.mhz; }

float fm_on_air_mhz() {
  return (float)(XTAL_HZ * (4 + s_tuning.sdm2 + st_on_air_frac / 65536.0) / 4.0 / 1e6);
}

// Diagnostic: time `count` analog-bus writes from the calling core. Rewrites DSDM2
// with its current value (it never changes during modulation), so it's harmless.
float fm_measure_bus_write_us(int count, float *max_us) {
  const uint32_t cpu_mhz = getCpuFrequencyMhz();
  uint32_t worst = 0;
  const uint32_t t0 = xthal_get_ccount();
  for (int i = 0; i < count; i++) {
    const uint32_t a = xthal_get_ccount();
    reg_write(7 /* DSDM2 */, s_tuning.sdm2);
    const uint32_t d = xthal_get_ccount() - a;
    if (d > worst) worst = d;
  }
  const uint32_t total = xthal_get_ccount() - t0;
  if (max_us) *max_us = (float)worst / cpu_mhz;
  return (float)total / count / cpu_mhz;
}

void fm_set_stereo(bool on) {
  s_stereo = on;
  delay(20);  // let the modulator switch loops before anyone measures
}

bool fm_stereo() { return s_stereo; }

float fm_deviation_khz() { return fast_mode() ? ST_DEV_LSB * LSB_HZ / 1000.0 : s_dev_lsb * LSB_HZ / 1000.0; }

float fm_audio_share() { return fast_mode() ? 1.0f - (s_stereo ? 0.1f : 0.0f) - (s_rds ? 0.1f : 0.0f) : 1.0f; }

void fm_set_rds(bool on) {
  s_rds = on;
  delay(20);  // let the modulator switch loops before anyone measures
}

bool fm_rds() { return s_rds; }

void fm_rds_set_ps(const char *utf8) {
  char b[8];
  const size_t n = rds::to_rds_text(utf8, b, sizeof b);
  portENTER_CRITICAL(&s_rds_mux);
  memcpy(s_rds_cfg.ps, b, n);
  s_rds_cfg.ps_n = n;
  s_rds_ver++;
  portEXIT_CRITICAL(&s_rds_mux);
}

void fm_rds_set_text(const char *utf8) {
  char b[64];
  const size_t n = rds::to_rds_text(utf8, b, sizeof b);
  portENTER_CRITICAL(&s_rds_mux);
  if (n != s_rds_cfg.rt_n || memcmp(b, s_rds_cfg.rt, n) != 0) {
    memcpy(s_rds_cfg.rt, b, n);
    s_rds_cfg.rt_n = n;
    s_rds_ver++;
  }
  portEXIT_CRITICAL(&s_rds_mux);
}

void fm_rds_set_pi(uint16_t pi) {
  portENTER_CRITICAL(&s_rds_mux);
  s_rds_cfg.pi = pi;
  s_rds_ver++;
  portEXIT_CRITICAL(&s_rds_mux);
}

void fm_rds_get(char *ps, char *text, uint16_t *pi) {
  portENTER_CRITICAL(&s_rds_mux);
  memcpy(ps, s_rds_cfg.ps, s_rds_cfg.ps_n);
  ps[s_rds_cfg.ps_n] = 0;
  memcpy(text, s_rds_cfg.rt, s_rds_cfg.rt_n);
  text[s_rds_cfg.rt_n] = 0;
  *pi = s_rds_cfg.pi;
  portEXIT_CRITICAL(&s_rds_mux);
}

void fm_set_deviation_khz(float khz) {
  if (!isfinite(khz)) khz = MAX_DEV_KHZ_DEFAULT;
  if (khz < 5) khz = 5;
  if (khz > 75) khz = 75;
  s_dev_lsb = khz * 1000.0 / LSB_HZ;
}

void fm_set_gain(float gain) {
  if (!isfinite(gain)) gain = GAIN_DEFAULT;
  s_gain = gain < 0 ? 0 : (gain > 8 ? 8 : gain);
}

void fm_set_agc(bool on) {
  s_agc_on = on;
  if (!on) st_agc = 1.0f;
}

void fm_set_hf_limiter(bool on) { s_hf_on = on; }

bool fm_playing() { return st_playing; }

uint32_t fm_samples_out() { return (uint32_t)st_samples_out; }

void fm_set_drive(int drive) {
  if (drive < 0) drive = 0;
  if (drive > 3) drive = 3;
  gpio_set_drive_capability((gpio_num_t)RF_PIN, (gpio_drive_cap_t)drive);
}

void fm_set_tone(float hz, float level) {
  s_tone_level = level;
  s_tone_hz = hz > 0 ? hz : 0;
}

bool fm_tone_on() { return s_tone_hz > 0; }

void fm_push_audio(const int16_t *lr, size_t frames) {
  const uint32_t wr = s_wr.load(std::memory_order_relaxed);
  const uint32_t space = RING_SIZE - (wr - s_rd.load(std::memory_order_acquire));
  const size_t n = frames < space ? frames : space;
  for (size_t i = 0; i < n; i++) s_ring[(wr + i) & RING_MASK] = {lr[2 * i], lr[2 * i + 1]};
  s_wr.store(wr + n, std::memory_order_release);
  if (n < frames) s_overflows.fetch_add(frames - n, std::memory_order_relaxed);
  s_samples_in.fetch_add(frames, std::memory_order_relaxed);
}

void fm_set_source_rate(uint32_t hz) {
  if (hz >= 8000 && hz <= 96000) s_src_rate.store(hz);
}

FmStats fm_read_stats(bool reset) {
  FmStats s;
  s.carrier_mhz = fm_on_air_mhz();
  s.stereo = s_stereo;
  s.rds = s_rds;
  s.fast = fast_mode();
  s.rds_groups = st_rds_groups;
  s.src_rate = s_src_rate.load();
  s.fill = st_fill;
  s.trim_ppm = st_trim * 1e6f;
  s.underruns = st_underruns;
  s.overflows = s_overflows.load();
  s.samples_in = s_samples_in.load();
  s.samples_out = st_samples_out;
  s.peak = st_peak;
  if (reset) st_peak = 0;
  s.min_gain = st_min_gain;
  if (reset) st_min_gain = 1.0f;
  s.min_hf_gain = st_min_hf;
  if (reset) st_min_hf = 1.0f;
  s.agc_gain = s_agc_on ? st_agc : 1.0f;
  s.crossings = st_crossings;
  if (reset) st_crossings = 0;
  s.residuals = st_residuals;
  if (reset) st_residuals = 0;
  s.skips = st_skips;
  if (reset) st_skips = 0;
  s.mpx_underruns = st_mpx_underruns;
  if (reset) st_mpx_underruns = 0;
  s.late = st_late;
  s.late_playing = st_late_playing;
  static uint64_t last_out = 0, last_sum = 0;
  const uint64_t out = st_samples_out, sum = st_work_sum;
  const float cyc_per_us = getCpuFrequencyMhz();
  s.work_avg_us = out > last_out ? (sum - last_sum) / (float)(out - last_out) / cyc_per_us : 0;
  if (reset) {
    last_out = out;
    last_sum = sum;
  }
  s.work_max_us = st_work_max / cyc_per_us;
  if (reset) st_work_max = 0;
  s.lag_max_us = st_lag_max / cyc_per_us;
  if (reset) st_lag_max = 0;
  s.wsec_max_us = st_wsec_max / cyc_per_us;
  if (reset) st_wsec_max = 0;
  s.late5 = st_late5;
  if (reset) st_late5 = 0;
  s.late20 = st_late20;
  if (reset) st_late20 = 0;
  s.playing = st_playing;
  return s;
}

FmMeter fm_read_meter() {
  FmMeter m;
  m.peak = st_m_peak;
  st_m_peak = 0;
  m.min_gain = st_m_min_gain;
  st_m_min_gain = 1.0f;
  m.min_hf_gain = st_m_min_hf;
  st_m_min_hf = 1.0f;
  return m;
}
