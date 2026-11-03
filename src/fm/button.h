#pragma once
#include <stdint.h>

// BOOT-button gestures. Call update() every few ms with the button state; it returns
// a gesture once it is complete: 1-4 short presses after a 0.4 s pause, holds on
// release (so a 1 s hold and a 3 s hold can't be confused).
enum class Gesture : uint8_t { None, Single, Double, Triple, Quad, Hold, LongHold };

struct ButtonDecoder {
  static constexpr uint32_t kDebounceMs = 30;   // shorter presses are contact bounce
  static constexpr uint32_t kGapMs = 400;       // pause that ends a press sequence
  static constexpr uint32_t kHoldMs = 1000;
  static constexpr uint32_t kLongHoldMs = 3000;

  bool down = false;
  uint32_t t_down = 0, t_up = 0;
  uint8_t presses = 0;

  // Milliseconds the button has been held (0 when up), e.g. for LED feedback.
  uint32_t held_ms(uint32_t now) const { return down ? now - t_down : 0; }

  Gesture update(bool pressed, uint32_t now) {
    if (pressed && !down) {
      down = true;
      t_down = now;
      return Gesture::None;
    }
    if (!pressed && down) {
      down = false;
      const uint32_t held = now - t_down;
      if (held >= kLongHoldMs) {
        presses = 0;
        return Gesture::LongHold;
      }
      if (held >= kHoldMs) {
        presses = 0;
        return Gesture::Hold;
      }
      if (held >= kDebounceMs) {
        presses++;
        t_up = now;
      }
      return Gesture::None;
    }
    if (!down && presses && now - t_up >= kGapMs) {
      const uint8_t n = presses;
      presses = 0;
      return n == 1 ? Gesture::Single : n == 2 ? Gesture::Double : n == 3 ? Gesture::Triple : Gesture::Quad;
    }
    return Gesture::None;
  }
};
