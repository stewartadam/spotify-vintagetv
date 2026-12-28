// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "pattern.h"
#include <SDL.h>
#include "stream.h"
#include "tuning.h"
#include <fcntl.h>
#include <unistd.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SCALE = 3 };
static PreviewFrame frame = {.title = "Spotify · Waiting for playback"};
static bool live, local;
static uint32_t art[ART_WORDS];
static BlurMap blur;

static void prepare_art(void)
{
    for (unsigned y = 0; y < ART_SIDE; ++y)
        memcpy(art + y * ART_SIDE / 8,
               frame.framebuffer + (y * PATTERN_WIDTH + ART_LEFT) / 8,
               ART_SIDE / 2);
    tuning_prepare(&blur, art);
}

static SDL_Surface *picture(bool scanlines)
{
    int scale = scanlines ? SCALE : 1;
    SDL_Surface *image = SDL_CreateRGBSurfaceWithFormat(0, PATTERN_WIDTH * scale,
        PATTERN_HEIGHT * scale, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!image)
        return NULL;

    for (int y = 0; y < image->h; ++y) {
        uint32_t *row = (uint32_t *)((uint8_t *)image->pixels + y * image->pitch);
        for (int x = 0; x < image->w; ++x) {
            int i = (y / scale) * PATTERN_WIDTH + x / scale;
            // The ESP32 driver sends the least significant nibble first.
            unsigned level = (frame.framebuffer[i / PIXELS_PER_WORD] >>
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
    bool effects = local, have_art = false;
    Tuning tuning = {0};
    Uint64 deadline = 0;
    bool start_track = false;
    SDL_Event event;
    for (;;) {
        char title[160];
        snprintf(title, sizeof title, "Vintage TV  |  %s  |  %s  |  Mock Spotify: %s - %s",
                 scanlines ? "Scanlines" : "Raw", setup ? "Setup requested" : "Normal boot",
                 playing ? "Playing" : "Paused", tracks[track]);

        SDL_Surface *screen = SDL_GetWindowSurface(window);
        if (!screen)
            return 1;
        if (have_art) {
            Uint64 now = SDL_GetTicks64();
            if (effects && !tuning.rng)
                tuning_init(&tuning, arc4random(), now);
            else if (effects && start_track)
                tuning_track(&tuning, now);
            start_track = false;
            // Use the absolute 30 Hz grid. Rendering time comes out of the
            // wait, and a delayed window skips missed ticks without a burst.
            deadline = ((now * 30 / 1000 + 1) * 1000 + 29) / 30;
            tuning_draw(frame.framebuffer, art, &blur, &tuning, now, effects);
        }
        if (live && have_art && effects)
            snprintf(title, sizeof title, "%s  |  %.105s", tuning_name(tuning.active), frame.title);
        SDL_SetWindowTitle(window, live && !(have_art && effects) ? frame.title : title);
        SDL_Surface *image = picture(scanlines);
        if (!image)
            return 1;
        int result = SDL_BlitScaled(image, NULL, screen, NULL);
        SDL_FreeSurface(image);
        if (result < 0 || SDL_UpdateWindowSurface(window) < 0)
            return 1;

        for (;;) {
            if (live) {
                int changed = receive_frame(&frame);
                if (changed < 0)
                    return 0;
                if (changed) {
                    have_art = local || frame.link[0];
                    start_track = local || frame.track_changed;
                    if (have_art)
                        prepare_art();
                    break;
                }
                int wait = 100;
                if (effects && have_art) {
                    Uint64 now = SDL_GetTicks64();
                    if (now >= deadline)
                        break;
                    wait = (int)(deadline - now);
                }
                if (!SDL_WaitEventTimeout(&event, wait))
                    continue;
            } else if (!SDL_WaitEvent(&event)) {
                return 1;
            }
            if (event.type == SDL_QUIT)
                return 0;
            if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_EXPOSED)
                break;
            if (event.type != SDL_KEYDOWN || event.key.repeat)
                continue;
            if (live && event.key.keysym.sym == SDLK_o &&
                strncmp(frame.link, "https://open.spotify.com/", 25) == 0)
                SDL_OpenURL(frame.link);
            if (live && have_art && effects && event.key.keysym.sym == SDLK_n) {
                start_track = true;
                break;
            }
            if (live && have_art && effects && event.key.keysym.sym == SDLK_f) {
                if (tuning.active >= TV_SIGNAL_DRIFT && tuning.active != TV_CLEAR)
                    tuning_track(&tuning, SDL_GetTicks());
                tuning.focus_start = SDL_GetTicks() - tuning.fade_in - tuning.clear;
                break;
            }
            if (live && event.key.keysym.sym == SDLK_t) {
                effects = !effects;
                start_track = effects;
                break;
            }
            if (live && event.key.keysym.sym != SDLK_ESCAPE && event.key.keysym.sym != SDLK_q)
                continue;
            switch (event.key.keysym.sym) {
            case SDLK_ESCAPE: case SDLK_q: return 0;
            case SDLK_c: scanlines = !scanlines; break;
            case SDLK_b: setup = !setup; break;
            case SDLK_SPACE: playing = !playing; break;
            case SDLK_RIGHT: track = (track + 1) % count; break;
            case SDLK_LEFT: track = (track + count - 1) % count; break;
            }
            break;
        }
    }
}

int main(int argc, char **argv)
{
    bool snapshot = argc == 3 && strcmp(argv[1], "--snapshot") == 0;
    local = argc == 2 && strcmp(argv[1], "--local") == 0;
    live = local || (argc == 2 && strcmp(argv[1], "--stream") == 0);
    if (!live)
        draw_test_pattern(frame.framebuffer);
    if (live && fcntl(STDIN_FILENO, F_SETFL, O_NONBLOCK) == -1)
        return 1;
    if (argc != 1 && !snapshot && !live) {
        fprintf(stderr, "Usage: %s [--snapshot file.bmp | --stream]\n", argv[0]);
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
