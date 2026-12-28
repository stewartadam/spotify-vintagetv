// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "tuning.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t art[ART_WORDS], screen[PATTERN_WORDS], first[PATTERN_WORDS];
static BlurMap blur;

static unsigned delta(void)
{
    unsigned total = 0;
    for (unsigned i = 0; i < PATTERN_WORDS; ++i)
        for (unsigned k = 0; k < 32; k += 4)
            total += abs((int)((screen[i] >> k) & 15) - (int)((first[i] >> k) & 15));
    return total;
}

static void draw(Tuning *s, uint32_t now)
{
    tuning_draw(screen, art, &blur, s, now, true);
}

static void check_cycles(void)
{
    Tuning s;
    uint32_t now = UINT32_MAX - 1000; // Cross the clock rollover in the first reveal.
    tuning_init(&s, 0, now);
    unsigned seen = 0;
    for (unsigned i = 0; i < 128; ++i) {
        assert(s.hold >= 30000 && s.hold <= 60000);
        assert(s.intro < TV_SIGNAL_DRIFT && s.outro >= TV_SIGNAL_DRIFT && s.outro < TV_CLEAR);
        if (i % 2 == 0) {
            assert(s.fade_in == (s.intro == TV_VERTICAL_HOLD ? 2080 : 2000));
            assert(s.clear == 8000);
        } else {
            assert(s.fade_in >= 4000 && s.fade_in <= 7000 && s.clear >= 3000 && s.clear <= 6000);
        }
        seen |= (1u << s.intro) | (1u << s.outro);
        draw(&s, now);
        assert(s.active == s.intro);
        now += s.fade_in;
        draw(&s, now);
        assert(s.active == TV_CLEAR);
        now += s.clear;
        draw(&s, now);
        assert(s.active == s.outro);
        TvEffect intro = s.intro, outro = s.outro;
        now += FADE_OUT_MS;
        draw(&s, now);
        assert(s.active == TV_STATIC);
        memcpy(first, screen, sizeof first);
        draw(&s, now + 33);
        assert(delta() > ART_SIDE * ART_SIDE);
        if (i % 2 == 0) {
            now += s.hold;
            draw(&s, now);
        } else {
            now += 34;
            tuning_track(&s, now);
            assert(s.intro != intro);
            intro = s.intro;
            tuning_track(&s, ++now); // Skip before the pending outro is shown.
        }
        assert(s.focus_start == now && s.intro != intro && s.outro != outro);
    }
    assert(seen == (1u << TV_CLEAR) - 1);
}

static void check_snow(void)
{
    Tuning s;
    tuning_init(&s, 123, 0);
    Tuning white = s;
    memset(art, 0, sizeof art);
    tuning_prepare(&blur, art);
    draw(&s, 20000);
    memcpy(first, screen, sizeof first);
    memset(art, 255, sizeof art);
    tuning_prepare(&blur, art);
    draw(&white, 20000);
    double residual = delta() / (15.0 * ART_SIDE * ART_SIDE);
    printf("Cover contrast under snow: %.1f%%\n", residual * 100);
    assert(residual > .06 && residual < .11);

    // Each fresh grain pattern advances the row phase by 256 units.
    unsigned slow = UINT16_MAX, fast = 0;
    for (unsigned i = 1; i <= 300; ++i) {
        uint16_t before[ART_SIDE];
        memcpy(before, s.phase, sizeof before);
        draw(&s, 20000 + 33 * i);
        for (int y = 0; y < ART_SIDE; ++y) {
            unsigned step = (uint16_t)(s.phase[y] - before[y]);
            if (step < slow) slow = step;
            if (step > fast) fast = step;
        }
    }
    assert(slow == 59 && fast == 253); // 7 to 30 patterns/s at 33 ms per frame.
}

static void check_ghost(void)
{
    Tuning s;
    tuning_init(&s, 27, 0);
    s.outro = TV_GHOST_SEPARATION;
    uint32_t start = s.fade_in + s.clear;
    memset(art, 0, sizeof art);
    tuning_prepare(&blur, art);
    memset(first, 0, sizeof first);
    const unsigned times[] = {300, 900, 1040, 1300, 1430, 1700, 2200, 2500, 3000};
    unsigned noise[9];
    for (unsigned i = 0; i < 9; ++i) {
        draw(&s, start + times[i]);
        noise[i] = delta();
    }
    for (unsigned i = 0; i < 6; i += 2)
        assert(noise[i] > noise[i + 1] * 3);
    assert(noise[5] < noise[6] && noise[6] < noise[7] && noise[7] < noise[8]);
}

// Run every transition at 30 Hz. With a raw 240x240 grayscale image on
// stdin, emit the same frames to stdout for side-by-side visual checks.
static void render_all(bool export_frames)
{
    for (int i = 0; i < ART_WORDS; ++i) {
        uint32_t word = 0;
        for (int j = 0; j < 8; ++j) {
            int value = export_frames ? getchar() : (i * 7 + j * 31) & 255;
            assert(value >= 0);
            word |= (uint32_t)((value + 8) / 17) << (4 * j);
        }
        art[i] = word;
    }
    tuning_prepare(&blur, art);
    for (TvEffect effect = 0; effect < TV_CLEAR; ++effect) {
        Tuning s;
        tuning_init(&s, 0xc094e113u + 701 * effect, 0);
        bool intro = effect < TV_SIGNAL_DRIFT;
        if (intro) {
            s.intro = effect;
            s.fade_in = effect == TV_VERTICAL_HOLD ? 2080 : 2000;
        } else {
            s.outro = effect;
        }
        uint32_t start = intro ? 0 : s.fade_in + s.clear;
        memcpy(first, screen, sizeof first);
        unsigned changed = 0;
        for (int f = 0; f < (intro ? 108 : 198); ++f) {
            int ms = (f - 15) * 1000 / 30;
            if (intro && ms < 0) {
                s.focus_start = 0u - 16000;
                draw(&s, ms);
                s.focus_start = 0;
            } else {
                draw(&s, start + ms);
            }
            if (f == 20)
                assert(s.active == effect);
            changed += memcmp(screen, first, sizeof first) != 0;
            memcpy(first, screen, sizeof first);
            if (export_frames)
                for (int i = 0; i < PATTERN_WORDS; ++i)
                    for (int k = 0; k < 32; k += 4)
                        putchar(((screen[i] >> k) & 15) * 17);
        }
        assert(changed >= 100);
        uint32_t rng = s.rng;
        tuning_draw(screen, art, &blur, &s, 0, false);
        assert(s.rng == rng);
        for (int i = 0; i < PATTERN_WORDS; ++i) {
            int col = i % 40 - 5;
            assert(screen[i] == (col < 0 || col >= 30 ? 0 : art[i / 40 * 30 + col]));
        }
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--frames")) {
        render_all(true);
        return ferror(stdout) ? 1 : 0;
    }
    for (unsigned i = 0; i < ART_WORDS; ++i)
        art[i] = 0xf0f0f0f0;
    tuning_prepare(&blur, art);
    assert(blur.sum[0][0] == 120);
    check_cycles();
    check_snow();
    Tuning idle;
    tuning_init(&idle, 23, 0);
    tuning_draw(first, NULL, NULL, &idle, 40000, true);
    tuning_draw(screen, NULL, NULL, &idle, 40033, true);
    assert(idle.active == TV_STATIC && delta() > ART_SIDE * ART_SIDE);
    tuning_track(&idle, 40066);
    draw(&idle, 40066);
    assert(idle.active == idle.intro);
    check_ghost();
    render_all(false);
    printf("All effects passed. Cover %zu, blur %zu, state %zu bytes\n",
           sizeof art, sizeof blur, sizeof(Tuning));
}
