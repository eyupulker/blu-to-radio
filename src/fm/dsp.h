#pragma once
// Signal-processing blocks shared by the mono and stereo paths. Plain C++ with no
// ESP32 headers, so test/host_test.cpp can check them on the laptop.
#include <math.h>
#include <stdint.h>
#include <string.h>

#ifndef DSP_INLINE
#define DSP_INLINE inline __attribute__((always_inline))
#endif

namespace dsp {

// 1/sqrt(x) for x > 0, relative error below 1e-5. Inline, so the transmitter loop
// doesn't call into libm (which lives in flash).
DSP_INLINE float rsqrt(float x) {
  uint32_t i;
  memcpy(&i, &x, 4);
  i = 0x5f3759df - (i >> 1);
  float y;
  memcpy(&y, &i, 4);
  y *= 1.5f - 0.5f * x * y * y;  // three Newton steps
  y *= 1.5f - 0.5f * x * y * y;
  y *= 1.5f - 0.5f * x * y * y;
  return y;
}

// 4-point cubic (Catmull-Rom) interpolation between y1 (t = 0) and y2 (t = 1).
// At the midpoint it loses 0.7 dB at 10 kHz where straight-line interpolation
// loses 2.4 dB (fs = 44.1 kHz).
DSP_INLINE float cubic(float y0, float y1, float y2, float y3, float t) {
  const float c1 = 0.5f * (y2 - y0);
  const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
  const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
  return ((c3 * t + c2) * t + c1) * t + y1;
}

// Slow automatic level control (AGC). Lifts quiet material (podcasts, soft masters,
// a phone that sends a low level) towards broadcast loudness, so the FM deviation is
// used and the radio doesn't have to turn up hiss. It only ever boosts (gain
// 1..kMaxGain); loud music is left to the peak limiter, as before.
struct Agc {
  static constexpr int kBlock = 256;          // level measured over 256-sample blocks (5.8 ms)
  static constexpr float kTargetRms = 0.18f;  // about 15 dB below full scale
  static constexpr float kMaxGain = 4.0f;     // +12 dB
  static constexpr float kGateMs = 0.0056f * 0.0056f;  // -45 dB: pauses and fades hold the gain

  float a_rise = 0, a_fall = 0, a_down = 0, up_step = 1, a_smooth = 0;
  float ms = 0;  // smoothed mean square of the input
  float acc = 0;
  int count = 0;
  float gain = 1.0f;  // target gain, updated once per block
  float out = 1.0f;   // gain actually applied: smoothed per sample, so block steps can't click

  void init(float rate) {
    const float dt = kBlock / rate;
    a_rise = 1.0f - expf(-dt / 0.1f);           // level detector: follows a rise in ~0.1 s
    a_fall = 1.0f - expf(-dt / 1.5f);           //   and a drop in ~1.5 s
    a_down = 1.0f - expf(-dt / 0.1f);           // gain comes down within ~0.1 s
    up_step = powf(10.0f, 1.5f * dt / 20.0f);   // and goes up at most 1.5 dB/s
    a_smooth = 1.0f - expf(-1.0f / (0.01f * rate));
    ms = acc = 0;
    count = 0;
    gain = out = 1.0f;
  }

  // power: mean square of the current frame before this gain, e.g. (l*l + r*r) / 2.
  DSP_INLINE float process(float power) {
    acc += power;
    if (++count == kBlock) update();
    out += a_smooth * (gain - out);
    return out;
  }

  DSP_INLINE void update() {
    const float block = acc * (1.0f / kBlock);
    acc = 0;
    count = 0;
    if (block < kGateMs) return;  // quiet block: freeze level and gain
    if (ms == 0) ms = block;
    ms += (block > ms ? a_rise : a_fall) * (block - ms);
    float want = kTargetRms * rsqrt(ms);
    want = want < 1.0f ? 1.0f : (want > kMaxGain ? kMaxGain : want);
    if (want < gain) {
      gain += a_down * (want - gain);
    } else {
      gain *= up_step;
      if (gain > want) gain = want;
    }
  }
};

// FM pre-emphasis followed by peak limiting to `threshold`, for N channels (stereo
// channels share their gains so the image stays put).
//
// Pre-emphasis boosts the treble (about +11 dB at 10 kHz for 50 us), so cymbals and
// "s" sounds hit the limit first. With hf_first the limiter first takes back only
// that treble boost, as broadcast processors do, and turns the whole signal down
// only if it is still too loud. Without it, a cymbal ducks the vocals with it.
template <int N>
struct Emphasis {
  float a = 0, threshold = 0.85f;
  float rel = 0, rel_hf = 0;
  float prev[N] = {};
  float env = 0;
  float hf_gain = 1.0f;  // gain on the treble boost (1 = untouched), for the status display
  float gain = 1.0f;     // full-band gain applied to the last sample

  void init(float rate, float tau_us, float thr) {
    a = tau_us * 1e-6f * rate;
    threshold = thr;
    rel = expf(-1.0f / (0.05f * rate));     // full-band release ~50 ms
    rel_hf = expf(-1.0f / (0.03f * rate));  // treble release ~30 ms
  }

  // In place: x[0..N-1] in, pre-emphasized and limited out.
  DSP_INLINE void process(float *x, bool hf_first) {
    float h[N];  // the treble boost that pre-emphasis adds: y = x + a (x - x_prev)
    for (int i = 0; i < N; i++) {
      h[i] = a * (x[i] - prev[i]);
      prev[i] = x[i];
    }
    if (hf_first) {
      // Largest boost gain that keeps every channel within the threshold. If x alone
      // is already too loud, the boost goes entirely and the full-band stage does the rest.
      float req = 1.0f;
      for (int i = 0; i < N; i++) {
        const float y = x[i] + h[i];
        if (fabsf(y) > threshold) {
          const float r = fabsf(x[i]) >= threshold ? 0.0f : (copysignf(threshold, y) - x[i]) / h[i];
          if (r < req) req = r;
        }
      }
      const float released = 1.0f - (1.0f - hf_gain) * rel_hf;
      hf_gain = req < released ? req : released;  // any gain <= req is safe (linear in the gain)
      for (int i = 0; i < N; i++) h[i] *= hf_gain;
    } else {
      hf_gain = 1.0f;
    }
    float mag = 0;
    for (int i = 0; i < N; i++) {
      x[i] += h[i];
      const float m = fabsf(x[i]);
      if (m > mag) mag = m;
    }
    const float decayed = env * rel;
    env = mag > decayed ? mag : decayed;  // (comparing with the undecayed env let peaks slip through)
    gain = 1.0f;
    if (env > threshold) {
      gain = threshold / env;
      for (int i = 0; i < N; i++) x[i] *= gain;
    }
  }
};

}  // namespace dsp
