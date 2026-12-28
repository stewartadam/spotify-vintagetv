// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#pragma once
#include "pattern.h"
#include <stdbool.h>

// A stream packet contains two NUL-padded UTF-8 fields followed by 8-bit luma.
enum { SIDE = PATTERN_HEIGHT, FIELD = 256 };
typedef struct {
    char title[FIELD], link[FIELD];
    bool track_changed;
    uint32_t framebuffer[PATTERN_WORDS];
} PreviewFrame;

// Returns 1 for a complete frame, 0 while waiting and -1 at end of input.
int receive_frame(PreviewFrame *frame);
