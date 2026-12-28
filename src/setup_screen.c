// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "setup_screen.h"
#include "pattern.h"
#include "qrcodegen.h"
#include <stdio.h>


static char key[13];
static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(3)];

void setup_screen_prepare(const char *password)
{
    uint8_t scratch[sizeof qr];
    char wifi[64];
    snprintf(key, sizeof key, "%s", password);
    snprintf(wifi, sizeof wifi, "WIFI:T:WPA;S:" SETUP_SSID ";P:%s;;", key);
    if (!qrcodegen_encodeText(wifi, scratch, qr, qrcodegen_Ecc_LOW, 3, 3,
                              qrcodegen_Mask_AUTO, true))
        qr[0] = 0; // Manual entry remains available.
}

// Five columns per glyph, low bit first. Preserve the case of the SSID.
static const uint8_t font[128][5] = {
    ['0']={62,81,73,69,62}, ['1']={0,66,127,64,0}, ['2']={98,81,73,73,70},
    ['3']={34,65,73,73,54}, ['4']={24,20,18,127,16}, ['5']={39,69,69,69,57},
    ['6']={60,74,73,73,48}, ['7']={1,113,9,5,3}, ['8']={54,73,73,73,54},
    ['9']={6,73,73,41,30}, ['.']={0,96,96,0,0}, ['-']={8,8,8},
    ['A']={126,9,9,9,126}, ['B']={127,73,73,73,54}, ['C']={62,65,65,65,34},
    ['D']={127,65,65,34,28}, ['E']={127,73,73,73,65}, ['F']={127,9,9,9,1},
    ['G']={62,65,73,73,122}, ['I']={0,65,127,65,0}, ['J']={32,64,65,63,1},
    ['K']={127,8,20,34,65}, ['N']={127,2,12,16,127}, ['O']={62,65,65,65,62},
    ['P']={127,9,9,9,6}, ['R']={127,9,25,41,70}, ['S']={38,73,73,73,50},
    ['T']={1,1,127,1,1}, ['U']={63,64,64,64,63}, ['V']={15,48,64,48,15},
    ['W']={63,64,56,64,63}, ['Y']={3,4,120,4,3},
    ['a']={32,84,84,120}, ['e']={56,84,84,24}, ['g']={12,82,82,62},
    ['i']={68,125,64}, ['n']={124,4,4,120}, ['p']={124,20,20,8},
    ['t']={4,63,68}, ['u']={60,64,64,124}
};

static void box(uint32_t *frame, int x, int y, int w, int h, unsigned shade)
{
    for (int row = y; row < y + h; ++row)
        for (int i = x; i < x + w; ++i) {
            uint32_t *word = frame + (row * PATTERN_WIDTH + i) / 8;
            int shift = 4 * (i % 8);
            *word = (*word & ~(15u << shift)) | (shade << shift);
        }
}

static void label(uint32_t *frame, int x, int y, const char *text, int scale, unsigned shade)
{
    for (; *text; ++text) {
        for (int col = 0; col < 5; ++col)
            for (int row = 0; row < 7; ++row)
                if (font[(unsigned char)*text][col] & (1 << row))
                    box(frame, x + col * scale, y + row * scale, scale, scale, shade);
        int width = *text == '-' || *text == 't' || *text == 'i' ? 4 : *text >= 'a' ? 5 : 6;
        x += width * scale;
    }
}

void setup_screen_draw(uint32_t *frame, uint32_t ms)
{
    uint32_t snow = ms | 1u;
    for (int i = 0; i < PATTERN_WORDS; ++i) {
        snow ^= snow << 13;
        snow ^= snow >> 17;
        snow ^= snow << 5;
        frame[i] = snow & 0x33333333u;
    }
    label(frame, 24, 23, "VINTAGE TV", 3, 15);
    label(frame, 236, 29, "SETUP", 2, 12);
    box(frame, 24, 53, 272, 2, 10);
    label(frame, 24, 71, "01  JOIN WI-FI", 1, 11);
    label(frame, 24, 86, SETUP_SSID, 2, 15);
    label(frame, 24, 120, "PASSWORD", 1, 11);
    label(frame, 24, 135, key, 2, 15);
    if (ms % 1000 < 550)
        box(frame, 169, 147, 9, 2, 15);
    if (qr[0]) {
        // Version 3, three pixels per module plus a four-module quiet zone.
        box(frame, 185, 61, 111, 111, 15);
        for (int y = 0; y < 29; ++y)
            for (int x = 0; x < 29; ++x)
                if (qrcodegen_getModule(qr, x, y))
                    box(frame, 197 + 3*x, 73 + 3*y, 3, 3, 0);
    }
    box(frame, 24, 178, 272, 2, 10);
    label(frame, 24, 193, "02  OPEN   " SETUP_ADDRESS, 2, 15);
}
