// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "artwork.h"
#include "tuning.h"
#include "video.h"
#include "setup_screen.h"
#include "driver/gpio.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_rom_tjpgd.h"
#include "esp_timer.h"
#include "esp_system.h"
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>

static SemaphoreHandle_t lock, preview_guard;
static uint32_t *cover;
static char cover_url[192];
static BlurMap blur;
static bool ready, dirty, force_pattern, effects = true;
static Tuning tuning;
static bool setup_active;
static unsigned fps_tenths;
static const char *TAG = "artwork";

static uint32_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

void artwork_init(void)
{
    lock = xSemaphoreCreateMutex();
    preview_guard = xSemaphoreCreateMutex();
    if (!lock)
        ESP_LOGE(TAG, "Cannot start artwork display");
}

// Report completed effects separately so a long snow hold cannot hide
// missed frames in a short transition. Keep serial I/O outside the lock.
typedef struct {
    TvEffect effect;
    unsigned count, peak_us, over_budget;
    int64_t first_us, last_us;
} RenderStats;

static void report_stats(const RenderStats *stats)
{
    if (stats->count < 2 || stats->last_us <= stats->first_us)
        return;
    unsigned tenths = (stats->count - 1) * 10000000LL / (stats->last_us - stats->first_us);
    ESP_LOGI(TAG, "%s: %u frames, %u.%u fps, peak %u us, %u over budget, stack free min %u B",
             tuning_name(stats->effect), stats->count, tenths / 10, tenths % 10,
             stats->peak_us, stats->over_budget, (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

void artwork_setup(bool enabled)
{
    if (!lock) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (preview_guard) xSemaphoreTake(preview_guard, portMAX_DELAY);
    if (setup_active && !enabled) {
        // Overwrite the credentials before permitting any preview reads.
        draw_test_pattern((uint32_t *)video_get_frame_buffer_address());
        dirty = true;
    }
    setup_active = enabled;
    if (preview_guard) xSemaphoreGive(preview_guard);
    xSemaphoreGive(lock);
}

// Read the same aligned words as video scanout. Only synchronize setup
// transitions: never block the renderer on a browser or expose the QR code.
static const volatile uint32_t *begin_preview(void)
{
    if (!preview_guard) return NULL;
    xSemaphoreTake(preview_guard, portMAX_DELAY);
    if (!setup_active)
        return (const volatile uint32_t *)video_get_frame_buffer_address();
    xSemaphoreGive(preview_guard);
    return NULL;
}

bool artwork_preview(uint32_t *out, size_t offset, size_t words)
{
    if (offset > PATTERN_WORDS || words > PATTERN_WORDS - offset) return false;
    const volatile uint32_t *frame = begin_preview();
    if (!frame) return false;
    for (size_t i = 0; i < words; ++i)
        out[i] = frame[offset + i];
    xSemaphoreGive(preview_guard);
    return true;
}

static inline uint32_t half_row_word(uint32_t word)
{
    // Select alternate nibbles from eight pixels, then pack four into 16 bits.
    word &= 0x0f0f0f0fu;
    word = (word | word >> 4) & 0x00ff00ffu;
    return (word | word >> 8) & 0xffffu;
}

bool artwork_thumbnail(uint32_t *out)
{
    const volatile uint32_t *frame = begin_preview();
    if (!frame) return false;
    enum { STRIDE = PATTERN_WIDTH / 8 };
    for (int y = 0; y < PATTERN_HEIGHT; y += 2)
        for (int x = 0; x < STRIDE; x += 2) {
            int i = y * STRIDE + x;
            *out++ = half_row_word(frame[i]) | (half_row_word(frame[i+1]) << 16);
        }
    xSemaphoreGive(preview_guard);
    return true;
}

unsigned artwork_fps_tenths(void)
{
    if (!lock) return 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    unsigned result = fps_tenths;
    xSemaphoreGive(lock);
    return result;
}

void artwork_run(void)
{
    if (!lock)
        return;
    uint32_t *screen = (uint32_t *)video_get_frame_buffer_address();
    bool displayed = false, was_snow = false;
    bool pressed = !gpio_get_level(GPIO_NUM_39);
    RenderStats stats = {0};
    uint32_t sample = now_ms(), frames = 0, last_setup = 0;
    for (;;) {
        video_wait_frame();
        if (!xSemaphoreTake(lock, 0))
            continue;
        bool down = !gpio_get_level(GPIO_NUM_39);
        bool toggle = down && !pressed && !setup_active;
        if (toggle) {
            effects = !effects;
            ESP_LOGI(TAG, "Tuning effect %s", effects ? "on" : "off");
        }
        pressed = down;
        bool show_cover = ready && !force_pattern && !setup_active;
        bool snow = !ready && !force_pattern && !setup_active;
        RenderStats completed = {0};
        uint32_t now = now_ms();
        if (setup_active) {
            if (now - last_setup >= 90) {
                setup_screen_draw(screen, now);
                last_setup = now;
                ++frames;
            }
        } else if (snow) {
            if (!tuning.rng)
                tuning_init(&tuning, esp_random(), now);
            tuning_draw(screen, NULL, NULL, &tuning, now, true);
            ++frames;
        } else if (show_cover && (dirty || effects || toggle || !displayed)) {
            if (!displayed) {
                for (unsigned i = 0; i < PATTERN_WORDS; ++i)
                    screen[i] = 0;
            }
            if (effects && !tuning.rng)
                tuning_init(&tuning, esp_random(), now_ms());
            else if (effects && (dirty || toggle || !displayed))
                tuning_track(&tuning, now_ms());
            int64_t start = esp_timer_get_time();
            tuning_draw(screen, cover, &blur, &tuning, now_ms(), effects);
            if (effects) {
                unsigned cost = esp_timer_get_time() - start;
                if (!stats.count || stats.effect != tuning.active || stats.count == 300) {
                    completed = stats;
                    stats = (RenderStats){.effect = tuning.active, .first_us = start};
                }
                ++stats.count;
                stats.last_us = start;
                if (cost > stats.peak_us)
                    stats.peak_us = cost;
                stats.over_budget += cost > 33333;
            }
            ++frames;
            dirty = false;
        } else if (!show_cover && (displayed || was_snow)) {
            draw_test_pattern(screen);
        }
        if (now - sample >= 1000) {
            fps_tenths = frames * 10000 / (now - sample);
            frames = 0;
            sample = now;
        }
        displayed = show_cover;
        was_snow = snow;
        xSemaphoreGive(lock);
        if (!displayed || !effects) {
            completed = stats;
            stats.count = 0;
        }
        if (completed.count)
            report_stats(&completed);
    }
}

void artwork_set_pattern(bool enabled)
{
    if (lock && xSemaphoreTake(lock, portMAX_DELAY)) {
        force_pattern = enabled;
        xSemaphoreGive(lock);
    }
}

bool artwork_pattern_enabled(void)
{
    if (!lock)
        return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool enabled = force_pattern;
    xSemaphoreGive(lock);
    return enabled;
}

bool artwork_ready(void)
{
    if (!lock) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool value = ready;
    xSemaphoreGive(lock);
    return value;
}

bool artwork_effects(void)
{
    if (!lock) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool value = effects;
    xSemaphoreGive(lock);
    return value;
}

void artwork_set_effects(bool enabled)
{
    if (!lock) return;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (effects != enabled) dirty = true;
    effects = enabled;
    xSemaphoreGive(lock);
}

void artwork_clear(void)
{
    if (!lock)
        return;
    xSemaphoreTake(lock, portMAX_DELAY);
    ready = false;
    free(cover);
    cover = NULL;
    xSemaphoreGive(lock);
}

typedef struct {
    esp_http_client_handle_t client;
    size_t remaining;
} JpegStream;

static uint32_t read_jpeg(esp_rom_tjpgd_dec_t *dec, uint8_t *buffer, uint32_t size)
{
    JpegStream *stream = dec->device;
    uint8_t discard[128];
    unsigned done = 0;
    if (size > stream->remaining)
        return 0;
    while (done < size) {
        unsigned n = size - done;
        if (!buffer && n > sizeof discard)
            n = sizeof discard;
        int got = esp_http_client_read(stream->client,
            buffer ? (char *)buffer + done : (char *)discard, n);
        if (got <= 0)
            break;
        done += got;
        stream->remaining -= got;
    }
    return done;
}

// Map the output pixels back into each RGB tile, never holding a full JPEG
// or RGB frame. Use word accesses even for a single nibble (IRAM).
static uint32_t write_jpeg(esp_rom_tjpgd_dec_t *dec, void *rgb, esp_rom_tjpgd_rect_t *r)
{
    unsigned side = dec->width;
    unsigned x0 = (r->left * ART_SIDE + side - 1) / side;
    unsigned y0 = (r->top * ART_SIDE + side - 1) / side;
    for (unsigned y = y0; y < ART_SIDE && y * side / ART_SIDE <= r->bottom; ++y) {
        unsigned offset = (y * side / ART_SIDE - r->top) * (r->right - r->left + 1);
        for (unsigned x = x0; x < ART_SIDE && x * side / ART_SIDE <= r->right; ++x) {
            uint8_t *p = (uint8_t *)rgb + 3 * (offset + x * side / ART_SIDE - r->left);
            unsigned gray = (77 * p[0] + 150 * p[1] + 29 * p[2] + 128) >> 8;
            unsigned shift = (x % 8) * 4;
            uint32_t *word = cover + (y * ART_SIDE + x) / 8;
            *word = (*word & ~(15u << shift)) | (((gray + 8) / 17) << shift);
        }
    }
    return 1;
}

bool artwork_load(const char *url, void *workspace, size_t capacity)
{
    if (!lock || strncmp(url, "https://i.scdn.co/image/", sizeof("https://i.scdn.co/image/") - 1))
        return false;
    // Adjacent tracks on the same album only need a new focus envelope.
    if (strlen(url) >= sizeof cover_url)
        return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    bool cached = ready && !strcmp(url, cover_url);
    if (cached)
        dirty = true;
    xSemaphoreGive(lock);
    if (cached)
        return true;
    esp_http_client_config_t config = {
        .url = url, .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true, .timeout_ms = 8000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client)
        return false;
    JpegStream stream = {client, 256 * 1024};
    esp_rom_tjpgd_dec_t dec = {0};
    int result = -1;
    if (esp_http_client_open(client, 0) == ESP_OK &&
        esp_http_client_fetch_headers(client) >= 0 &&
        esp_http_client_get_status_code(client) == 200) {
        result = esp_rom_tjpgd_prepare(&dec, read_jpeg, workspace, capacity, &stream);
        if (result == JDR_OK && (dec.width != dec.height || !dec.width || dec.width > 1024))
            result = JDR_FMT2;
        if (result == JDR_OK) {
            xSemaphoreTake(lock, portMAX_DELAY);
            if (!cover)
                cover = heap_caps_calloc(ART_WORDS, sizeof(uint32_t), MALLOC_CAP_32BIT);
            result = cover ? esp_rom_tjpgd_decomp(&dec, write_jpeg, 0) : JDR_MEM1;
            ready = result == JDR_OK;
            if (ready) {
                strcpy(cover_url, url);
                dirty = true;
                tuning_prepare(&blur, cover);
            }
            xSemaphoreGive(lock);
        }
    }
    esp_http_client_cleanup(client);
    if (result != JDR_OK)
        ESP_LOGW(TAG, "Cover unavailable (JPEG status %d)", result);
    else
        ESP_LOGI(TAG, "Cover ready, minimum free heap %u", esp_get_minimum_free_heap_size());
    return result == JDR_OK;
}
