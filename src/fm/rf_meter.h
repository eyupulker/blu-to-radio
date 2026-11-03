#pragma once
#include <stdint.h>

// On-chip RF check, no extra hardware: the PCNT peripheral samples the RF pin
// at the 80 MHz APB clock, so a carrier at F MHz (87.5..108) shows up as an
// alias at F - 80 MHz, which PCNT can count. Measured on the real chip:
// 90/100/108 MHz -> 10/20/28 MHz alias, exact to a few Hz.

void rf_meter_begin(int gpio);

// Average carrier frequency over `ms` milliseconds (Hz). Audio is zero-mean,
// so this reads the center frequency even while transmitting. nominal_hz only
// needs to be within a few MHz; it is used to repair PCNT wrap races.
double rf_measure_carrier_hz(uint32_t ms, double nominal_hz);

// Frequency offset from nominal_hz (Hz) in `count` consecutive windows of
// `window_us` each, i.e. a crude FM demodulator. Returns windows written.
int rf_measure_windows(float *out_hz, int count, uint32_t window_us, double nominal_hz);
