// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stddef.h>

// Only the application image for this partition layout is eligible.
#define RELEASE_BASE "https://stewartadam.github.io/spotify-vintagetv/firmware/"
#define RELEASE_TARGET "m5stamp-pico-4mb-ota"

typedef struct {
    char version[16];
    char sha256[65];
    size_t size;
    bool newer;
} Release;

bool release_parse(const char *json, const char *running, size_t capacity, Release *out);
