// Clock-path probe.
//
// Question this answers: which ESP32 pin can carry the APLL clock *undivided*?
// The FM plan needs ~108 MHz on a pin, and the APLL tops out at 125 MHz, so any
// extra /2 in the path makes the plan impossible on that path.
//
// Method: run the APLL at a low test frequency (10 MHz), route it out through
// each candidate path, and count the pin's edges with the PCNT peripheral via
// the GPIO matrix (pad input buffer -> PCNT, no external wiring needed).
#include <Arduino.h>
#include "driver/gpio.h"
#include "driver/pcnt.h"
#include "driver/periph_ctrl.h"
#include "esp_rom_gpio.h"
#include "esp_timer.h"
#include "soc/emac_ext_struct.h"
#include "soc/gpio_sig_map.h"
#include "soc/i2s_struct.h"
#include "soc/io_mux_reg.h"
#include "soc/rtc.h"

extern "C" {
void regi2c_ctrl_write_reg(uint8_t block, uint8_t host_id, uint8_t reg_add, uint8_t data);
uint8_t regi2c_ctrl_read_reg(uint8_t block, uint8_t host_id, uint8_t reg_add);
}
#define I2C_APLL 0x6D
#define I2C_APLL_HOSTID 3
#define APLL_DSDM2 7
#define APLL_DSDM1 8
#define APLL_DSDM0 9

static const pcnt_unit_t PU = PCNT_UNIT_0;
static const int16_t HLIM = 30000;
static volatile int32_t g_wraps = 0;

static void IRAM_ATTR pcnt_isr(void *) { g_wraps++; }

static void pcnt_setup() {
  pcnt_config_t c = {};
  c.pulse_gpio_num = PCNT_PIN_NOT_USED;
  c.ctrl_gpio_num = PCNT_PIN_NOT_USED;
  c.channel = PCNT_CHANNEL_0;
  c.unit = PU;
  c.pos_mode = PCNT_COUNT_INC;
  c.neg_mode = PCNT_COUNT_DIS;
  c.lctrl_mode = PCNT_MODE_KEEP;
  c.hctrl_mode = PCNT_MODE_KEEP;
  c.counter_h_lim = HLIM;
  c.counter_l_lim = -10;
  ESP_ERROR_CHECK(pcnt_unit_config(&c));
  pcnt_filter_disable(PU);
  pcnt_event_enable(PU, PCNT_EVT_H_LIM);
  ESP_ERROR_CHECK(pcnt_isr_service_install(0));
  ESP_ERROR_CHECK(pcnt_isr_handler_add(PU, pcnt_isr, nullptr));
  pcnt_intr_enable(PU);
}

// Feed a pad's input buffer to PCNT without changing the pad's IO_MUX function.
static void pcnt_attach(int gpio) {
  PIN_INPUT_ENABLE(GPIO_PIN_MUX_REG[gpio]);
  esp_rom_gpio_connect_in_signal(gpio, PCNT_SIG_CH0_IN0_IDX, false);
}

static double measure_hz(uint32_t window_us) {
  pcnt_counter_pause(PU);
  pcnt_counter_clear(PU);
  g_wraps = 0;
  int64_t t0 = esp_timer_get_time();
  pcnt_counter_resume(PU);
  while (esp_timer_get_time() - t0 < window_us) {
  }
  pcnt_counter_pause(PU);
  int64_t t1 = esp_timer_get_time();
  delayMicroseconds(50);  // let a pending wrap ISR run
  int16_t cur = 0;
  pcnt_get_counter_value(PU, &cur);
  double counts = (double)g_wraps * HLIM + cur;
  return counts * 1e6 / (double)(t1 - t0);
}

static double apll_formula_hz(uint32_t sdm2, uint32_t frac16, uint32_t odiv) {
  return 40e6 * (4.0 + sdm2 + frac16 / 65536.0) / (2.0 * (odiv + 2));
}

static void apll_set(uint32_t sdm2, uint32_t frac16, uint32_t odiv) {
  rtc_clk_apll_enable(true, frac16 & 0xFF, (frac16 >> 8) & 0xFF, sdm2, odiv);
}

static void i2s0_clk(uint32_t n) {
  I2S0.clkm_conf.val = 0;
  I2S0.clkm_conf.clkm_div_a = 1;
  I2S0.clkm_conf.clkm_div_b = 0;
  I2S0.clkm_conf.clkm_div_num = n;
  I2S0.clkm_conf.clka_en = 1;  // source = APLL
  I2S0.clkm_conf.clk_en = 1;
}

static void report(const char *what, double expect, double got) {
  Serial.printf("  %-44s expect %12.1f Hz  got %12.1f Hz  ratio %.4f\n", what, expect, got,
                expect > 0 ? got / expect : 0);
}

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\n=== clock probe ===");
  pcnt_setup();

  // 0) Validate the counter itself with an exact LEDC square wave (80 MHz / 16).
  ledcSetup(0, 5000000, 1);
  ledcAttachPin(4, 0);
  ledcWrite(0, 1);
  pcnt_attach(4);
  report("LEDC reference on GPIO4", 5e6, measure_hz(200000));
  ledcDetachPin(4);

  // 1) APLL at 10 MHz -> I2S0 MCLK -> CLK_OUT1 -> GPIO0.
  const uint32_t SDM2 = 6, ODIV = 18;  // 40 * 10 / 40 = 10 MHz
  apll_set(SDM2, 0, ODIV);
  const double apll = apll_formula_hz(SDM2, 0, ODIV);
  periph_module_enable(PERIPH_I2S0_MODULE);
  gpio_set_direction(GPIO_NUM_0, GPIO_MODE_INPUT_OUTPUT);
  PIN_FUNC_SELECT(PERIPHS_IO_MUX_GPIO0_U, FUNC_GPIO0_CLK_OUT1);
  REG_SET_FIELD(PIN_CTRL, CLK_OUT1, 0);  // CLK_OUT1 source = I2S0 clock
  pcnt_attach(0);
  Serial.println("GPIO0 (I2S0 MCLK via CLK_OUT1), APLL = 10 MHz:");
  const uint32_t ns[] = {1, 2, 3, 4, 8};
  for (uint32_t n : ns) {
    i2s0_clk(n);
    char label[64];
    snprintf(label, sizeof label, "clkm_div_num=%u (APLL/%u)", n, n);
    report(label, apll / n, measure_hz(200000));
  }
  i2s0_clk(4);

  // 2) APLL -> EMAC_CLK_OUT on GPIO16 and EMAC_CLK_OUT_180 on GPIO17.
  periph_module_enable(PERIPH_EMAC_MODULE);
  EMAC_EXT.ex_clk_ctrl.ext_en = 0;
  EMAC_EXT.ex_clk_ctrl.int_en = 1;
  EMAC_EXT.ex_oscclk_conf.clk_sel = 0;
  EMAC_EXT.ex_clkout_conf.div_num = 0;
  EMAC_EXT.ex_clkout_conf.h_div_num = 0;
  gpio_set_direction(GPIO_NUM_16, GPIO_MODE_INPUT_OUTPUT);
  gpio_set_direction(GPIO_NUM_17, GPIO_MODE_INPUT_OUTPUT);
  PIN_FUNC_SELECT(PERIPHS_IO_MUX_GPIO16_U, FUNC_GPIO16_EMAC_CLK_OUT);
  PIN_FUNC_SELECT(PERIPHS_IO_MUX_GPIO17_U, FUNC_GPIO17_EMAC_CLK_OUT_180);
  Serial.println("EMAC clock out, APLL = 10 MHz:");
  pcnt_attach(16);
  report("GPIO16 EMAC_CLK_OUT", apll, measure_hz(200000));
  pcnt_attach(17);
  report("GPIO17 EMAC_CLK_OUT_180", apll, measure_hz(200000));
  EMAC_EXT.ex_clk_ctrl.clk_en = 1;
  pcnt_attach(16);
  report("GPIO16 EMAC_CLK_OUT (+clk_en)", apll, measure_hz(200000));

  // 3) Does writing only DSDM0 (no SDM reset, no recalibration) retune the APLL?
  //    Measured through GPIO0 / clkm_div_num=4 to stay well inside PCNT range.
  Serial.println("Fractional retune without SDM reset (GPIO0, APLL/4):");
  pcnt_attach(0);
  double base = measure_hz(1000000);
  const uint32_t steps[] = {100, 1000, 10000};
  for (uint32_t st : steps) {
    regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM0, st & 0xFF);
    regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM1, st >> 8);
    double f = measure_hz(1000000);
    char label[64];
    snprintf(label, sizeof label, "frac16=%u (delta vs frac16=0)", st);
    report(label, (apll_formula_hz(SDM2, st, ODIV) - apll) / 4, f - base);
  }

  // 4) The real operating point: APLL ~108 MHz (VCO 432 MHz, o_div 0), seen through /16.
  Serial.println("Operating point 108 MHz (GPIO0, APLL/16):");
  const uint32_t frac108 = 52429;  // 40*(4+6+0.8)/4 = 108.000 MHz
  apll_set(6, frac108, 0);
  i2s0_clk(16);
  double f108 = measure_hz(1000000);
  report("APLL 108 MHz / 16", apll_formula_hz(6, frac108, 0) / 16, f108);
  // +/-491 LSB ~= +/-75 kHz deviation at 108 MHz
  const int devs[] = {-491, 491};
  for (int d : devs) {
    uint32_t fr = frac108 + d;
    regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM0, fr & 0xFF);
    regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM1, fr >> 8);
    double f = measure_hz(1000000);
    char label[64];
    snprintf(label, sizeof label, "deviation %+d LSB, x16 = RF delta", d);
    report(label, (apll_formula_hz(6, fr, 0) - apll_formula_hz(6, frac108, 0)), (f - f108) * 16);
  }

  // 5) Cost of one analog-bus register write (needed per audio sample).
  uint32_t c0 = xthal_get_ccount();
  for (int i = 0; i < 1000; i++)
    regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM0, (frac108 + (i & 7)) & 0xFF);
  uint32_t c1 = xthal_get_ccount();
  Serial.printf("regi2c write: %.2f us each (CPU %u MHz)\n", (c1 - c0) / 1000.0 / getCpuFrequencyMhz(),
                getCpuFrequencyMhz());

  // 6) Is a DSDM1:DSDM0 update atomic, or does the half-written value reach the VCO?
  //    Alternate A=0xCCFF <-> B=0xCD00 every 22.7 us (one 44.1 kHz sample) and
  //    choose the write order so both intermediate states are ~+256 LSB high.
  //    If intermediates are real, the average frequency rises measurably.
  Serial.println("Two-register update atomicity (APLL ~108 MHz, GPIO0 /16):");
  const uint32_t hold = 240000000 / 44100;
  auto alternate = [&](bool asym) {
    pcnt_counter_pause(PU);
    pcnt_counter_clear(PU);
    g_wraps = 0;
    int64_t t0 = esp_timer_get_time();
    pcnt_counter_resume(PU);
    uint32_t next = xthal_get_ccount();
    bool atB = false;
    while (esp_timer_get_time() - t0 < 1000000) {
      while ((int32_t)(xthal_get_ccount() - next) < 0) {
      }
      next += hold;
      if (!atB) {  // A -> B
        if (asym) {  // high first: passes through 0xCDFF
          regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM1, 0xCD);
          regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM0, 0x00);
        } else {  // low first: passes through 0xCC00
          regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM0, 0x00);
          regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM1, 0xCD);
        }
      } else {  // B -> A, low first: passes through 0xCDFF
        regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM0, 0xFF);
        regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, APLL_DSDM1, 0xCC);
      }
      atB = !atB;
    }
    pcnt_counter_pause(PU);
    int64_t t1 = esp_timer_get_time();
    delayMicroseconds(50);
    int16_t cur = 0;
    pcnt_get_counter_value(PU, &cur);
    return ((double)g_wraps * HLIM + cur) * 1e6 / (double)(t1 - t0);
  };
  const double lsb_rf = 40e6 / (4.0 * 65536);  // Hz per fraction LSB at o_div 0
  double f_sym = alternate(false) * 16, f_asym = alternate(true) * 16;
  double mid = apll_formula_hz(6, 0xCCFF, 0) + lsb_rf / 2;
  Serial.printf("  symmetric order : %+.0f Hz vs ideal midpoint\n", f_sym - mid);
  Serial.printf("  asymmetric order: %+.0f Hz vs ideal midpoint  -> shift %.1f LSB, "
                "implies ~%.2f us of half-written value per crossing\n",
                f_asym - mid, (f_asym - f_sym) / lsb_rf, (f_asym - f_sym) / lsb_rf / 256.0 * 22.676);

  // 6b) Does the firmware's 3-write crossing sequence cancel the half-written error?
  //     A=0xCCF0 <-> B=0xCD10 every 22.7 us. Each variant's average frequency shift
  //     (vs the ideal midpoint 0xCD00) is sum(intermediate error x duration) / (2 T).
  //     planner-up = L=0x90,H=0xCD,L=0x10: states -128 then +128 relative to B.
  {
    struct W { uint8_t reg, val; };
    const W up_planner[] = {{APLL_DSDM0, 0x90}, {APLL_DSDM1, 0xCD}, {APLL_DSDM0, 0x10}};
    const W up_Lfirst[] = {{APLL_DSDM0, 0x10}, {APLL_DSDM1, 0xCD}};  // passes 0xCC10: -256
    const W up_Hfirst[] = {{APLL_DSDM1, 0xCD}, {APLL_DSDM0, 0x10}};  // passes 0xCDF0: +224
    const W dn_Lfirst[] = {{APLL_DSDM0, 0xF0}, {APLL_DSDM1, 0xCC}};  // passes 0xCDF0: +256
    const W dn_planner[] = {{APLL_DSDM0, 0x70}, {APLL_DSDM1, 0xCC}, {APLL_DSDM0, 0xF0}};  // +128,-128
    auto run = [&](const W *up, int nu, const W *dn, int nd) {
      pcnt_counter_pause(PU);
      pcnt_counter_clear(PU);
      g_wraps = 0;
      int64_t t0 = esp_timer_get_time();
      pcnt_counter_resume(PU);
      uint32_t next = xthal_get_ccount();
      bool atB = false;
      while (esp_timer_get_time() - t0 < 2000000) {
        while ((int32_t)(xthal_get_ccount() - next) < 0) {
        }
        next += hold;
        const W *s = atB ? dn : up;
        const int ns = atB ? nd : nu;
        portDISABLE_INTERRUPTS();
        for (int i = 0; i < ns; i++) regi2c_ctrl_write_reg(I2C_APLL, I2C_APLL_HOSTID, s[i].reg, s[i].val);
        portENABLE_INTERRUPTS();
        atB = !atB;
      }
      pcnt_counter_pause(PU);
      int64_t t1 = esp_timer_get_time();
      delayMicroseconds(50);
      int16_t cur = 0;
      pcnt_get_counter_value(PU, &cur);
      double f = ((double)g_wraps * HLIM + cur) * 1e6 / (double)(t1 - t0) * 16;
      return (f - (apll_formula_hz(6, 0xCD00, 0))) / lsb_rf;  // shift in LSB
    };
    apll_set(6, 0xCCF0, 0);
    double v1 = run(up_planner, 3, dn_Lfirst, 2);
    double v2 = run(up_Lfirst, 2, dn_Lfirst, 2);
    double v3 = run(up_Hfirst, 2, dn_Lfirst, 2);
    double v4 = run(up_planner, 3, dn_planner, 3);
    Serial.println("3-write cancellation (shift vs ideal midpoint, LSB):");
    Serial.printf("  planner up + L-first down : %+.2f  (expect +256w/2T if planner cancels)\n", v1);
    Serial.printf("  L-first up + L-first down : %+.2f  (expect 0)\n", v2);
    Serial.printf("  H-first up + L-first down : %+.2f  (expect +480w/2T)\n", v3);
    Serial.printf("  planner up + planner down : %+.2f  (expect 0)\n", v4);
    const double w_us = v3 * 2 * 22.676 / 480;  // one write's effective duration
    const double planner_err = v1 * 2 * 22.676 / w_us - 256;  // LSB x writes left uncancelled
    Serial.printf("  -> one write lasts %.2f us; planner leaves %+.1f LSB-writes uncancelled "
                  "(a plain 2-write crossing leaves ~256)\n", w_us, planner_err);
    // Sweep the intermediate low byte: lx = 0x10 + k. Zero residual marks the best k.
    Serial.println("  sweep of crossing offset k (lx = lq + k), residual in LSB-writes:");
    for (int k = 120; k <= 152; k += 8) {
      const W up_k[] = {{APLL_DSDM0, (uint8_t)(0x10 + k)}, {APLL_DSDM1, 0xCD}, {APLL_DSDM0, 0x10}};
      double vk = run(up_k, 3, dn_Lfirst, 2) - v2;  // remove the measurement baseline
      Serial.printf("    k=%3d  residual %+6.1f\n", k, vk * 2 * 22.676 / w_us - 256);
    }
  }

  // 7) Does GPIO16 really toggle at FM-band rates? PCNT samples the pad at the
  //    80 MHz APB clock, so an F MHz square wave should alias to |F - 80| MHz.
  Serial.println("EMAC_CLK_OUT on GPIO16 at FM-band rates (expect alias |F-80MHz|):");
  pcnt_attach(16);
  struct { uint32_t sdm2, frac; } pts[] = {{5, 0}, {6, 0}, {6, 52429}, {6, 52429 + 491}};
  for (auto &p : pts) {
    apll_set(p.sdm2, p.frac, 0);
    double f = apll_formula_hz(p.sdm2, p.frac, 0);
    char label[64];
    snprintf(label, sizeof label, "APLL %.4f MHz -> alias", f / 1e6);
    report(label, fabs(f - 80e6), measure_hz(1000000));
  }
  Serial.println("=== probe done ===");
}

void loop() { delay(1000); }
