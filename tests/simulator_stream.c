// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "../simulator/stream.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>

int main(void)
{
    PreviewFrame frame = {0};
    int result;
    do {
        result = receive_frame(&frame);
    } while (result == 0);
    assert(result == 1);
    assert(strcmp(frame.title, "Spotify · Playing · Artist — Song") == 0);
    assert(strcmp(frame.link, "https://open.spotify.com/track/test") == 0);
    assert(frame.framebuffer[4] == 0 && frame.framebuffer[5] == 0x76543210);
    assert(frame.framebuffer[6] == 0xfedcba98 && frame.framebuffer[35] == 0);
    assert(frame.track_changed);
    frame.framebuffer[4] = UINT32_MAX; // Last effect crossed into the margin.
    while ((result = receive_frame(&frame)) == 0) {}
    assert(result == 1 && !frame.track_changed && frame.framebuffer[4] == 0);
    while ((result = receive_frame(&frame)) == 0) {}
    assert(result == 1 && frame.track_changed);
    puts("Playback stream, track transitions, 4-bit packing and centered cover passed");
}
