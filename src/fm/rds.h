#pragma once
// RDS (Radio Data System, IEC 62106) encoder: station name (PS) and RadioText (the
// song title) on the 57 kHz subcarrier, for the 114 kHz multiplex. Plain C++ with no
// ESP32 headers, so test/host_test.cpp can check it on the laptop.
//
// The trick that makes it possible here: 57 kHz is exactly half of the 114 kHz update
// rate, so the subcarrier is simply (-1)^n times the slowly varying data signal. That
// only reproduces a carrier at 90 degrees to the pilot's third harmonic, and the
// standard allows exactly that ("in phase or in quadrature"). Multiplying by (-1)^n is
// left to the caller, which knows the slot's pilot phase.
//
// Data path per IEC 62106: 104-bit groups (4 blocks of 16 data + 10 check bits) at
// 1187.5 bit/s -> differential coding -> biphase symbols -> data-shaping filter
// (spectrum cos(pi f td / 4), i.e. a root-raised-cosine with roll-off 1 at half the bit
// period). 114000 / 1187.5 = 96 updates per bit.
#include <math.h>
#include <stdint.h>
#include <string.h>

namespace rds {

constexpr int kSlotsPerBit = 96;
constexpr int kSpanBits = 5;  // one shaped symbol lasts 5 bits (its tails are < 0.5% beyond)
constexpr int kWaveLen = kSlotsPerBit * kSpanBits;

enum Offset { A, B, C, Cp, D };
constexpr uint16_t kOffset[5] = {0x0FC, 0x198, 0x168, 0x350, 0x1B4};

// 10-bit check word of a 16-bit block: remainder of info * x^10 by
// g(x) = x^10 + x^8 + x^7 + x^5 + x^4 + x^3 + 1.
inline uint16_t crc(uint16_t info) {
  uint16_t reg = 0;
  for (int i = 15; i >= 0; i--) {
    const int msb = (reg >> 9) & 1;
    reg = (reg << 1) & 0x3FF;
    if (msb ^ ((info >> i) & 1)) reg ^= 0x1B9;
  }
  return reg;
}

// 26-bit block as transmitted (first bit = bit 25).
inline uint32_t block(uint16_t info, Offset o) { return ((uint32_t)info << 10) | (crc(info) ^ kOffset[o]); }

// UTF-8 -> characters any RDS radio can show: plain ASCII as is (except the four
// positions where the RDS character table differs from ASCII), Turkish and other
// accented Latin letters as their base letter, typographic quotes/dashes as ASCII,
// anything else '?'. Returns the number of characters written (no terminator).
inline size_t to_rds_text(const char *in, char *out, size_t max) {
  // U+00C0..U+00FF and U+0100..U+017F, base letters
  static const char kLatin1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
  static const char kLatinA[] =
      "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiJjJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUu"
      "UuUuWwYyYZzZzZzs";
  size_t n = 0;
  const unsigned char *p = (const unsigned char *)in;
  while (*p && n < max) {
    uint32_t cp;
    int len;
    if (*p < 0x80) {
      cp = *p, len = 1;
    } else if ((*p & 0xE0) == 0xC0) {
      cp = *p & 0x1F, len = 2;
    } else if ((*p & 0xF0) == 0xE0) {
      cp = *p & 0x0F, len = 3;
    } else if ((*p & 0xF8) == 0xF0) {
      cp = *p & 0x07, len = 4;
    } else {
      p++;  // stray continuation byte
      continue;
    }
    int i = 1;
    for (; i < len && (p[i] & 0xC0) == 0x80; i++) cp = (cp << 6) | (p[i] & 0x3F);
    p += i;
    if (i < len) cp = '?';  // truncated sequence
    char c;
    if (cp == '$') c = 'S';  // RDS puts a currency sign at 0x24, a bar at 0x5E, etc.
    else if (cp == '^' || cp == '~') c = '-';
    else if (cp == '`') c = '\'';
    else if (cp >= 0x20 && cp < 0x7F) c = (char)cp;
    else if (cp == 0xA0) c = ' ';
    else if (cp >= 0xC0 && cp <= 0xFF) c = kLatin1[cp - 0xC0];
    else if (cp >= 0x100 && cp <= 0x17F) c = kLatinA[cp - 0x100];
    else if (cp >= 0x2010 && cp <= 0x2015) c = '-';
    else if (cp == 0x2018 || cp == 0x2019) c = '\'';
    else if (cp == 0x201C || cp == 0x201D) c = '"';
    else if (cp == 0x2026) c = '.';
    else if (cp < 0x20) continue;  // control characters
    else c = '?';
    out[n++] = c;
  }
  return n;
}

struct Encoder {
  // ---- what is sent (change between groups only: use the setters) ----
  uint16_t pi = 0x3BF0;  // programme identification: any code no local station uses
  uint8_t pty = 0;       // programme type: none
  bool stereo = false;   // "decoder identification" stereo flag
  char ps[8] = {'B', 'T', '-', 'F', 'M', ' ', ' ', ' '};
  char rt[64] = {};
  int rt_segments = 0;  // RadioText groups needed (0 = no RadioText)
  bool ab = false;      // RadioText A/B flag: toggles when the text changes (radio clears it)

  // ---- state ----
  float wave[kWaveLen];  // contribution of one biphase '1' symbol over its 5-bit span
  uint32_t group[4] = {};
  int bit_pos = 104;  // next bit of `group` (104 = build the next group first)
  int slot = 0;       // update slot within the current bit
  uint8_t hist = 0;   // differentially coded bits of the last 5 symbols (bit 0 = newest)
  uint8_t diff = 0;
  int seq = 0, ps_seg = 0, rt_seg = 0;
  uint32_t groups_sent = 0;

  // Root-raised-cosine (roll-off 1, symbol time T): its spectrum is cos(pi f T / 2) up
  // to 1/T, which with T = td/2 is the RDS data-shaping filter.
  static double rrc(double t, double T) {
    const double x = 4.0 * t / T;
    if (fabs(fabs(x) - 1.0) < 1e-9) return 1.0;  // limit at t = +/-T/4
    return 4.0 / M_PI * cos(2.0 * M_PI * t / T) / (1.0 - x * x);
  }

  void init() {
    const double fs = kSlotsPerBit * 1187.5, td = 1.0 / 1187.5;
    // Biphase symbol for a '1': +impulse at the start of the bit, -impulse half a bit
    // later, each shaped. wave[k] is its value k slots after the bit starts, with a 2-bit
    // delay so the left tails fit in.
    for (int k = 0; k < kWaveLen; k++) {
      const double t = k / fs - 2.0 * td;
      wave[k] = (float)(rrc(t, td / 2) - rrc(t - td / 2, td / 2));
    }
    // Scale so that no bit pattern can exceed +/-1.
    float worst = 0;
    for (int i = 0; i < kSlotsPerBit; i++) {
      float s = 0;
      for (int d = 0; d < kSpanBits; d++) s += fabsf(wave[i + kSlotsPerBit * d]);
      if (s > worst) worst = s;
    }
    for (int k = 0; k < kWaveLen; k++) wave[k] /= worst;
  }

  void set_ps(const char *s, size_t n) {
    for (int i = 0; i < 8; i++) ps[i] = i < (int)n ? s[i] : ' ';
  }
  // n = 0 removes the RadioText.
  void set_rt(const char *s, size_t n) {
    if (n > 64) n = 64;
    char t[64];
    memset(t, ' ', 64);
    memcpy(t, s, n);
    if (n < 64) t[n] = '\r';  // end marker: shorter texts send only the groups they need
    const int segs = n == 0 ? 0 : (int)(n < 64 ? (n + 1 + 3) / 4 : 16);
    if (segs == rt_segments && memcmp(t, rt, segs * 4) == 0) return;
    memcpy(rt, t, 64);
    rt_segments = segs;
    rt_seg = 0;
    ab = !ab;
  }

  // Block 2 common part: group type (4 bits), version A (0), TP = 0, PTY.
  uint16_t block_b(int type) const { return (uint16_t)((type << 12) | ((pty & 31) << 5)); }

  void build_group() {
    // Schedule: 4 x 0A (whole station name), then 4 x 2A (a quarter of a 64-character
    // RadioText) -> name every 0.7 s, full RadioText every 2.8 s.
    const bool text = rt_segments > 0 && seq >= 4;
    uint16_t b, c, d;
    if (!text) {
      const int a = ps_seg;
      ps_seg = (ps_seg + 1) & 3;
      // DI bits go out one per segment, d3 first; d0 (segment 3) = stereo
      const int di = a == 3 ? stereo : 0;
      b = block_b(0) | (1 << 3) /* music */ | (di << 2) | a;
      c = 0xE0CD;  // alternative frequencies: "none" + filler
      d = (uint16_t)(((uint8_t)ps[2 * a] << 8) | (uint8_t)ps[2 * a + 1]);
    } else {
      const int a = rt_seg;
      rt_seg = rt_seg + 1 >= rt_segments ? 0 : rt_seg + 1;
      b = block_b(2) | (ab << 4) | a;
      c = (uint16_t)(((uint8_t)rt[4 * a] << 8) | (uint8_t)rt[4 * a + 1]);
      d = (uint16_t)(((uint8_t)rt[4 * a + 2] << 8) | (uint8_t)rt[4 * a + 3]);
    }
    seq = (seq + 1) & 7;
    group[0] = block(pi, A);
    group[1] = block(b, B);
    group[2] = block(c, C);
    group[3] = block(d, D);
    bit_pos = 0;
    groups_sent++;
  }

  // Data signal for the next 114 kHz slot, within +/-1 (multiply by (-1)^n).
  inline float next() {
    if (slot == 0) {
      if (bit_pos == 104) build_group();
      const int bit = (group[bit_pos / 26] >> (25 - bit_pos % 26)) & 1;
      bit_pos++;
      diff ^= bit;  // differential coding: a '1' flips the symbol polarity
      hist = (uint8_t)((hist << 1) | diff);
    }
    float v = 0;
    for (int d = 0; d < kSpanBits; d++) {
      const float w = wave[slot + kSlotsPerBit * d];
      v += ((hist >> d) & 1) ? w : -w;
    }
    if (++slot == kSlotsPerBit) slot = 0;
    return v;
  }
};

}  // namespace rds
