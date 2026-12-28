// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "pattern.h"
#include "artwork.h"
#include "spotify.h"
#include "video.h"

static void render_task(void *arg)
{
    artwork_run();
    vTaskDelete(NULL);
}

void app_main(void)
{
    spotify_prepare();
    ESP_LOGI("vintagetv", "Starting NTSC monochrome test pattern: GPIO25 DAC");
    video_graphics(NTSC_320x240, FB_FORMAT_GREY_4BPP);
    // Show the diagnostic pattern until a cover is available.
    draw_test_pattern((uint32_t *)video_get_frame_buffer_address());
    ESP_LOGI("vintagetv", "NTSC 320x240, 4bpp pattern active; GPIO25 -> video");
    artwork_init();
    spotify_start();
    // I2S interrupts run on the core which initialized video (CPU 0).
    // Let CPU 1 composite the next frame while CPU 0 scans out the last.
    if (xTaskCreatePinnedToCore(render_task, "tv-render", 4096, NULL, 5, NULL, 1) != pdPASS)
        artwork_run();
}
