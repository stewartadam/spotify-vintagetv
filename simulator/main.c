// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "pattern.h"
#include <SDL.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

enum { SCALE = 3 };
static uint32_t framebuffer[PATTERN_WORDS];

static SDL_Surface *picture(bool scanlines)
{
    int scale = scanlines ? SCALE : 1;
    SDL_Surface *image = SDL_CreateRGBSurfaceWithFormat(0, PATTERN_WIDTH * scale,
        PATTERN_HEIGHT * scale, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!image)
        return NULL;

    draw_test_pattern(framebuffer);
    for (int y = 0; y < image->h; ++y) {
        uint32_t *row = (uint32_t *)((uint8_t *)image->pixels + y * image->pitch);
        for (int x = 0; x < image->w; ++x) {
            int i = (y / scale) * PATTERN_WIDTH + x / scale;
            // The ESP32 driver sends the least significant nibble first.
            unsigned level = (framebuffer[i / PIXELS_PER_WORD] >>
                              (4 * (i % PIXELS_PER_WORD))) & 15;
            unsigned gray = level * 17;
            if (scanlines && y % scale == scale - 1)
                gray = gray * 2 / 3;
            row[x] = 0xff000000u | gray * 0x010101u;
        }
    }
    return image;
}

static int preview(SDL_Window *window)
{
    const char *tracks[] = {"Midnight Signal", "Channel Three", "After Hours"};
    const int count = sizeof tracks / sizeof tracks[0];
    int track = 0;
    bool playing = false, scanlines = false, setup = false;
    SDL_Event event;
    for (;;) {
        char title[160];
        snprintf(title, sizeof title, "Vintage TV  |  %s  |  %s  |  Mock Spotify: %s - %s",
                 scanlines ? "Scanlines" : "Raw", setup ? "Setup requested" : "Normal boot",
                 playing ? "Playing" : "Paused", tracks[track]);
        SDL_SetWindowTitle(window, title);
        SDL_Surface *screen = SDL_GetWindowSurface(window);
        if (!screen)
            return 1;
        SDL_Surface *image = picture(scanlines);
        if (!image)
            return 1;
        int result = SDL_BlitScaled(image, NULL, screen, NULL);
        SDL_FreeSurface(image);
        if (result < 0 || SDL_UpdateWindowSurface(window) < 0)
            return 1;

        // The firmware draws a static frame. Sleep until input or exposure.
        do {
            if (!SDL_WaitEvent(&event))
                return 1;
            if (event.type == SDL_QUIT)
                return 0;
        } while (!(event.type == SDL_KEYDOWN && !event.key.repeat) &&
                 !(event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_EXPOSED));
        if (event.type == SDL_WINDOWEVENT)
            continue;
        switch (event.key.keysym.sym) {
        case SDLK_ESCAPE: case SDLK_q: return 0;
        case SDLK_c: scanlines = !scanlines; break;
        case SDLK_b: setup = !setup; break;
        case SDLK_SPACE: playing = !playing; break;
        case SDLK_RIGHT: track = (track + 1) % count; break;
        case SDLK_LEFT: track = (track + count - 1) % count; break;
        }
    }
}

int main(int argc, char **argv)
{
    bool snapshot = argc == 3 && strcmp(argv[1], "--snapshot") == 0;
    if (argc != 1 && !snapshot) {
        fprintf(stderr, "Usage: %s [--snapshot file.bmp]\n", argv[0]);
        return 2;
    }
    int status = 1;
    if (snapshot) {
        SDL_Surface *image = picture(false);
        if (image) {
            status = SDL_SaveBMP(image, argv[2]) < 0;
            SDL_FreeSurface(image);
        }
    } else if (SDL_Init(SDL_INIT_VIDEO) == 0) {
        SDL_Window *window = SDL_CreateWindow("Vintage TV", SDL_WINDOWPOS_CENTERED,
            SDL_WINDOWPOS_CENTERED, PATTERN_WIDTH * SCALE, PATTERN_HEIGHT * SCALE, 0);
        if (window) {
            status = preview(window);
            SDL_DestroyWindow(window);
        }
    }
    if (status)
        fprintf(stderr, "Preview failed: %s\n", SDL_GetError());
    SDL_Quit();
    return status;
}
