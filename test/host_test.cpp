// Laptop-side tests for the pure-logic parts of the firmware (no ESP32 needed):
//   tools/host_test.sh
#include <math.h>
#include <stdio.h>

#include <initializer_list>

#include "../src/fm/button.h"
#include "../src/fm/dsp.h"
#include "../src/fm/rds.h"
#include "../src/fm/tuning.h"

#include <random>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(cond, ...)                         \
  do {                                           \
    if (!(cond)) {                               \
      printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
      printf(__VA_ARGS__);                       \
      printf("\n");                              \
      g_fail++;                                  \
    }                                            \
  } while (0)

static const float PI2 = 6.28318531f;
static float db(float x) { return 20.0f * log10f(x); }

// ---- interpolation ---------------------------------------------------------
// Gain of an interpolator at fraction t for a sine of frequency f (fs = 44.1 kHz):
// interpolate between samples of a unit sine and compare with the true value.
template <class F>
static float interp_gain(F interp, float f, float t) {
  const float w = PI2 * f / 44100.0f;
  float worst = 0, best = 10;
  for (int ph = 0; ph < 64; ph++) {  // many phases; amplitude = max |value| over them
    const float p0 = ph * PI2 / 64;
    float peak = 0;
    for (int n = 0; n < 200; n++) {
      const float y0 = sinf(p0 + w * (n - 1)), y1 = sinf(p0 + w * n), y2 = sinf(p0 + w * (n + 1)),
                  y3 = sinf(p0 + w * (n + 2));
      const float v = fabsf(interp(y0, y1, y2, y3, t));
      if (v > peak) peak = v;
    }
    if (peak > worst) worst = peak;
    if (peak < best) best = peak;
  }
  return worst;
}

static void test_rsqrt() {
  printf("rsqrt\n");
  float worst = 0;
  for (float x = 1e-6f; x < 4.0f; x *= 1.01f) worst = fmaxf(worst, fabsf(dsp::rsqrt(x) * sqrtf(x) - 1.0f));
  CHECK(worst < 1e-5f, "relative error %.2g", worst);
}

static void test_interpolation() {
  printf("interpolation\n");
  auto lin = [](float, float y1, float y2, float, float t) { return y1 + (y2 - y1) * t; };
  auto cub = [](float y0, float y1, float y2, float y3, float t) { return dsp::cubic(y0, y1, y2, y3, t); };
  // exact on the sample points and for straight lines
  CHECK(dsp::cubic(3, 5, 7, 9, 0) == 5, "t=0 must return y1");
  CHECK(fabsf(dsp::cubic(3, 5, 7, 9, 1) - 7) < 1e-6f, "t=1 must return y2");
  CHECK(fabsf(dsp::cubic(3, 5, 7, 9, 0.25f) - 5.5f) < 1e-6f, "straight line must stay straight");
  for (float f : {10000.0f, 15000.0f}) {
    const float gl = interp_gain(lin, f, 0.5f), gc = interp_gain(cub, f, 0.5f);
    printf("  %5.0f Hz at the midpoint: linear %+.1f dB, cubic %+.1f dB\n", f, db(gl), db(gc));
    CHECK(gc > gl, "cubic must lose less treble than linear at %.0f Hz", f);
  }
  CHECK(db(interp_gain(cub, 10000, 0.5f)) > -1.0f, "cubic at 10 kHz should be within 1 dB");
}

// ---- AGC -------------------------------------------------------------------
// Feed a sine of amplitude amp for `secs`; returns the final gain.
static float agc_run(dsp::Agc &agc, float amp, float secs) {
  const int n = (int)(secs * 44100);
  float g = agc.gain;
  for (int i = 0; i < n; i++) {
    const float s = amp * sinf(PI2 * 440.0f * i / 44100.0f);
    g = agc.process(s * s);
  }
  return g;
}

static void test_agc() {
  printf("agc\n");
  dsp::Agc agc;
  agc.init(44100);
  float g = agc_run(agc, 0.5f, 5);  // loud master (RMS -9 dB): leave it alone
  CHECK(fabsf(g - 1.0f) < 1e-6f, "loud music must not be boosted (gain %.3f)", g);

  agc.init(44100);
  g = agc_run(agc, 0.0707f, 12);  // RMS 0.05 (-26 dB): wants 0.18 / 0.05 = 3.6
  printf("  quiet podcast (-26 dB) after 12 s: %+.1f dB\n", db(g));
  CHECK(fabsf(g - 3.6f) < 0.1f, "quiet material should reach the target (gain %.2f, want 3.6)", g);

  const float before = g;
  g = agc_run(agc, 1e-4f, 5);  // pause/fade below the gate: hold
  CHECK(fabsf(g - before) < 0.01f, "silence must hold the gain (%.3f -> %.3f)", before, g);

  g = agc_run(agc, 0.5f, 0.3f);  // loud song starts right after the podcast
  printf("  loud song 0.3 s after the podcast: %+.1f dB\n", db(g));
  CHECK(g < 1.3f, "gain must come down within 0.3 s when it gets loud (gain %.2f)", g);

  agc.init(44100);
  g = agc_run(agc, 0.02f, 20);  // -37 dB: would want +22 dB, capped
  CHECK(fabsf(g - dsp::Agc::kMaxGain) < 1e-3f, "boost must stop at +12 dB (gain %.2f)", g);

  agc.init(44100);
  g = agc_run(agc, 0.0707f, 1);  // the boost rises slowly (no sudden jumps)
  CHECK(db(g) < 2.0f, "gain must rise at most ~1.5 dB/s (%.1f dB after 1 s)", db(g));
}

// ---- pre-emphasis + limiter ------------------------------------------------
struct LimResult {
  float low_amp;  // amplitude of the 300 Hz part in the output
  float peak;     // largest output sample after the first 50 ms
};

static LimResult limiter_run(bool hf_first) {
  dsp::Emphasis<1> e;
  e.init(44100, 50, 0.85f);
  const int n = 44100;
  double ci = 0, cq = 0;
  float peak = 0;
  for (int i = 0; i < n; i++) {
    const float t = i / 44100.0f;
    float x = 0.6f * sinf(PI2 * 300 * t) + 0.25f * sinf(PI2 * 10000 * t);  // vocal + cymbal
    e.process(&x, hf_first);
    if (i > 2205) {
      if (fabsf(x) > peak) peak = fabsf(x);
      ci += x * sinf(PI2 * 300 * t);
      cq += x * cosf(PI2 * 300 * t);
    }
  }
  const int m = n - 2206;
  return {(float)(2.0 * sqrt(ci * ci + cq * cq) / m), peak};
}

static void test_limiter() {
  printf("pre-emphasis limiter\n");
  const LimResult old = limiter_run(false), hf = limiter_run(true);
  printf("  300 Hz 'vocal' under a loud 10 kHz 'cymbal': full-band limiter %+.1f dB, HF-first %+.1f dB\n",
         db(old.low_amp / 0.6f), db(hf.low_amp / 0.6f));
  CHECK(old.peak <= 0.85f + 1e-4f, "full-band limiter overshoot: %.4f", old.peak);
  CHECK(hf.peak <= 0.85f + 1e-4f, "HF-first limiter overshoot: %.4f", hf.peak);
  CHECK(fabsf(db(hf.low_amp / 0.6f)) < 0.5f, "HF-first must leave the vocal level alone (%.2f)", hf.low_amp);
  CHECK(db(old.low_amp / 0.6f) < -3.0f, "test should show the old limiter ducking the vocal");

  // a too-loud low note alone: the full-band stage still has to catch it
  dsp::Emphasis<2> e;
  e.init(38000, 50, 0.85f);
  float peak = 0;
  for (int i = 0; i < 38000; i++) {
    float lr[2] = {1.2f * sinf(PI2 * 100 * i / 38000.0f), 0.3f};
    e.process(lr, true);
    if (i > 1900) peak = fmaxf(peak, fmaxf(fabsf(lr[0]), fabsf(lr[1])));
  }
  CHECK(peak <= 0.85f + 1e-4f, "stereo: loud bass must still be limited (peak %.4f)", peak);
}


// ---- RDS -------------------------------------------------------------------
// Syndrome as computed by the gr-rds decoder (written independently of rds::crc);
// a valid block gives the syndrome of its offset word.
static unsigned syndrome26(uint32_t m) {
  unsigned reg = 0;
  for (int i = 26; i > 0; i--) {
    reg = (reg << 1) | ((m >> (i - 1)) & 1);
    if (reg & (1 << 10)) reg ^= 0x5B9;
  }
  for (int i = 10; i > 0; i--) {
    reg <<= 1;
    if (reg & (1 << 10)) reg ^= 0x5B9;
  }
  return reg & 0x3FF;
}
static const unsigned SYN_A = 383, SYN_B = 14, SYN_C = 303, SYN_CP = 748, SYN_D = 663;

static void test_rds_blocks() {
  printf("rds blocks\n");
  std::mt19937 rng(1);
  int bad = 0;
  for (int i = 0; i < 2000; i++) {
    const uint16_t info = rng();
    bad += syndrome26(rds::block(info, rds::A)) != SYN_A;
    bad += syndrome26(rds::block(info, rds::B)) != SYN_B;
    bad += syndrome26(rds::block(info, rds::C)) != SYN_C;
    bad += syndrome26(rds::block(info, rds::Cp)) != SYN_CP;
    bad += syndrome26(rds::block(info, rds::D)) != SYN_D;
  }
  CHECK(bad == 0, "%d blocks have the wrong syndrome", bad);
  uint32_t flipped = rds::block(0x1234, rds::A) ^ (1u << 13);  // one bit error is noticed
  CHECK(syndrome26(flipped) != SYN_A, "a flipped bit must break the syndrome");

  char out[64];
  struct { const char *in, *want; } cases[] = {
      {"Bar\xc4\xb1\xc5\x9f Man\xc3\xa7o \xe2\x80\x93 D\xc3\xb6nence", "Baris Manco - Donence"},
      {"\xc4\xb0stanbul'da A\xc4\x9flar\xc4\xb1m", "Istanbul'da Aglarim"},
      {"\xc5\x9e\xc4\x9e\xc3\x9c\xc3\x96\xc3\x87 \xc5\x9f\xc4\x9f\xc3\xbc\xc3\xb6\xc3\xa7", "SGUOC sguoc"},
      {"Ke$ha", "KeSha"},
      {"\xf0\x9f\x8e\xb5 x", "? x"},
  };
  for (auto &c : cases) {
    const size_t n = rds::to_rds_text(c.in, out, sizeof out);
    CHECK(std::string(out, n) == c.want, "text '%s' -> '%s'", c.want, std::string(out, n).c_str());
  }
}

// Collect groups straight from the encoder (no radio path).
static void test_rds_groups() {
  printf("rds groups\n");
  rds::Encoder e;
  e.init();
  e.stereo = true;
  e.set_rt("Hello", 5);  // 5 chars + end marker -> 2 groups
  CHECK(e.rt_segments == 2, "RadioText 'Hello' should need 2 groups (got %d)", e.rt_segments);
  std::string ps(8, '?');
  int ps_seen = 0, rt_seen = 0, di = -1;
  bool ab_first = e.ab;
  for (int g = 0; g < 16; g++) {
    e.build_group();
    const uint16_t b = e.group[1] >> 10, d = e.group[3] >> 10, c = e.group[2] >> 10;
    CHECK((e.group[0] >> 10) == e.pi, "block 1 must be the PI code");
    const int type = b >> 12;
    if (type == 0) {
      const int a = b & 3;
      ps[2 * a] = (char)(d >> 8), ps[2 * a + 1] = (char)(d & 0xFF);
      if (a == 3) di = (b >> 2) & 1;
      CHECK((b >> 3) & 1, "music flag");
      ps_seen++;
    } else if (type == 2) {
      CHECK(((b >> 4) & 1) == ab_first, "A/B flag must stay put while the text is unchanged");
      CHECK((b & 15) < 2, "only the needed RadioText segments are sent");
      if ((b & 15) == 1) CHECK(c == ('o' << 8 | '\r'), "end marker after 'Hello'");
      rt_seen++;
    }
  }
  CHECK(ps == "BT-FM   ", "station name '%s'", ps.c_str());
  CHECK(di == 1, "stereo flag must be set in segment 3");
  CHECK(ps_seen == 8 && rt_seen == 8, "schedule: %d name / %d text groups (want 8/8)", ps_seen, rt_seen);
  e.set_rt("Hello", 5);
  CHECK(e.ab == ab_first, "same text again must not toggle A/B");
  e.set_rt("World!", 6);
  CHECK(e.ab != ab_first, "new text must toggle A/B (radios clear the old one)");
}

// The full path: 114 kHz multiplex with audio, pilot and RDS -> rounded to whole
// register steps with error feedback and 1% skipped slots (as run_stereo does) ->
// each value held until the next update (the APLL keeps its frequency) -> a receiver
// that knows nothing about our phase: I/Q mix at 57 kHz, low-pass, squaring phase
// estimate, biphase symbol decision, differential decoding, block sync by syndrome.
static void test_rds_on_air() {
  printf("rds on air (simulated receiver)\n");
  rds::Encoder enc;
  enc.init();
  enc.stereo = true;
  enc.set_ps("Radyo 1", 7);
  char rt[64];
  const size_t rt_n = rds::to_rds_text("Bar\xc4\xb1\xc5\x9f Man\xc3\xa7o - D\xc3\xb6nence", rt, 64);
  enc.set_rt(rt, rt_n);

  const int SLOTS = 114000 * 6, UP = 8;  // 6 s
  const float PILOT6[6] = {0, 0.8660254f, 0.8660254f, 0, -0.8660254f, -0.8660254f};
  const float SUB3[3] = {0, 0.8660254f, -0.8660254f};
  std::mt19937 rng(7);
  std::uniform_real_distribution<float> uni(0, 1);
  // transmitter
  std::vector<float> dev((size_t)SLOTS * UP);
  float e_acc = 0;
  int cur = 128;
  double rds_pow = 0;
  std::vector<float> base(SLOTS);
  for (int n = 0; n < SLOTS; n++) {
    const float t = n / 114000.0f;
    const float m = 0.5f * sinf(PI2 * 1000 * t), s = 0.4f * sinf(PI2 * 3000 * t);
    const float r = enc.next();
    base[n] = r;
    rds_pow += r * r;
    const float mpx = 0.8f * (m + s * SUB3[n % 3]) + 0.1f * PILOT6[n % 6] + 0.1f * r * ((n & 1) ? -1.0f : 1.0f);
    const float x = 128.0f + mpx * 125.0f;
    if (uni(rng) < 0.01f) {  // bus busy: slot skipped, old value stays, feedback reset
      e_acc = 0;
    } else {
      int q = (int)(x - e_acc + 0.5f);
      q = q < 0 ? 0 : (q > 255 ? 255 : q);
      cur = q;
      e_acc += q - x;
      e_acc = e_acc > 16 ? 16 : (e_acc < -16 ? -16 : e_acc);
    }
    for (int k = 0; k < UP; k++) dev[(size_t)n * UP + k] = (float)(cur - 128);
  }
  // spectrum of the data signal: nothing beyond ~2.4 kHz from the subcarrier
  auto band_power = [&](float f) {  // Goertzel power at f (Hz) of base[] (sampled at 114 kHz)
    const double w = 2 * M_PI * f / 114000.0, c = 2 * cos(w);
    double s1 = 0, s2 = 0;
    for (int n = 0; n < 114000; n++) {
      const double s0 = base[n] + c * s1 - s2;
      s2 = s1, s1 = s0;
    }
    return s1 * s1 + s2 * s2 - c * s1 * s2;
  };
  double in_band = 0, out_band = 0;
  for (float f = 100; f <= 2300; f += 100) in_band += band_power(f);
  for (float f = 2700; f <= 6000; f += 100) out_band += band_power(f);
  printf("  data signal outside +/-2.5 kHz: %.0f dB below the inside\n", 10 * log10(in_band / out_band));
  CHECK(in_band / out_band > 1e3, "RDS spectrum must stay within ~2.4 kHz of 57 kHz");

  // receiver: mix to baseband at 912 kHz, average over one 57 kHz cycle (16 samples)
  const int RX = 16, NB = (int)(dev.size() / RX);  // 57 kHz baseband rate, 48 samples per bit
  std::vector<float> I(NB), Q(NB);
  for (int j = 0; j < NB; j++) {
    double si = 0, sq = 0;
    for (int k = 0; k < RX; k++) {
      const float v = dev[(size_t)j * RX + k], a = PI2 * k / RX;
      si += v * cosf(a);
      sq -= v * sinf(a);
    }
    I[j] = (float)si / RX, Q[j] = (float)sq / RX;
  }
  // low-pass ~3 kHz (windowed sinc, 97 taps at 57 kHz)
  const int TAPS = 97;
  std::vector<float> h(TAPS);
  for (int k = 0; k < TAPS; k++) {
    const double x = k - (TAPS - 1) / 2.0, fc = 3000.0 / 57000.0;
    h[k] = (float)((x == 0 ? 2 * fc : sin(2 * M_PI * fc * x) / (M_PI * x)) * (0.54 - 0.46 * cos(2 * M_PI * k / (TAPS - 1))));
  }
  std::vector<float> fi(NB, 0), fq(NB, 0);
  for (int j = TAPS; j < NB; j++)
    for (int k = 0; k < TAPS; k++) fi[j] += h[k] * I[j - k], fq[j] += h[k] * Q[j - k];
  // BPSK phase from the squared signal (ambiguity of 180 degrees is fine: differential code)
  double re2 = 0, im2 = 0;
  for (int j = 0; j < NB; j++) re2 += fi[j] * fi[j] - fq[j] * fq[j], im2 += 2 * fi[j] * fq[j];
  const double ph = 0.5 * atan2(im2, re2);
  std::vector<float> bb(NB);
  for (int j = 0; j < NB; j++) bb[j] = (float)(fi[j] * cos(ph) + fq[j] * sin(ph));
  // biphase decision: first half-bit minus second half-bit, best timing of 48
  const int SPB = 48;
  int best_tau = 0;
  double best = 0;
  for (int tau = 0; tau < SPB; tau++) {
    double e = 0;
    for (int j = tau + SPB * 4; j + SPB < NB; j += SPB) {
      double v = 0;
      for (int k = 0; k < SPB / 2; k++) v += bb[j + k] - bb[j + SPB / 2 + k];
      e += fabs(v);
    }
    if (e > best) best = e, best_tau = tau;
  }
  std::vector<int> sym;
  for (int j = best_tau + SPB * 4; j + SPB < NB; j += SPB) {
    double v = 0;
    for (int k = 0; k < SPB / 2; k++) v += bb[j + k] - bb[j + SPB / 2 + k];
    sym.push_back(v > 0);
  }
  std::vector<int> bits;
  for (size_t k = 1; k < sym.size(); k++) bits.push_back(sym[k] ^ sym[k - 1]);
  auto word = [&](size_t at) {
    uint32_t w = 0;
    for (int k = 0; k < 26; k++) w = (w << 1) | bits[at + k];
    return w;
  };
  // sync on A,B,(C|C'),D, then walk group by group
  size_t start = 0;
  bool synced = false;
  for (; start + 104 <= bits.size(); start++) {
    if (syndrome26(word(start)) == SYN_A && syndrome26(word(start + 26)) == SYN_B &&
        syndrome26(word(start + 78)) == SYN_D) {
      synced = true;
      break;
    }
  }
  CHECK(synced, "receiver never found a valid group");
  if (!synced) return;
  std::string ps(8, '?'), text(64, '?');
  int blocks = 0, good = 0;
  for (size_t g = start; g + 104 <= bits.size(); g += 104) {
    const uint32_t w[4] = {word(g), word(g + 26), word(g + 52), word(g + 78)};
    const bool ok[4] = {syndrome26(w[0]) == SYN_A, syndrome26(w[1]) == SYN_B, syndrome26(w[2]) == SYN_C,
                        syndrome26(w[3]) == SYN_D};
    for (bool k : ok) blocks++, good += k;
    if (!(ok[0] && ok[1] && ok[2] && ok[3])) continue;
    const uint16_t b = w[1] >> 10, c = w[2] >> 10, d = w[3] >> 10;
    if ((w[0] >> 10) != enc.pi) continue;
    if ((b >> 12) == 0) ps[2 * (b & 3)] = (char)(d >> 8), ps[2 * (b & 3) + 1] = (char)(d & 0xFF);
    if ((b >> 12) == 2) {
      const int a = b & 15;
      text[4 * a] = (char)(c >> 8), text[4 * a + 1] = (char)(c & 0xFF);
      text[4 * a + 2] = (char)(d >> 8), text[4 * a + 3] = (char)(d & 0xFF);
    }
  }
  const size_t cr = text.find('\r');
  const std::string got_rt = cr == std::string::npos ? text : text.substr(0, cr);
  printf("  decoded name '%s', text '%s', %d of %d blocks valid\n", ps.c_str(), got_rt.c_str(), good, blocks);
  CHECK(ps == "Radyo 1 ", "station name decoded as '%s'", ps.c_str());
  CHECK(got_rt == std::string(rt, rt_n), "RadioText decoded as '%s'", got_rt.c_str());
  CHECK(good >= blocks * 99 / 100, "too many bad blocks: %d of %d", blocks - good, blocks);
}

// ---- BOOT button -------------------------------------------------------------
// Presses described as (down_ms, up_ms) pairs; returns the gestures seen.
static int run_button(const uint32_t (*presses)[2], int n, Gesture *out) {
  ButtonDecoder b;
  int k = 0, got = 0;
  for (uint32_t t = 0; t < 10000; t += 5) {
    bool down = false;
    for (k = 0; k < n; k++)
      if (t >= presses[k][0] && t < presses[k][1]) down = true;
    const Gesture g = b.update(down, t);
    if (g != Gesture::None) out[got++] = g;
  }
  return got;
}

static void test_button() {
  printf("button\n");
  Gesture g[8];
  const uint32_t one[][2] = {{100, 250}};
  CHECK(run_button(one, 1, g) == 1 && g[0] == Gesture::Single, "single press");
  const uint32_t two[][2] = {{100, 220}, {400, 520}};
  CHECK(run_button(two, 2, g) == 1 && g[0] == Gesture::Double, "double press");
  const uint32_t three[][2] = {{100, 200}, {350, 450}, {600, 700}};
  CHECK(run_button(three, 3, g) == 1 && g[0] == Gesture::Triple, "triple press");
  const uint32_t four[][2] = {{100, 200}, {350, 450}, {600, 700}, {850, 950}};
  CHECK(run_button(four, 4, g) == 1 && g[0] == Gesture::Quad, "four presses");
  const uint32_t hold[][2] = {{100, 1700}};
  CHECK(run_button(hold, 1, g) == 1 && g[0] == Gesture::Hold, "1.6 s hold");
  const uint32_t lhold[][2] = {{100, 3500}};
  CHECK(run_button(lhold, 1, g) == 1 && g[0] == Gesture::LongHold, "3.4 s hold");
  const uint32_t bounce[][2] = {{100, 110}, {115, 260}, {262, 268}};  // contact bounce
  CHECK(run_button(bounce, 3, g) == 1 && g[0] == Gesture::Single, "bounce must count as one press");
  const uint32_t apart[][2] = {{100, 200}, {1000, 1100}};  // two presses, far apart
  CHECK(run_button(apart, 2, g) == 2 && g[0] == Gesture::Single && g[1] == Gesture::Single,
        "presses 0.8 s apart are two singles");
}

// ---- carrier fraction --------------------------------------------------------
static void test_tuning() {
  printf("carrier fraction (synthesizer beats)\n");
  // What the car radio played on 2026-11-03: 108.0 MHz used F = 52429, which beats
  // against 4/5 at 1 x 610.35 Hz (plus harmonics).
  int q = 0;
  const int m = tuning::lowest_beat(52429, 128, &q);
  CHECK(m == 1 && q == 5, "F=52429 should beat at 1 x 610 Hz against q=5 (got %d x, q=%d)", m, q);

  const tuning::Carrier c = tuning::carrier_for(108.0);
  CHECK(tuning::beat_free(c.frac, 33, 128), "108.0 MHz still beats at %.0f Hz",
        tuning::lowest_beat(c.frac, 128) * tuning::kBeatHz);
  const double off108 = (c.whole + c.frac / 65536.0 - 10.8) * 10e6;  // 10 MHz per multiplier unit

  int bad = 0, n = 0;
  double worst = 0, worst_mhz = 0;
  for (int i = 875; i <= 1080; i++) {
    const double mhz = i / 10.0, mul = mhz * 0.1;
    const double f0 = (mul - floor(mul)) * 65536.0;
    if (f0 < 600 || f0 > 65536 - 600) continue;  // next to 90.0/100.0: refused anyway (wrap)
    const tuning::Carrier t = tuning::carrier_for(mhz);
    const double off = (t.whole + t.frac / 65536.0 - mul) * 10e6;
    n++;
    if (!tuning::beat_free(t.frac, 33, 128)) {
      bad++;
      printf("  %.1f MHz still beats at %.0f Hz\n", mhz, tuning::lowest_beat(t.frac, 128) * tuning::kBeatHz);
    }
    if (fabs(off) > fabs(worst)) worst = off, worst_mhz = mhz;
  }
  CHECK(bad == 0, "%d of %d channels still beat in the audio band", bad, n);
  CHECK(fabs(worst) < 4000, "carrier moved %.0f Hz at %.1f MHz", worst, worst_mhz);
  printf("  108.0 MHz moves %+.0f Hz; largest move in the band %+.0f Hz (%.1f MHz), %d channels\n", off108, worst,
         worst_mhz, n);
}

int main() {
  test_tuning();
  test_rsqrt();
  test_interpolation();
  test_agc();
  test_limiter();
  test_button();
  test_rds_blocks();
  test_rds_groups();
  test_rds_on_air();
  printf(g_fail ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", g_fail);
  return g_fail ? 1 : 0;
}
