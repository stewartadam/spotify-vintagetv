// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#pragma once
#include <stdint.h>

#define SETUP_SSID "VintageTV-Setup"
#define SETUP_ADDRESS "192.168.4.1"

// Prepare once before starting the display loop. Never expose this frame over HTTP.
void setup_screen_prepare(const char *password);
void setup_screen_draw(uint32_t *frame, uint32_t ms);
