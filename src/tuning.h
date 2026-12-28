// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#pragma once
#include "pattern.h"
#include <stdbool.h>

enum {
    ART_SIDE = 240,
    ART_WORDS = ART_SIDE * ART_SIDE / PIXELS_PER_WORD,
    BLUR_SIDE = ART_SIDE / 4,
    ART_LEFT = (PATTERN_WIDTH - ART_SIDE) / 2
};

// The packed cover and TV buffer can reside in word-only RAM. The blur map
// needs byte-addressable storage. One cell holds the sum of 16 samples.
typedef struct {
    uint8_t sum[BLUR_SIDE][BLUR_SIDE];
} BlurMap;

typedef enum {
    TV_SYNC_LOCK,
    TV_VERTICAL_HOLD,
    TV_SURFING,
    TV_GHOST_RECEPTION,
    TV_FINE_TUNING,
    TV_WARM_UP,
    TV_ANTENNA,
    TV_FLYBACK,
    TV_SIGNAL_DRIFT,
    TV_SYNC_LOSS,
    TV_COLLAPSE,
    TV_GHOST_SEPARATION,
    TV_WEAK_BROADCAST,
    TV_TRACKING_FAILURE,
    TV_CLEAR,
    TV_STATIC,
    TV_EFFECT_COUNT
} TvEffect;

enum {
    INTRO_COUNT = TV_SIGNAL_DRIFT,
    OUTRO_COUNT = TV_CLEAR - TV_SIGNAL_DRIFT,
    FADE_OUT_MS = 5000
};

// One state per display. Phase regenerates a pair of random fields per row
// without retaining an extra image. Scratch rows live off the ESP task stack.
typedef struct {
    uint32_t rng, seed, focus_start, last_ms;
    uint16_t fade_in, clear, hold;
    TvEffect intro, outro, active, last_outro;
    float travel;
    uint16_t phase[ART_SIDE];
    uint8_t picture[PATTERN_WIDTH];
    int8_t grain[PATTERN_WIDTH];
} Tuning;

const char *tuning_name(TvEffect effect);
void tuning_init(Tuning *state, uint32_t seed, uint32_t now_ms);
void tuning_track(Tuning *state, uint32_t now_ms);
void tuning_prepare(BlurMap *map, const uint32_t *art);
// A null cover draws continuously animated idle snow.
void tuning_draw(uint32_t *screen, const uint32_t *art, const BlurMap *map, Tuning *state,
                 uint32_t now_ms, bool enabled);
