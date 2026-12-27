// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "pattern.h"

static unsigned intensity(unsigned column, unsigned y)
{
    // White outer border and a dark quiet zone for overscan/geometry.
    if (column == 1 || column == 38 || y == 8 || y == 231)
        return 15;
    if (column < 2 || column >= 38 || y < 9 || y > 230)
        return 0;

    // 16 grayscale steps, two 8-pixel groups each, black to white.
    if (y >= 32 && y < 96 && column >= 4 && column < 36)
        return (column - 4) / 2;

    // Crosshatch for focus, centering and geometry.
    if (y >= 112 && y < 184 && column >= 4 && column < 36)
        return (((column - 4) / 2 + (y - 112) / 16) % 2) ? 15 : 0;

    // Gray field with a bright center cross.
    if (y >= 192 && y < 216 && column >= 4 && column < 36) {
        if ((column >= 19 && column <= 20) || (y >= 202 && y < 206))
            return 15;
        return 7;
    }

    return 0;
}

void draw_test_pattern(uint32_t *framebuffer)
{
    for (unsigned y = 0; y < PATTERN_HEIGHT; ++y) {
        for (unsigned column = 0; column < PATTERN_WIDTH / PIXELS_PER_WORD; ++column) {
            // Replicate a single 4-bit grayscale value across the group.
            const uint32_t pixel = intensity(column, y);
            framebuffer[y * (PATTERN_WIDTH / PIXELS_PER_WORD) + column] =
                pixel * UINT32_C(0x11111111);
        }
    }
}
