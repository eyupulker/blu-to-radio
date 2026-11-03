# blu-to-radio: Bluetooth → FM transmitter on a bare ESP32

Your phone streams music to the ESP32 over Bluetooth (A2DP), and the ESP32 rebroadcasts
it as a mono FM signal (default **107.9 MHz**) that any car or home radio can tune to.
There is no FM module. The RF carrier comes from the ESP32's own audio PLL (APLL),
retuned 44,100 times per second.

```
phone ──A2DP──▶ ESP32 ──(APLL, FM)──▶ GPIO16 ─▶ 220 Ω ─▶ π low-pass ─▶ wire antenna
                  └──(DAC, audio)──▶ GPIO25   (optional: feeds an external transmitter)
```

Requires an **original ESP32** (ESP32-D0WD, WROOM-32/32E, DevKit V1). The S2/S3/C3/C6
chips either lack the APLL clock output or lack Bluetooth Classic.

## Hardware

| ESP32 pin | Connect to |
|-----------|------------|
| **GPIO16** (often labelled RX2) | 220 Ω series resistor → π filter → antenna |
| GND | filter ground |
| GPIO25 | *(optional)* audio for the transistor-transmitter option |
| BOOT button | 1 press: play/pause · 2 presses: next track · 3 presses: previous track · hold 1 s (LED starts blinking): 1 kHz test tone · hold 3 s (LED flickers): stereo/mono |
| LED (GPIO2) | solid = phone connected, blinking = test tone |

**Low-pass filter.** This one is needed for real use. The pin outputs a square wave, so
without a filter it also radiates at 324 MHz, 540 MHz and so on:

```
GPIO16 ──[220 Ω]──┬──[ L 120 nH ]──┬──── antenna (30–75 cm wire)
                  │                │
                [C 27 pF]        [C 27 pF]
                  │                │
GND ──────────────┴────────────────┘
```

L is about 6–7 turns of 0.5–0.8 mm enamelled wire on a 5 mm form (a drill bit), air
core, roughly 6 mm long. Together with the two 27 pF capacitors this gives a cutoff
near 125 MHz, so 108 MHz passes and the 3rd harmonic is down about 25 dB. 22 pF
capacitors are also fine.

**Keep the power low.** A 10–30 cm wire is plenty inside a car. The `drive` command
lowers the pin's drive strength further. Unlicensed FM transmitters are only legal at
very low power: in Turkey and the EU the limit is the 50 nW ERP short-range-device rule
used by car FM transmitters.

## Build & flash (PlatformIO)

```bash
pio run -e fm -t upload        # main firmware
pio device monitor             # console, 115200 baud
```

Then pair your phone with **"BT-FM 107.9"** (no PIN), tune the radio to **107.9**, and
play music. The ESP32 reconnects to the last phone automatically on power-up.

The whole signal (carrier ± deviation) has to stay inside 87.5–108.0 MHz, because
108.0–118 MHz is aircraft radio navigation. At the full ±75 kHz deviation that makes
**87.6–107.9 MHz** usable; `freq` refuses anything closer to the edges.

## Control from your phone (Android)

The ESP32 also runs a Bluetooth serial console next to the music connection:

1. Install **"Serial Bluetooth Terminal"** (Kai Morich) from the Play Store.
2. ☰ → Devices → *Bluetooth Classic* → **BT-FM 107.9** (already paired) → connect.
3. Type any command below, e.g. `freq 107.7` or `stereo on`. Music keeps playing.

Tip: long-press the app's M1–M7 buttons to store one-tap commands. iPhones don't allow
classic Bluetooth serial, so this is Android-only. USB serial (115200 baud) still works too.

## Console commands (phone or USB)

| command | what it does |
|---------|--------------|
| `status` | frequency, Bluetooth state, buffer, levels, modulator timing, restart history |
| `freq 107.7` | change frequency (saved; the Bluetooth name follows) |
| `stereo on` / `stereo off` | **experimental** FM stereo, or mono (saved) — see below |
| `volume fixed` / `volume phone` | fixed (default): ignore the phone's volume slider and always send full level; set the loudness with the radio's knob. Less hiss than turning the phone down. |
| `agc on` / `agc off` | automatic level control (default on): lifts quiet tracks and podcasts by up to +12 dB, never turns loud music down |
| `hf on` / `hf off` | treble limiter (default on): a loud cymbal or "s" no longer turns the whole mix down — see below |
| `dev 75` | max deviation in kHz, 5–75 (75 = standard broadcast loudness) |
| `gain 1.0` | input gain before the limiter |
| `drive 0..3` | RF pin drive strength (default 3 = max) |
| `tone [on\|off\|Hz]` | transmit a test tone instead of Bluetooth audio (stereo: left only) |
| `rf` | **on-chip check**: measures the carrier on GPIO16 and the modulation depth |
| `demod` | measures deviation of what is on air (content below ~50 Hz) |
| `bus` | diagnostic: time of one analog-bus register write |
| `crash` | details of the last recorded crash (task, program counter, backtrace) |

`tools/serial_cmd.py status rf` sends commands without resetting the board.

Settings are saved to flash when the music pauses, or 20 s after the last change while
it plays (a flash write pauses the transmitter for a few ms, which is an audible click).
`freq` and `stereo` save right away, since they interrupt the signal anyway.

## Unattended use (car)

- **Restart history.** `status` ends with the reason for the last start (power-on, crash,
  watchdog, power dip) and counts of each since this firmware was flashed. A power dip
  is typical when a car's USB socket sags while the engine starts.
- **Crash records.** After a crash or watchdog restart, a summary of the ESP32's core
  dump (task, program counter, backtrace) is kept in flash until it's replaced by the
  next one; `crash` prints it with the command to decode it on the laptop. Decoding
  needs the `firmware.elf` of the build that crashed, so keep a copy of what you flash.
- **Watchdogs.** If the transmitter stops producing samples for 3 s, the board restarts
  and reports "transmitter stalled"; if the console task hangs for 8 s, the task
  watchdog restarts it. Either way the phone reconnects automatically.

## How it works (and what was measured on this chip)

`env:probe` (`pio run -e probe -t upload`) is a hardware self-test. It routes the APLL
to each candidate pin and counts edges with the ESP32's own pulse counter (PCNT):

| finding | measured |
|---------|----------|
| GPIO0 / CLK_OUT1 goes through the I2S divider, whose "÷1" is really ÷2 | APLL 10 MHz → 5.000 MHz on GPIO0. **GPIO0 tops out at 62.5 MHz, so it can't carry 108 MHz.** |
| GPIO16/17 (EMAC clock out) carry the APLL undivided | APLL 10 MHz → 10.000 MHz |
| GPIO16 really toggles at FM-band rates | PCNT samples at 80 MHz, so 90/100/108 MHz alias to 10.000/20.000/28.000 MHz exactly |
| APLL locks at 108 MHz (VCO 432 MHz, o_div 0); ±491 fraction LSB = ±75 kHz | −74.7 / +75.2 kHz |
| Retuning needs only the fraction registers (no SDM reset, no recalibration) | ✓ |
| One analog-bus register write | 3.3 µs with Bluetooth off, **~5.4 µs with Bluetooth running** |
| The two fraction bytes are **not** latched together: a half-written value is on air for ~3.3 µs | +37 LSB average shift in an asymmetric test |
| Fix: 3-write crossing sequence whose two intermediate states cancel | residual ≤ ~4% of an uncancelled crossing (at the test's noise floor) |
| Bluetooth radio (core 0) shares the analog-bus lock, delaying ~100 writes/s by 5–35 µs | every write is timestamped; the phase error goes into the error-feedback quantizer |

Signal chain (on core 1, one pass per 44.1 kHz sample): Bluetooth PCM (core 0) →
lock-free ring buffer (~93 ms) → clock-drift tracking → gain → automatic level control
→ mono → **50 µs pre-emphasis** (Turkey/EU; set `PREEMPH_US` to 75 for the Americas)
→ treble limiter → peak limiter → 15 kHz elliptic low-pass (−56 dB at the 19 kHz
stereo pilot) → fraction quantizer with error feedback → APLL registers. Bluetooth and
the console run on core 0.

- **Clock drift.** The phone's and the ESP32's crystals differ by some ppm, so the buffer
  slowly fills or drains. For a 44.1 kHz phone, samples are taken one-to-one and the
  *transmitter's update rate* follows the phone's clock instead (`drift trim` in
  `status`), so the audio isn't interpolated at all. Earlier builds interpolated
  linearly, and because the interpolation point swept slowly from 0 to 1, the treble
  dipped and recovered about once a second (−2.4 dB at 10 kHz, −6.4 dB at 15 kHz at the
  worst point). 48 kHz phones and the stereo path use 4-point cubic interpolation
  (−0.7 dB at 10 kHz at the worst point).
- **Treble limiter.** Pre-emphasis boosts the treble (about +11 dB at 10 kHz), so loud
  cymbals and "s" sounds reach the limit first. The treble limiter first takes back only
  that boost, as broadcast processors do; the whole signal is turned down only if it is
  still too loud. `hf off` restores the plain whole-signal limiter for comparison.

The DSP blocks and the button logic have laptop-side tests: `tools/host_test.sh`.

## Experimental stereo (`stereo on`)

A real FM-stereo multiplex: 0.9·(M + S·sin 38 kHz) + 0.1·19 kHz pilot, so the radio's
STEREO light should come on. In stereo mode the `tone` / BOOT-button test tone plays in
the **left channel only**, which is an easy separation test.

The catch is speed. The multiplex needs ≥114,000 updates per second, and with Bluetooth
running one analog-bus write takes ~5.4 µs. So:

- only the low register byte may change: deviation is **±19 kHz instead of ±75 kHz**,
  about 12 dB quieter than mono (turn the radio up; expect more hiss);
- the carrier sits on the nearest 39 kHz grid point (107.9 → 107.910 MHz);
- the work is split across cores: core 0 builds the multiplex (38 kHz L/R DSP, ×3
  interpolation filter, pilot/subcarrier) ~27 ms ahead, core 1 writes one register every
  8.77 µs and skips slots rather than drifting when the bus is busy, so the pilot stays
  phase-locked;
- the bus is ~60% busy, and Bluetooth dropped during tests at 152 kHz and 114 kHz; whether
  that was caused by stereo is still being checked. Safety net: if the Bluetooth link drops
  while in stereo, the transmitter falls back to mono by itself.

Measured on the chip (set to 108.0, before the band-edge rule): carrier 107.9881 MHz (expected 107.9883), left-only test tone
±6.9 kHz (expected ±6.9 kHz), ~1% of slots skipped.

## Option 2: external transistor transmitter

GPIO25 outputs the same processed audio (pre-emphasized, limited, 8-bit DAC) that is
sent over the air. You can feed it through a 1–10 µF coupling capacitor and a
potentiometer into a classic single-transistor (BC547/2N3904) FM oscillator. That
oscillator will drift with temperature, so expect to retune now and then.

## Limitations

- Full-loudness audio is mono; stereo is the reduced-loudness experimental mode above.
  No RDS (song titles) — that needs a dedicated FM chip such as the QN8027.
- 90.0 and 100.0 MHz (±~85 kHz) can't be used: the PLL fraction would wrap during
  modulation. Every other channel from 87.6 to 107.9 works.
- Saving settings pauses the modulator for a few milliseconds (a short click), so it waits
  for a pause in the music (or 20 s); a setting changed less than 20 s before the power
  is cut while music plays is lost.
- The console has no password: anyone who can pair (no PIN, like commercial car
  transmitters) can also send commands.
