// Laptop-side tests for the pure-logic parts of the firmware (no ESP32 needed):
//   tools/host_test.sh
#include <math.h>
#include <stdio.h>

#include <initializer_list>

#include "../src/fm/button.h"
#include "../src/fm/dsp.h"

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

int main() {
  test_rsqrt();
  test_interpolation();
  test_agc();
  test_limiter();
  test_button();
  printf(g_fail ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", g_fail);
  return g_fail ? 1 : 0;
}
