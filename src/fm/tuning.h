#pragma once
// Choosing the APLL fraction for a carrier (pure logic, tested on the laptop).
//
// The APLL is a fractional-N synthesizer: a 16-bit fraction F, clocked by the 40 MHz
// crystal. When F/65536 sits close to a simple fraction p/q, the synthesizer's internal
// pattern drifts slowly against p/q and repeats at a beat of
//     40 MHz * |q*F - p*65536| / 65536      (a whole multiple of 610.35 Hz)
// which a radio plays as a buzz with a full row of harmonics. 108.0 MHz was the worst
// case: F = 52429 is 1/327680 away from 4/5, so it buzzed at exactly 610.35 Hz plus
// harmonics up to 20 kHz (recorded in a car on 2026-11-03, measured 610.38 Hz on a
// phone whose clock runs ~47 ppm slow against this ESP32's crystal).
//
// Every 0.1 MHz channel is near some p/q (they are all k/100 of 10 MHz), so we move the
// carrier by up to a few hundred Hz to a couple of kHz to a fraction whose beats all
// fall above the audio band. A radio can't tell: its own tuning is coarser than that.
#include <math.h>
#include <stdint.h>

namespace tuning {

constexpr double kBeatHz = 40e6 / 65536.0;  // 610.35 Hz: one step of the beat
constexpr int kMaxOffset = 24;              // LSB (152.6 Hz each): at most +/-3.7 kHz

// True when no p/q with q <= qmax beats below min_m * 610.35 Hz. An exact p/q (beat 0)
// is fine: its pattern repeats every q cycles, i.e. at 40 MHz/q, far above audio.
inline bool beat_free(int frac, int min_m, int qmax) {
  for (int q = 1; q <= qmax; q++) {
    const int r = (q * frac) & 0xFFFF;
    const int m = r < 32768 ? r : 65536 - r;
    if (m != 0 && m < min_m) return false;
  }
  return true;
}

// Lowest beat (in units of 610.35 Hz) of any p/q with q <= qmax, and that q.
inline int lowest_beat(int frac, int qmax, int *q_out = nullptr) {
  int best = 1 << 30, best_q = 0;
  for (int q = 1; q <= qmax; q++) {
    const int r = (q * frac) & 0xFFFF;
    const int m = r < 32768 ? r : 65536 - r;
    if (m != 0 && m < best) best = m, best_q = q;
  }
  if (q_out) *q_out = best_q;
  return best;
}

// The nearest fraction to `frac` that is quiet on air: its own beats (q <= 128) all
// above 20 kHz, and those of its neighbours within +/-3 LSB (where quiet music keeps
// the carrier most of the time) above 15 kHz for the strong low-q patterns (q <= 32).
// Returns `frac` unchanged if nothing within kMaxOffset qualifies (never seen).
inline int quiet_frac(int frac) {
  for (int a = 0; a <= kMaxOffset; a++) {
    for (int s = 0; s < (a ? 2 : 1); s++) {
      const int f = s ? frac - a : frac + a;
      bool ok = beat_free(f, 33, 128);  // 33 x 610 Hz = 20.1 kHz
      for (int j = -3; ok && j <= 3; j++) ok = beat_free(f + j, 25, 32);  // 15.3 kHz
      if (ok) return f;
    }
  }
  return frac;
}

// APLL multiplier for a carrier: f = 40 MHz * (whole + frac/65536) / 4, whole = 4 + sdm2.
struct Carrier {
  int whole;
  int frac;
};

inline Carrier carrier_for(double mhz) {
  const double mul = mhz * 1e6 * 4.0 / 40e6;
  int whole = (int)floor(mul);
  int frac = (int)lround((mul - whole) * 65536.0);
  frac = quiet_frac(frac);
  if (frac >= 65536) frac -= 65536, whole++;
  if (frac < 0) frac += 65536, whole--;
  return {whole, frac};
}

}  // namespace tuning
