// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "stream.h"
#include <errno.h>
#include <string.h>
#include <unistd.h>

int receive_frame(PreviewFrame *frame)
{
    static unsigned char packet[2 * FIELD + SIDE * SIDE];
    static size_t used;
    ssize_t n = read(STDIN_FILENO, packet + used, sizeof packet - used);
    if (n < 0 && (errno == EAGAIN || errno == EINTR))
        return 0;
    if (n <= 0)
        return -1;
    used += (size_t)n;
    if (used < sizeof packet)
        return 0;
    used = 0;
    frame->title[FIELD - 1] = frame->link[FIELD - 1] = 0;
    memcpy(frame->title, packet, FIELD - 1);
    // The track link stays stable across play/pause and changes even if
    // the next song shares its album cover with the previous one.
    frame->track_changed = strncmp(frame->link, (const char *)packet + FIELD, FIELD - 1) != 0;
    memcpy(frame->link, packet + FIELD, FIELD - 1);
    // A displaced scanline from the previous effect can extend into the margins.
    memset(frame->framebuffer, 0, sizeof frame->framebuffer);
    for (int y = 0; y < SIDE; ++y) {
        for (int x = 0; x < SIDE; x += PIXELS_PER_WORD) {
            uint32_t word = 0;
            for (int k = 0; k < PIXELS_PER_WORD; ++k) {
                unsigned gray = packet[2 * FIELD + y * SIDE + x + k];
                word |= ((gray + 8) / 17) << (4 * k);
            }
            frame->framebuffer[(y * PATTERN_WIDTH + (PATTERN_WIDTH - SIDE) / 2 + x)
                        / PIXELS_PER_WORD] = word;
        }
    }
    return 1;
}
