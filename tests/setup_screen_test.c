// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "setup_screen.h"
#include "pattern.h"
#include <assert.h>
#include <stdio.h>

static uint32_t frame[PATTERN_WORDS];

int main(void)
{
    setup_screen_prepare("ABCDEF012345");
    setup_screen_draw(frame, 125);
    puts("P5\n320 240\n255");
    for (int i = 0; i < PATTERN_WIDTH * PATTERN_HEIGHT; ++i) {
        unsigned pixel = (frame[i/8] >> (4 * (i%8))) & 15;
        int x = i % PATTERN_WIDTH, y = i / PATTERN_WIDTH;
        if (x >= 185 && x < 296 && y >= 61 && y < 172)
            assert(pixel == 0 || pixel == 15);
        putchar(17 * pixel);
    }
    return 0;
}
