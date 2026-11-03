#!/bin/sh
# Build and run the laptop-side tests (DSP blocks and button logic).
set -e
cd "$(dirname "$0")/.."
out="${TMPDIR:-/tmp}/blu-to-radio-host-test"
g++ -std=c++17 -O2 -Wall -Wextra -o "$out" test/host_test.cpp
"$out"
