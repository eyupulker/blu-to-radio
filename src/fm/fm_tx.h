#pragma once
#include <stddef.h>
#include <stdint.h>

struct FmStats {
  float carrier_mhz;      // centre frequency actually on air (stereo may shift it a little)
  bool stereo;            // pilot + L-R subcarrier on
  bool rds;               // RDS subcarrier on
  bool fast;              // 114 kHz engine (stereo and/or RDS): +/-19 kHz deviation
  uint32_t rds_groups;    // RDS groups sent since the engine started
  uint32_t skips;         // stereo: update slots skipped to keep the pilot phase-locked
  uint32_t mpx_underruns; // stereo: slots the core-0 producer hadn't computed in time
  uint32_t src_rate;
  uint32_t fill;          // samples waiting in the ring buffer
  float trim_ppm;         // resampler correction for BT-vs-ESP32 clock drift
  uint32_t underruns;     // ring ran dry while playing
  uint32_t overflows;     // samples dropped because the ring was full
  uint64_t samples_in;
  uint64_t samples_out;
  float peak;             // input peak since last read (1.0 = full scale)
  float min_gain;         // smallest full-band limiter gain since last read
  float min_hf_gain;      // smallest treble-boost gain (HF limiter) since last read
  float agc_gain;         // current automatic level control gain (1 = off / no boost)
  uint32_t crossings;     // byte-boundary crossings (3-write transitions) since last read
  uint32_t residuals;     // crossings that could not be fully cancelled since last read
  uint32_t late;          // timing resyncs (modulator fell >10 samples behind)
  uint32_t late_playing;  // ...of which while Bluetooth music was playing (audible ticks)
  float work_avg_us;      // modulator work per sample (budget: 22.7 us at 44.1 kHz)
  float work_max_us;
  float lag_max_us;       // worst lateness of a sample's register writes (timing jitter)
  uint32_t late5, late20; // samples written >5 us / >20 us late since last read
  float wsec_max_us;      // longest register-write section (1-3 writes, ~3.3 us each)
  bool playing;
};

// Configure the APLL + clock output pin (unmodulated carrier starts here).
void fm_begin(float mhz, float dev_khz, float gain, int drive, bool stereo);
// Start the modulator on core 1. Call last in setup(): it busy-loops at high
// priority, so a caller running on core 1 never gets the CPU back.
void fm_run();

// Returns false (and keeps the old frequency) if mhz is out of band or unusable.
bool fm_set_frequency(float mhz);
float fm_frequency_mhz();  // as set
float fm_on_air_mhz();     // centre actually transmitted (stereo rounds to a 39 kHz grid)

// Experimental FM stereo (pilot + 38 kHz subcarrier). Deviation drops to +/-19 kHz.
void fm_set_stereo(bool on);
bool fm_stereo();
float fm_deviation_khz();  // max deviation in the current mode
float fm_audio_share();    // fraction of that deviation the audio gets (pilot/RDS take the rest)

// RDS: station name (PS) and RadioText (e.g. the song title) on the 57 kHz subcarrier.
// Needs the 114 kHz engine, so like stereo it limits the deviation to +/-19 kHz.
// Text is UTF-8; Turkish and other accented letters are sent as plain letters.
void fm_set_rds(bool on);
bool fm_rds();
void fm_rds_set_ps(const char *utf8);    // up to 8 characters
void fm_rds_set_text(const char *utf8);  // up to 64 characters; "" = no RadioText
void fm_rds_set_pi(uint16_t pi);
void fm_rds_get(char ps[9], char text[65], uint16_t *pi);  // what is being sent
// Why a frequency is unusable, or nullptr if it is fine.
const char *fm_check_frequency(float mhz, float dev_khz);

void fm_set_deviation_khz(float khz);
void fm_set_gain(float gain);
void fm_set_agc(bool on);         // slow automatic level control (boost only, up to +12 dB)
void fm_set_hf_limiter(bool on);  // limit the pre-emphasis treble boost before the whole signal
void fm_set_drive(int drive);
// hz <= 0 turns the tone off. While a tone is on, Bluetooth audio is muted.
void fm_set_tone(float hz, float level);
bool fm_tone_on();

// Producer side (Bluetooth task): interleaved stereo int16.
void fm_push_audio(const int16_t *lr, size_t frames);
void fm_set_source_rate(uint32_t hz);

// reset = false leaves the "since last read" fields for the next reader.
FmStats fm_read_stats(bool reset = true);
// Level meter for the companion app, with its own "since last read" state.
struct FmMeter {
  float peak;         // input peak (1.0 = full scale)
  float min_gain;     // smallest full-band limiter gain
  float min_hf_gain;  // smallest treble limiter gain
};
FmMeter fm_read_meter();
bool fm_playing();           // Bluetooth audio is streaming (not paused, no test tone)
uint32_t fm_samples_out();   // modulator progress counter (for the stall watchdog)

// Diagnostic: average (and worst) time of one analog-bus register write, in us.
float fm_measure_bus_write_us(int count, float *max_us);  // also resets the "since last read" fields
