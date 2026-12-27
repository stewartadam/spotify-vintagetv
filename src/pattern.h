// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#pragma once
#include <stdint.h>

enum { PATTERN_WIDTH = 320, PATTERN_HEIGHT = 240, PIXELS_PER_WORD = 8 };
enum { PATTERN_WORDS = PATTERN_WIDTH * PATTERN_HEIGHT / PIXELS_PER_WORD };

// Every word covers eight equal 4-bit grayscale pixels. 32-bit writes
// are required because the video library can allocate the buffer in IRAM.
void draw_test_pattern(uint32_t *framebuffer);
