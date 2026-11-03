#include "rf_meter.h"

#include <Arduino.h>
#include <math.h>

#include "driver/gpio.h"
#include "driver/pcnt.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#include "soc/io_mux_reg.h"
#include "soc/pcnt_struct.h"

namespace {
constexpr pcnt_unit_t UNIT = PCNT_UNIT_0;
constexpr int16_t HLIM = 30000;
constexpr double APB_HZ = 80e6;
volatile int32_t s_wraps = 0;
int s_gpio = -1;

void IRAM_ATTR on_wrap(void *) { s_wraps = s_wraps + 1; }

// Total count; may be short by exactly HLIM if a wrap's ISR is still pending.
int64_t read_total() {
  int32_t w1, w2;
  uint32_t c;
  do {
    w1 = s_wraps;
    c = PCNT.cnt_unit[UNIT].cnt_val;
    w2 = s_wraps;
  } while (w1 != w2);
  return (int64_t)w1 * HLIM + (int16_t)c;
}

// Fix up a missed/pending wrap using a rough expectation of the count.
int64_t fix_wraps(int64_t delta, double expected) {
  return delta + (int64_t)llround((expected - (double)delta) / HLIM) * HLIM;
}

double alias_to_carrier(double alias_hz) { return APB_HZ + alias_hz; }

// Read the CPU cycle counter and the edge count as one atomic pair. Without this,
// a task switch between the two reads (core 0 is busy with Bluetooth and the stereo
// producer) adds tens of kHz of error to a 4 ms window.
portMUX_TYPE s_pair_mux = portMUX_INITIALIZER_UNLOCKED;
void read_pair(uint32_t &ccount, int64_t &count) {
  portENTER_CRITICAL(&s_pair_mux);
  ccount = xthal_get_ccount();
  count = read_total();
  portEXIT_CRITICAL(&s_pair_mux);
}
}  // namespace

void rf_meter_begin(int gpio) {
  s_gpio = gpio;
  pcnt_config_t c = {};
  c.pulse_gpio_num = PCNT_PIN_NOT_USED;
  c.ctrl_gpio_num = PCNT_PIN_NOT_USED;
  c.channel = PCNT_CHANNEL_0;
  c.unit = UNIT;
  c.pos_mode = PCNT_COUNT_INC;
  c.neg_mode = PCNT_COUNT_DIS;
  c.lctrl_mode = PCNT_MODE_KEEP;
  c.hctrl_mode = PCNT_MODE_KEEP;
  c.counter_h_lim = HLIM;
  c.counter_l_lim = -10;
  pcnt_unit_config(&c);
  pcnt_filter_disable(UNIT);
  pcnt_event_enable(UNIT, PCNT_EVT_H_LIM);
  pcnt_isr_service_install(0);
  pcnt_isr_handler_add(UNIT, on_wrap, nullptr);
  pcnt_intr_enable(UNIT);
  // Read the pad's input buffer without changing its (clock-out) IO_MUX function.
  PIN_INPUT_ENABLE(GPIO_PIN_MUX_REG[gpio]);
  esp_rom_gpio_connect_in_signal(gpio, PCNT_SIG_CH0_IN0_IDX, false);
  pcnt_counter_clear(UNIT);
  pcnt_counter_resume(UNIT);
}

double rf_measure_carrier_hz(uint32_t ms, double nominal_hz) {
  const double cpu_hz = getCpuFrequencyMhz() * 1e6;
  // ccount wraps every ~17.9 s at 240 MHz; keep ms well below that
  uint32_t t0, t1;
  int64_t c0, c1;
  read_pair(t0, c0);
  delay(ms);
  read_pair(t1, c1);
  const double dt = (uint32_t)(t1 - t0) / cpu_hz;
  const int64_t d = fix_wraps(c1 - c0, (nominal_hz - APB_HZ) * dt);
  return alias_to_carrier(d / dt);
}

int rf_measure_windows(float *out_hz, int count, uint32_t window_us, double nominal_hz) {
  const double cpu_hz = getCpuFrequencyMhz() * 1e6;
  const uint32_t win_cycles = (uint32_t)(window_us * (cpu_hz / 1e6));
  const double nominal_alias = nominal_hz - APB_HZ;
  uint32_t t_prev;
  int64_t c_prev;
  read_pair(t_prev, c_prev);
  for (int i = 0; i < count; i++) {
    while (xthal_get_ccount() - t_prev < win_cycles) {
    }
    uint32_t t;
    int64_t c;
    read_pair(t, c);
    const double dt = (uint32_t)(t - t_prev) / cpu_hz;
    const int64_t d = fix_wraps(c - c_prev, nominal_alias * dt);
    out_hz[i] = (float)(alias_to_carrier(d / dt) - nominal_hz);  // offset from nominal, Hz
    t_prev = t;
    c_prev = c;
  }
  return count;
}
