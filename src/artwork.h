// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

void artwork_init(void);
void artwork_run(void);
bool artwork_load(const char *url, void *workspace, size_t capacity);
void artwork_clear(void);
void artwork_set_pattern(bool enabled);
bool artwork_pattern_enabled(void);

void artwork_setup(bool enabled);
bool artwork_preview(uint32_t *out, size_t offset, size_t words);
unsigned artwork_fps_tenths(void);
bool artwork_ready(void);
bool artwork_effects(void);
void artwork_set_effects(bool enabled);
bool artwork_thumbnail(uint32_t *out);
