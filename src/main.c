// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include <stdint.h>
#include "esp_log.h"
#include "pattern.h"
#include "spotify.h"
#include "video.h"

void app_main(void)
{
    spotify_prepare();
    ESP_LOGI("vintagetv", "Starting NTSC monochrome test pattern: GPIO25 DAC");
    video_graphics(NTSC_320x240, FB_FORMAT_GREY_4BPP);
    // The pattern is static. Fill once, then leave I2S/DMA/ISR to generate
    // continuous composite video while the application task sleeps.
    draw_test_pattern((uint32_t *)video_get_frame_buffer_address());
    ESP_LOGI("vintagetv", "NTSC 320x240, 4bpp pattern active; GPIO25 -> video");
    spotify_start();
}
