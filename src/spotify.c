// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "spotify.h"
#include "setup.h"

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
#include "esp_sntp.h"
#include "esp_wifi.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

enum { RESPONSE_CAPACITY = 12288, TOKEN_CAPACITY = SPOTIFY_TOKEN_CAPACITY };
static const char *TAG = "spotify";
static EventGroupHandle_t wifi_events;
static esp_netif_t *setup_ap;
static char setup_password[21];
static bool force_setup;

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
        && size == sizeof(*settings) && settings->ssid[0]
        && settings->client_id[0] && settings->refresh_token[0];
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

bool spotify_save_settings(const spotify_settings_t *settings)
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
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
        xEventGroupClearBits(wifi_events, GOT_IP);
}

static bool start_wifi(bool setup)
{
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    wifi_events = xEventGroupCreate();
    if (!wifi_events || esp_netif_init() != ESP_OK
        || esp_event_loop_create_default() != ESP_OK || !esp_netif_create_default_wifi_sta()
        || esp_wifi_init(&init) != ESP_OK
        || esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL) != ESP_OK
        || esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, wifi_event, NULL) != ESP_OK
        || esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK
        || esp_wifi_set_mode(setup ? WIFI_MODE_APSTA : WIFI_MODE_STA) != ESP_OK)
        return false;
    if (setup) {
        setup_ap = esp_netif_create_default_wifi_ap();
        wifi_config_t config = {
            .ap = { .ssid = "VintageTV-Setup", .authmode = WIFI_AUTH_WPA2_PSK, .max_connection = 1 },
        };
        memcpy(config.ap.password, setup_password, strlen(setup_password));
        if (!setup_ap || esp_wifi_set_config(WIFI_IF_AP, &config) != ESP_OK)
            return false;
    }
    return esp_wifi_start() == ESP_OK;
}

bool spotify_connect_wifi(const spotify_settings_t *settings)
{
    wifi_config_t config = { 0 };
    memcpy(config.sta.ssid, settings->ssid, strlen(settings->ssid));
    memcpy(config.sta.password, settings->password, strlen(settings->password));
    esp_wifi_disconnect();
    xEventGroupClearBits(wifi_events, GOT_IP);
    return esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK && esp_wifi_connect() == ESP_OK;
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
        if (!spotify_save_settings(settings))
            ESP_LOGW(TAG, "Could not save the rotated refresh token");
    }
    snprintf(authorization, TOKEN_CAPACITY + sizeof("Bearer "), "Bearer %s", access);
    cJSON_Delete(json);
    return 200;
}

int spotify_exchange_code(const spotify_pairing_t *pairing, const char *code,
                          spotify_settings_t *settings)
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
        if (token && *token && strlen(token) < sizeof(settings->refresh_token)) {
            strcpy(settings->client_id, pairing->client_id);
            strcpy(settings->refresh_token, token);
            if (!spotify_save_settings(settings))
                status = -1;
        } else {
            status = -1;
        }
        cJSON_Delete(json);
    }
    free(response.body);
    return status;
}

static void report_track(const char *body, char *last_id, size_t id_capacity)
{
    cJSON *json = cJSON_Parse(body);
    cJSON *item = cJSON_GetObjectItemCaseSensitive(json, "item");
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "id"));
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "name"));
    cJSON *artists = cJSON_GetObjectItemCaseSensitive(item, "artists");
    const char *artist = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetArrayItem(artists, 0), "name"));
    if (id && name && strlen(id) < id_capacity && strcmp(id, last_id) != 0) {
        strcpy(last_id, id);
        ESP_LOGI(TAG, "Now playing: %.120s / %.120s", name, artist ? artist : "Unknown artist");
    }
    cJSON_Delete(json);
}

static void spotify_task(void *arg)
{
    spotify_settings_t *settings = arg;
    response_t response = { .capacity = RESPONSE_CAPACITY };
    char *authorization = NULL;
    bool setup = force_setup || !settings->refresh_token[0];
    if (!start_wifi(setup)) {
        ESP_LOGE(TAG, "Could not initialize Spotify networking");
        goto done;
    }
    if (settings->ssid[0])
        spotify_connect_wifi(settings);
    if (setup) {
        ESP_LOGI(TAG, "Join VintageTV-Setup with password %s, then open http://192.168.4.1", setup_password);
        bool paired = setup_run(settings, setup_ap, wifi_events);
        esp_wifi_set_mode(WIFI_MODE_STA);
        if (!paired)
            goto done;
    }
    authorization = calloc(1, TOKEN_CAPACITY + sizeof("Bearer "));
    response.body = malloc(response.capacity);
    if (!authorization || !response.body) {
        ESP_LOGE(TAG, "Not enough memory for Spotify polling");
        goto done;
    }
    char last_id[64] = "";
    for (;;) {
        if (!(xEventGroupGetBits(wifi_events) & GOT_IP)) {
            esp_wifi_connect();
            if (!(xEventGroupWaitBits(wifi_events, GOT_IP, pdFALSE, pdTRUE,
                                      pdMS_TO_TICKS(15000)) & GOT_IP))
                continue;
        }
        if (!spotify_clock_ready()) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        bool refreshing = !authorization[0];
        int status = refreshing ? refresh_access(settings, authorization, &response)
            : request("https://api.spotify.com/v1/me/player/currently-playing",
                      NULL, authorization, &response);
        unsigned delay = 5;
        if (refreshing && status == 400) {
            ESP_LOGW(TAG, "Spotify rejected token refresh; check authorization");
            break;
        }
        if (!refreshing && status == 200) {
            report_track(response.body, last_id, sizeof(last_id));
        } else if (!refreshing && status == 204) {
            last_id[0] = '\0';
        } else if (!refreshing && status == 401) {
            authorization[0] = '\0';
        } else if (status == 429) {
            delay = response.retry_after > 5 ? response.retry_after : 5;
        } else if (status != 200) {
            ESP_LOGW(TAG, "Spotify %s returned %d", refreshing ? "token refresh" : "playback", status);
            delay = 30;
        }
        vTaskDelay(pdMS_TO_TICKS(delay * 1000));
    }

done:
    free(authorization);
    free(response.body);
    free(settings);
    vTaskDelete(NULL);
}

void spotify_prepare(void)
{
    // The non-RF entropy source is available before I2S/video and Wi-Fi start.
    unsigned char random[10];
    bootloader_random_enable();
    esp_fill_random(random, sizeof(random));
    bootloader_random_disable();
    for (size_t i = 0; i < sizeof(random); ++i)
        snprintf(setup_password + 2 * i, 3, "%02x", (unsigned)random[i]);

    gpio_set_direction(GPIO_NUM_39, GPIO_MODE_INPUT);
    force_setup = gpio_get_level(GPIO_NUM_39) == 0;
}

void spotify_start(void)
{
    esp_err_t result = nvs_flash_init();
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "NVS unavailable: %s", esp_err_to_name(result));
        return;
    }
    spotify_settings_t *settings = calloc(1, sizeof(*settings));
    if (!settings) {
        ESP_LOGE(TAG, "Could not allocate Spotify settings");
        return;
    }
    if (!load_settings(settings))
        memset(settings, 0, sizeof(*settings));

    nvs_handle_t nvs;
    if ((force_setup || !settings->refresh_token[0])
        && nvs_open("spotify", NVS_READWRITE, &nvs) == ESP_OK) {
        char saved[sizeof(setup_password)];
        size_t size = sizeof(saved);
        if (nvs_get_str(nvs, "setup_key", saved, &size) == ESP_OK
            && size == sizeof(saved)) {
            memcpy(setup_password, saved, sizeof(saved));
        } else if (nvs_set_str(nvs, "setup_key", setup_password) != ESP_OK
                   || nvs_commit(nvs) != ESP_OK) {
            ESP_LOGW(TAG, "Could not save setup Wi-Fi password");
        }
        nvs_close(nvs);
    }
    if (xTaskCreate(spotify_task, "spotify", 8192, settings, 4, NULL) != pdPASS) {
        free(settings);
        ESP_LOGE(TAG, "Could not start Spotify task");
    }
}
