#pragma once

// ---- RF -------------------------------------------------------------------
// GPIO16 = EMAC_CLK_OUT: the only path measured to carry the APLL *undivided*.
// (GPIO0 / CLK_OUT1 goes through the I2S divider, whose minimum is /2 -> max 62.5 MHz.)
#define RF_PIN 16
#define FM_DEFAULT_MHZ 107.9f  // top channel whose +/-75 kHz swing stays below 108.0
#define FM_MIN_MHZ 87.5f        // band edges: the whole signal (centre +/- deviation) stays inside;
#define FM_MAX_MHZ 108.0f       // above 108.0 MHz is aircraft radio navigation
#define RF_DRIVE_DEFAULT 3  // pad drive strength 0..3 (~5/10/20/40 mA); max helps a bare board

// ---- Audio ----------------------------------------------------------------
#define MOD_RATE_HZ 44100     // APLL retune rate (one update per output sample)
#define PREEMPH_US 50.0f      // Turkey/Europe use 50 us (Americas: 75 us)
#define MAX_DEV_KHZ_DEFAULT 75.0f
#define GAIN_DEFAULT 1.0f
#define LIMIT_THRESHOLD 0.85f  // leaves room for the 15 kHz low-pass overshoot

// ---- Other I/O ------------------------------------------------------------
#define DAC_PIN 25     // DAC1: same processed audio, for an external transmitter (option 2)
#define LED_PIN 2      // on = Bluetooth connected, blinking = test tone
#define BUTTON_PIN 0   // BOOT button: play/pause, next, previous, test tone, stereo (see main.cpp)

#define BT_NAME_PREFIX "BT-FM"
