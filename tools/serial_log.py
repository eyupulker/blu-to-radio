#!/usr/bin/env python3
"""Reset the ESP32 (via RTS -> EN) and print its serial output for N seconds.

Usage: tools/serial_log.py [seconds] [--port /dev/ttyUSB0] [--no-reset] [--until TEXT]
"""
import argparse
import sys
import time

import serial

ap = argparse.ArgumentParser()
ap.add_argument("seconds", type=float, nargs="?", default=10.0)
ap.add_argument("--port", default="/dev/ttyUSB0")
ap.add_argument("--baud", type=int, default=115200)
ap.add_argument("--no-reset", action="store_true")
ap.add_argument("--until", default=None, help="stop early once this text is seen")
args = ap.parse_args()

s = serial.Serial()
s.port = args.port
s.baudrate = args.baud
s.timeout = 0.1
if args.no_reset:
    # Leave DTR/RTS at their open() default (both asserted): with the usual
    # two-transistor auto-reset circuit that keeps EN and GPIO0 high.
    s.open()
else:
    s.dtr = False  # keep GPIO0 high (normal boot)
    s.rts = False
    s.open()
    s.rts = True  # EN low -> reset
    time.sleep(0.1)
    s.rts = False
deadline = time.time() + args.seconds
buf = b""
while time.time() < deadline:
    chunk = s.read(4096)
    if chunk:
        sys.stdout.write(chunk.decode("utf-8", "replace"))
        sys.stdout.flush()
        buf += chunk
        if args.until and args.until.encode() in buf:
            break
s.close()
