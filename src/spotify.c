// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "spotify.h"
#include "artwork.h"
#include "setup.h"
#include "setup_screen.h"
#include <limits.h>

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "bootloader_random.h"
#include "cJSON.h"
#include "driver/gpio.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_sntp.h"
#include "esp_wifi.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs.h"
#include "nvs_flash.h"

enum { RESPONSE_CAPACITY = 12288, TOKEN_CAPACITY = SPOTIFY_TOKEN_CAPACITY };
static const char *TAG = "spotify";
static EventGroupHandle_t wifi_events;
static SemaphoreHandle_t settings_lock;
static QueueHandle_t join_queue;
static spotify_settings_t *saved_settings;
static esp_netif_t *wifi_sta;
static esp_netif_t *setup_ap;
static char setup_password[13];
static bool force_setup;
static spotify_status_t public_status = { .playback = "Waiting for Spotify" };
static portMUX_TYPE status_lock = portMUX_INITIALIZER_UNLOCKED;

void spotify_status(spotify_status_t *status)
{
    portENTER_CRITICAL(&status_lock);
    *status = public_status;
    portEXIT_CRITICAL(&status_lock);
}

static void playback(const char *state, int error)
{
    portENTER_CRITICAL(&status_lock);
    public_status.playback = state;
    public_status.error = error;
    portEXIT_CRITICAL(&status_lock);
}

// Called before startup or with settings_lock held. Never block the portal
// on a token refresh or return any part of the refresh token.
static void publish_settings(const char *callback)
{
    portENTER_CRITICAL(&status_lock);
    strcpy(public_status.ssid, saved_settings->ssid);
    strcpy(public_status.client_id, saved_settings->client_id);
    public_status.paired = saved_settings->refresh_token[0] != 0;
    if (callback) strcpy(public_status.callback, callback);
    portEXIT_CRITICAL(&status_lock);
}

typedef struct {
    char ssid[33];
    char password[65];
} wifi_credentials_t;

typedef struct {
    char *body;
    size_t capacity;
    size_t length;
    unsigned retry_after;
    bool overflow;
} response_t;

static bool load_settings(spotify_settings_t *settings)
{
    nvs_handle_t nvs;
    if (nvs_open("spotify", NVS_READONLY, &nvs) != ESP_OK)
        return false;
    size_t size = sizeof(*settings);
    bool configured = nvs_get_blob(nvs, "settings_v1", settings, &size) == ESP_OK
        && size == sizeof(*settings) && settings->ssid[0];
    if (!configured) {
        size_t ssid_size = sizeof(settings->ssid);
        size_t password_size = sizeof(settings->password);
        size_t client_size = sizeof(settings->client_id);
        size_t token_size = sizeof(settings->refresh_token);
        configured = nvs_get_str(nvs, "ssid", settings->ssid, &ssid_size) == ESP_OK
            && nvs_get_str(nvs, "password", settings->password, &password_size) == ESP_OK
            && nvs_get_str(nvs, "client_id", settings->client_id, &client_size) == ESP_OK
            && nvs_get_str(nvs, "refresh_token", settings->refresh_token, &token_size) == ESP_OK
            && settings->ssid[0] && settings->client_id[0] && settings->refresh_token[0];
    }
    nvs_close(nvs);
    return configured;
}

static bool save_settings(const spotify_settings_t *settings)
{
    nvs_handle_t nvs;
    if (nvs_open("spotify", NVS_READWRITE, &nvs) != ESP_OK)
        return false;
    esp_err_t result = nvs_set_blob(nvs, "settings_v1", settings, sizeof(*settings));
    if (result == ESP_OK)
        result = nvs_commit(nvs);
    nvs_close(nvs);
    return result == ESP_OK;
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
        xEventGroupSetBits(wifi_events, GOT_IP);
    if ((base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
        || (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP))
        xEventGroupClearBits(wifi_events, GOT_IP);
}

static bool start_wifi(void)
{
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if (esp_netif_init() != ESP_OK || esp_event_loop_create_default() != ESP_OK)
        return false;
    wifi_sta = esp_netif_create_default_wifi_sta();
    setup_ap = esp_netif_create_default_wifi_ap();
    if (!wifi_sta || !setup_ap
        || esp_wifi_init(&init) != ESP_OK
        || esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL) != ESP_OK
        || esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, wifi_event, NULL) != ESP_OK
        || esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, wifi_event, NULL) != ESP_OK
        || esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK
        || esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK)
        return false;
    wifi_config_t config = {
        .ap = { .ssid = SETUP_SSID, .authmode = WIFI_AUTH_WPA2_PSK, .max_connection = 1 },
    };
    memcpy(config.ap.password, setup_password, strlen(setup_password));
    if (esp_wifi_set_config(WIFI_IF_AP, &config) != ESP_OK
        || esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK)
        return false;
    return esp_wifi_start() == ESP_OK;
}

bool spotify_join_wifi(const char *ssid, const char *password)
{
    wifi_credentials_t credentials = { 0 };
    if (!ssid[0] || strlen(ssid) >= sizeof(credentials.ssid)
        || strlen(password) >= sizeof(credentials.password))
        return false;
    strcpy(credentials.ssid, ssid);
    strcpy(credentials.password, password);
    return xQueueOverwrite(join_queue, &credentials) == pdPASS;
}

static bool apply_wifi(const wifi_credentials_t *credentials)
{
    wifi_config_t config = { 0 };
    memcpy(config.sta.ssid, credentials->ssid, strlen(credentials->ssid));
    memcpy(config.sta.password, credentials->password, strlen(credentials->password));
    esp_wifi_disconnect();
    xEventGroupClearBits(wifi_events, GOT_IP);
    return esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK && esp_wifi_connect() == ESP_OK;
}

static void set_setup_ap(bool active)
{
    if (active == !!(xEventGroupGetBits(wifi_events) & SETUP_AP))
        return;
    if (esp_wifi_set_mode(active ? WIFI_MODE_APSTA : WIFI_MODE_STA) != ESP_OK) {
        ESP_LOGW(TAG, "Could not change setup Wi-Fi mode");
        return;
    }
    artwork_setup(active);
    if (active) {
        xEventGroupSetBits(wifi_events, SETUP_AP);
        ESP_LOGI(TAG, "Setup instructions on TV");
    } else {
        xEventGroupClearBits(wifi_events, SETUP_AP);
    }
}

static void update_boot_state(bool healthy)
{
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) != ESP_OK
        || state != ESP_OTA_IMG_PENDING_VERIFY)
        return;
    if (!healthy) {
        ESP_LOGE(TAG, "Startup failed, returning to previous firmware");
        esp_ota_mark_app_invalid_rollback_and_reboot();
        return;
    }
    esp_err_t result = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "OTA startup check: %s", esp_err_to_name(result));
}

static void wifi_task(void *arg)
{
    wifi_credentials_t credentials = *(wifi_credentials_t *)arg;
    free(arg);
    const int64_t second = INT64_C(1000000);
    int64_t now = esp_timer_get_time();
    int64_t offline_since = now;
    int64_t retry_at = now + 15 * second;
    int64_t confirm_at = now + 25 * second;
    int64_t keep_ap_until = force_setup ? now + 600 * second : 0;
    bool previously_connected = false;
    bool save_wifi = false;
    bool configured = credentials.ssid[0] && apply_wifi(&credentials);
    if (!configured || force_setup)
        set_setup_ap(true);
    for (;;) {
        if (xQueueReceive(join_queue, &credentials, pdMS_TO_TICKS(1000)) == pdTRUE) {
            now = esp_timer_get_time();
            configured = apply_wifi(&credentials);
            save_wifi = true;
            previously_connected = false;
            offline_since = now;
            retry_at = now + 15 * second;
            keep_ap_until = 0;
        }
        now = esp_timer_get_time();
        bool connected = xEventGroupGetBits(wifi_events) & GOT_IP;
        if (connected && save_wifi) {
            wifi_ap_record_t active;
            connected = esp_wifi_sta_get_ap_info(&active) == ESP_OK
                && strcmp((const char *)active.ssid, credentials.ssid) == 0;
        }
        if (connected && !previously_connected) {
            esp_netif_ip_info_t ip;
            if (esp_netif_get_ip_info(wifi_sta, &ip) == ESP_OK)
                ESP_LOGI(TAG, "Portal: http://" PORTAL_HOST ".local/ or http://" IPSTR "/", IP2STR(&ip.ip));
            if (save_wifi) {
                spotify_settings_t candidate;
                xSemaphoreTake(settings_lock, portMAX_DELAY);
                candidate = *saved_settings;
                strcpy(candidate.ssid, credentials.ssid);
                strcpy(candidate.password, credentials.password);
                if (save_settings(&candidate)) {
                    *saved_settings = candidate;
                    publish_settings(NULL);
                } else
                    ESP_LOGE(TAG, "Could not persist Wi-Fi credentials");
                xSemaphoreGive(settings_lock);
                save_wifi = false;
                keep_ap_until = now + 15 * second;
            }
        } else if (!connected) {
            if (previously_connected) {
                offline_since = now;
                retry_at = now;
            }
            if (credentials.ssid[0] && now >= retry_at) {
                if (configured)
                    esp_wifi_connect();
                else
                    configured = apply_wifi(&credentials);
                retry_at = now + 15 * second;
            }
        }
        previously_connected = connected;
        if (connected && now >= keep_ap_until)
            set_setup_ap(false);
        else if (!connected && (!configured || now - offline_since >= 30 * second))
            set_setup_ap(true);
        if (confirm_at && now >= confirm_at) {
            if (connected || (xEventGroupGetBits(wifi_events) & SETUP_AP)) {
                update_boot_state(true);
                confirm_at = 0;
            } else if (now >= confirm_at + 35 * second) {
                update_boot_state(false);
                confirm_at = 0;
            }
        }
    }
}

bool spotify_clock_ready(void)
{
    if (!(xEventGroupGetBits(wifi_events) & GOT_IP))
        return false;
    if (!esp_sntp_enabled()) {
        esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, "pool.ntp.org");
        esp_sntp_init();
    }
    return time(NULL) >= 1704067200;
}

static esp_err_t receive_http(esp_http_client_event_t *event)
{
    response_t *response = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_HEADER
        && strcasecmp(event->header_key, "Retry-After") == 0) {
        unsigned long seconds = strtoul(event->header_value, NULL, 10);
        // Delay in bounded increments so a large header can't overflow ticks.
        response->retry_after = seconds > 86400 ? 86400 : (unsigned)seconds;
    }
    if (event->event_id == HTTP_EVENT_ON_DATA) {
        size_t length = (size_t)event->data_len;
        if (length >= response->capacity - response->length) {
            response->overflow = true;
            return ESP_FAIL;
        }
        memcpy(response->body + response->length, event->data, length);
        response->length += length;
        response->body[response->length] = '\0';
    }
    return ESP_OK;
}

static int request(const char *url, const char *post, const char *authorization, response_t *response)
{
    response->length = 0;
    response->overflow = false;
    response->retry_after = 0;
    response->body[0] = '\0';
    esp_http_client_config_t config = {
        .url = url,
        .method = post ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .event_handler = receive_http,
        .user_data = response,
        .disable_auto_redirect = true,
        .timeout_ms = 10000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client)
        return -1;
    if (post) {
        esp_http_client_set_header(client, "Content-Type", "application/x-www-form-urlencoded");
        esp_http_client_set_post_field(client, post, strlen(post));
    }
    if (authorization)
        esp_http_client_set_header(client, "Authorization", authorization);
    esp_err_t result = esp_http_client_perform(client);
    int status = result == ESP_OK && !response->overflow
        ? esp_http_client_get_status_code(client) : -1;
    esp_http_client_cleanup(client);
    return status;
}

char *spotify_form_value(char *output, const char *value)
{
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
        unsigned char c = *p;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || strchr("-._~", c)) {
            *output++ = (char)c;
        } else {
            *output++ = '%';
            *output++ = hex[c >> 4];
            *output++ = hex[c & 15];
        }
    }
    *output = '\0';
    return output;
}

static int refresh_access(spotify_settings_t *settings, char *authorization, response_t *response)
{
    size_t size = 64 + 3 * (strlen(settings->client_id) + strlen(settings->refresh_token));
    char *form = malloc(size);
    if (!form)
        return -1;
    char *cursor = stpcpy(form, "grant_type=refresh_token&refresh_token=");
    cursor = spotify_form_value(cursor, settings->refresh_token);
    spotify_form_value(stpcpy(cursor, "&client_id="), settings->client_id);
    int status = request("https://accounts.spotify.com/api/token", form, NULL, response);
    free(form);
    if (status != 200)
        return status;

    cJSON *json = cJSON_Parse(response->body);
    const char *access = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "access_token"));
    const char *refresh = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "refresh_token"));
    if (!access || !*access || strlen(access) >= TOKEN_CAPACITY) {
        cJSON_Delete(json);
        return -1;
    }
    if (refresh && *refresh && strcmp(refresh, settings->refresh_token) != 0) {
        if (strlen(refresh) >= sizeof(settings->refresh_token)) {
            cJSON_Delete(json);
            return -1;
        }
        strcpy(settings->refresh_token, refresh);
        if (!save_settings(settings))
            ESP_LOGW(TAG, "Could not save the rotated refresh token");
    }
    snprintf(authorization, TOKEN_CAPACITY + sizeof("Bearer "), "Bearer %s", access);
    cJSON_Delete(json);
    return 200;
}

int spotify_exchange_code(const spotify_pairing_t *pairing, const char *code)
{
    size_t size = 96 + 3 * (strlen(code) + strlen(pairing->callback)
        + strlen(pairing->client_id) + strlen(pairing->verifier));
    char *form = malloc(size);
    response_t response = { .capacity = 4096, .body = malloc(4096) };
    if (!form || !response.body) {
        free(form);
        free(response.body);
        return -1;
    }
    char *cursor = spotify_form_value(stpcpy(form, "grant_type=authorization_code&code="), code);
    cursor = spotify_form_value(stpcpy(cursor, "&redirect_uri="), pairing->callback);
    cursor = spotify_form_value(stpcpy(cursor, "&client_id="), pairing->client_id);
    spotify_form_value(stpcpy(cursor, "&code_verifier="), pairing->verifier);
    int status = request("https://accounts.spotify.com/api/token", form, NULL, &response);
    free(form);
    if (status == 200) {
        cJSON *json = cJSON_Parse(response.body);
        const char *token = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "refresh_token"));
        if (token && *token && strlen(token) < sizeof(saved_settings->refresh_token)) {
            spotify_settings_t candidate;
            xSemaphoreTake(settings_lock, portMAX_DELAY);
            candidate = *saved_settings;
            strcpy(candidate.client_id, pairing->client_id);
            strcpy(candidate.refresh_token, token);
            if (save_settings(&candidate)) {
                *saved_settings = candidate;
                nvs_handle_t nvs;
                if (nvs_open("spotify", NVS_READWRITE, &nvs) == ESP_OK) {
                    if (nvs_set_str(nvs, "callback", pairing->callback) == ESP_OK)
                        nvs_commit(nvs);
                    nvs_close(nvs);
                }
                publish_settings(pairing->callback);
                playback("Checking playback", 0);
                xEventGroupSetBits(wifi_events, SPOTIFY_CHANGED);
            } else {
                status = -1;
            }
            xSemaphoreGive(settings_lock);
        } else {
            status = -1;
        }
        cJSON_Delete(json);
    }
    free(response.body);
    return status;
}

static void report_track(response_t *response, char *last_id, size_t id_capacity)
{
    cJSON *json = cJSON_Parse(response->body);
    if (!json) {
        playback("Could not read playback data", 0);
        return;
    }
    static int64_t retry_at;
    static bool failed;
    cJSON *item = cJSON_GetObjectItemCaseSensitive(json, "item");
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "id"));
    bool playing = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(json, "is_playing"));
    if (!id || !*id || strlen(id) >= id_capacity) {
        cJSON_Delete(json);
        artwork_clear();
        last_id[0] = 0;
        playback("No track with artwork", 0);
        return;
    }
    bool changed = strcmp(last_id, id) != 0;
    if (!changed && (!failed || esp_timer_get_time() < retry_at)) {
        cJSON_Delete(json);
        if (!failed) playback(playing ? "Playing" : "Paused", 0);
        return;
    }

    // Keep only CDN URLs. Try a different size if a JPEG is unsupported.
    char urls[3][192] = {0};
    int distances[3] = {INT_MAX, INT_MAX, INT_MAX};
    cJSON *album = cJSON_GetObjectItemCaseSensitive(item, "album");
    cJSON *images = cJSON_GetObjectItemCaseSensitive(album ? album : item, "images");
    cJSON *image;
    cJSON_ArrayForEach(image, images) {
        const char *src = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(image, "url"));
        cJSON *width = cJSON_GetObjectItemCaseSensitive(image, "width");
        if (!src || strlen(src) >= sizeof urls[0] || strncmp(src, "https://i.scdn.co/image/", 24))
            continue;
        int distance = cJSON_IsNumber(width) && width->valueint > 0 ? abs(width->valueint - 300) : 1024;
        for (int i = 0; i < 3; ++i) {
            if (distance >= distances[i]) continue;
            for (int j = 2; j > i; --j) {
                distances[j] = distances[j-1];
                strcpy(urls[j], urls[j-1]);
            }
            distances[i] = distance;
            strcpy(urls[i], src);
            break;
        }
    }
    strcpy(last_id, id);
    cJSON_Delete(json);
    playback("Loading artwork", 0);
    failed = true;
    for (int i = 0; i < 3 && urls[i][0]; ++i) {
        if (artwork_load(urls[i], response->body, response->capacity)) {
            failed = false;
            playback(playing ? "Playing" : "Paused", 0);
            return;
        }
    }
    artwork_clear();
    retry_at = esp_timer_get_time() + 30000000;
    playback(urls[0][0] ? "Artwork download or decode failed" : "No usable artwork URL", 0);
}

static void spotify_task(void *arg)
{
    response_t response = { .capacity = RESPONSE_CAPACITY };
    char *authorization = calloc(1, TOKEN_CAPACITY + sizeof("Bearer "));
    response.body = malloc(response.capacity);
    if (!authorization || !response.body) {
        ESP_LOGE(TAG, "Not enough memory for Spotify polling");
        update_boot_state(false);
        goto done;
    }
    char last_id[64] = "";
    bool needs_pairing = false;
    for (;;) {
        if (!(xEventGroupWaitBits(wifi_events, GOT_IP, pdFALSE, pdTRUE,
                                  portMAX_DELAY) & GOT_IP))
            continue;
        if (xEventGroupClearBits(wifi_events, SPOTIFY_CHANGED) & SPOTIFY_CHANGED) {
            authorization[0] = '\0';
            last_id[0] = '\0';
            artwork_clear();
            needs_pairing = false;
        }
        if (needs_pairing) {
            xEventGroupWaitBits(wifi_events, SPOTIFY_CHANGED, pdFALSE, pdTRUE, portMAX_DELAY);
            continue;
        }
        if (!spotify_clock_ready()) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        bool refreshing = !authorization[0];
        int status;
        if (refreshing) {
            xSemaphoreTake(settings_lock, portMAX_DELAY);
            needs_pairing = !saved_settings->refresh_token[0];
            status = needs_pairing ? 0 : refresh_access(saved_settings, authorization, &response);
            xSemaphoreGive(settings_lock);
            if (needs_pairing)
                continue;
        } else {
            status = request("https://api.spotify.com/v1/me/player/currently-playing",
                             NULL, authorization, &response);
        }
        unsigned delay = 2;
        if (refreshing && status == 200 && authorization[0])
            continue; // Fetch playback immediately once the token is ready.
        if (refreshing && status == 400) {
            ESP_LOGW(TAG, "Spotify rejected token refresh; check authorization");
            playback("Sign in again", status);
            needs_pairing = true;
            artwork_clear();
            continue;
        }
        if (!refreshing && status == 200) {
            report_track(&response, last_id, sizeof(last_id));
        } else if (!refreshing && status == 204) {
            playback("No active playback", 0);
            if (last_id[0])
                artwork_clear();
            last_id[0] = '\0';
        } else if (!refreshing && status == 401) {
            authorization[0] = '\0';
        } else if (status == 429) {
            playback("Spotify rate limit", status);
            delay = response.retry_after > 5 ? response.retry_after : 5;
        } else if (status != 200) {
            playback(response.overflow ? "Playback response too large" :
                     refreshing ? "Token refresh failed" : "Playback request failed", status);
            ESP_LOGW(TAG, "Spotify %s returned %d", refreshing ? "token refresh" : "playback", status);
            delay = 30;
        }
        xEventGroupWaitBits(wifi_events, SPOTIFY_CHANGED, pdFALSE, pdTRUE,
                            pdMS_TO_TICKS(delay * 1000));
    }

done:
    free(authorization);
    free(response.body);
    vTaskDelete(NULL);
}

void spotify_prepare(void)
{
    // The non-RF entropy source is available before I2S/video and Wi-Fi start.
    unsigned char random[6];
    bootloader_random_enable();
    esp_fill_random(random, sizeof(random));
    bootloader_random_disable();
    for (size_t i = 0; i < sizeof(random); ++i)
        snprintf(setup_password + 2 * i, 3, "%02X", (unsigned)random[i]);
    setup_screen_prepare(setup_password);

    gpio_set_direction(GPIO_NUM_39, GPIO_MODE_INPUT);
    force_setup = gpio_get_level(GPIO_NUM_39) == 0;
}

void spotify_start(void)
{
    esp_err_t result = nvs_flash_init();
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "NVS unavailable: %s", esp_err_to_name(result));
        update_boot_state(false);
        return;
    }
    saved_settings = calloc(1, sizeof(*saved_settings));
    wifi_credentials_t *credentials = calloc(1, sizeof(*credentials));
    settings_lock = xSemaphoreCreateMutex();
    wifi_events = xEventGroupCreate();
    join_queue = xQueueCreate(1, sizeof(*credentials));
    if (!saved_settings || !credentials || !settings_lock || !wifi_events || !join_queue) {
        ESP_LOGE(TAG, "Could not allocate Spotify settings");
        free(credentials);
        update_boot_state(false);
        return;
    }
    if (!load_settings(saved_settings))
        memset(saved_settings, 0, sizeof(*saved_settings));
    nvs_handle_t nvs;
    if (nvs_open("spotify", NVS_READONLY, &nvs) == ESP_OK) {
        size_t length = sizeof public_status.callback;
        if (nvs_get_str(nvs, "callback", public_status.callback, &length) != ESP_OK)
            public_status.callback[0] = 0;
        nvs_close(nvs);
    }
    publish_settings(NULL);
    strcpy(credentials->ssid, saved_settings->ssid);
    strcpy(credentials->password, saved_settings->password);

    if (!start_wifi() || !setup_start(wifi_sta, setup_ap, wifi_events)
        || xTaskCreate(wifi_task, "wifi-manager", 4096, credentials, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not start Wi-Fi management and the portal");
        free(credentials);
        update_boot_state(false);
        return;
    }
    if (mdns_init() == ESP_OK) {
        if (mdns_hostname_set(PORTAL_HOST) == ESP_OK)
            mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    }
    if (xTaskCreate(spotify_task, "spotify", 8192, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not start Spotify task");
        update_boot_state(false);
    }
}
