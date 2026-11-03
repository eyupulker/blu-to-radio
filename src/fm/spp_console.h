#pragma once
#include <Print.h>
#include <stddef.h>

// Bluetooth serial (SPP) console, running next to the A2DP music connection.
// From an Android app such as "Serial Bluetooth Terminal", type the same
// commands as on the USB console (freq 107.9, stereo on, status, ...).
// iPhones don't allow classic SPP, so this is Android-only.

// Call after the A2DP sink has started (Bluedroid must be up).
void spp_console_begin(const char *service_name);

// Non-blocking: copies one received command line into buf and returns true.
bool spp_console_read_line(char *buf, size_t size);

// Output to the connected phone (dropped if nobody is connected).
Print &spp_out();
bool spp_console_connected();
