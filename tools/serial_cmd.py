#!/usr/bin/env python3
"""Send console commands to the running ESP32 (no reset) and print the replies.

Usage: tools/serial_cmd.py "status" "rf" [--wait 3] [--port /dev/ttyUSB0]
Each command gets --wait seconds to answer.
"""
import argparse
import sys
import time

import serial

ap = argparse.ArgumentParser()
ap.add_argument("commands", nargs="+")
ap.add_argument("--port", default="/dev/ttyUSB0")
ap.add_argument("--wait", type=float, default=2.0)
args = ap.parse_args()

s = serial.Serial()
s.port = args.port
s.baudrate = 115200
s.timeout = 0.1
# Leave DTR/RTS at their open() default (both asserted): with the usual
# two-transistor auto-reset circuit that keeps EN and GPIO0 high (no reset).
s.open()
time.sleep(0.2)
s.reset_input_buffer()
for cmd in args.commands:
    s.write((cmd + "\n").encode())
    end = time.time() + args.wait
    while time.time() < end:
        chunk = s.read(4096)
        if chunk:
            sys.stdout.write(chunk.decode("utf-8", "replace"))
            sys.stdout.flush()
s.close()
