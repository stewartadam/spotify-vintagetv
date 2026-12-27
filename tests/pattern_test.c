// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../src/pattern.h"

static uint32_t guarded[PATTERN_WORDS + 2];

static uint32_t at(unsigned column, unsigned y)
{
    return guarded[1 + y * (PATTERN_WIDTH / PIXELS_PER_WORD) + column];
}

int main(void)
{
    guarded[0] = UINT32_C(0xdeadbeef);
    guarded[PATTERN_WORDS + 1] = UINT32_C(0xbaadf00d);
    draw_test_pattern(guarded + 1);

    assert(guarded[0] == UINT32_C(0xdeadbeef));
    assert(guarded[PATTERN_WORDS + 1] == UINT32_C(0xbaadf00d));
    assert(at(0, 0) == 0);
    assert(at(20, 8) == UINT32_MAX);
    assert(at(1, 20) == UINT32_MAX);
    for (unsigned i = 0; i < 16; ++i) {
        assert(at(4 + i * 2, 48) == i * UINT32_C(0x11111111));
        assert(at(5 + i * 2, 48) == i * UINT32_C(0x11111111));
    }
    assert(at(4, 112) == 0);
    assert(at(6, 112) == UINT32_MAX);
    assert(at(4, 128) == UINT32_MAX);
    assert(at(6, 128) == 0);
    assert(at(10, 194) == UINT32_C(0x77777777));
    assert(at(19, 194) == UINT32_MAX);
    assert(at(10, 204) == UINT32_MAX);
    for (unsigned i = 1; i <= PATTERN_WORDS; ++i)
        assert(guarded[i] == (guarded[i] & 15) * UINT32_C(0x11111111));

    puts("Pattern test passed (bounds, border, 16-step ramp, checker grid, cross)");
    return 0;
}
