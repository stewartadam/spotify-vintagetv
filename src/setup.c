// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "setup.h"
#include "release.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "artwork.h"
#include "pattern.h"
#include "setup_screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_app_format.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha256.h"

#include "setup_page.h"

typedef struct {
    esp_netif_t *sta;
    esp_netif_t *ap;
    EventGroupHandle_t events;
    spotify_pairing_t pairing;
} setup_t;

typedef enum { INTERFACE_NONE, INTERFACE_SETUP, INTERFACE_HOME } portal_interface_t;

static portal_interface_t request_interface(httpd_req_t *req, const setup_t *setup)
{
    struct sockaddr_storage local = { 0 };
    uint32_t local_ip;
    socklen_t length = sizeof(local);
    esp_netif_ip_info_t ip;
    char host[32], address[24];
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK
        || getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&local, &length) != 0)
        return INTERFACE_NONE;
    if (local.ss_family == AF_INET && length >= sizeof(struct sockaddr_in)) {
        local_ip = ((const struct sockaddr_in *)&local)->sin_addr.s_addr;
#if CONFIG_LWIP_IPV6
    } else if (local.ss_family == AF_INET6 && length >= sizeof(struct sockaddr_in6)) {
        // The dual-stack HTTP listener reports IPv4 as ::ffff:a.b.c.d.
        static const uint8_t mapped[12] = { [10] = 0xff, [11] = 0xff };
        const uint8_t *bytes = ((const struct sockaddr_in6 *)&local)->sin6_addr.s6_addr;
        if (memcmp(bytes, mapped, sizeof mapped) != 0)
            return INTERFACE_NONE;
        memcpy(&local_ip, bytes + sizeof mapped, sizeof local_ip);
#endif
    } else {
        return INTERFACE_NONE;
    }
    char *port = strchr(host, ':');
    if (port) {
        if (strcmp(port, ":80") != 0)
            return INTERFACE_NONE;
        *port = '\0';
    }
    EventBits_t bits = xEventGroupGetBits(setup->events);
    if ((bits & SETUP_AP) && strcmp(host, SETUP_ADDRESS) == 0
        && esp_netif_get_ip_info(setup->ap, &ip) == ESP_OK
        && local_ip == ip.ip.addr)
        return INTERFACE_SETUP;
    if (!(bits & GOT_IP) || esp_netif_get_ip_info(setup->sta, &ip) != ESP_OK
        || local_ip != ip.ip.addr)
        return INTERFACE_NONE;
    snprintf(address, sizeof(address), IPSTR, IP2STR(&ip.ip));
    if (strcmp(host, address) == 0 || strcasecmp(host, PORTAL_HOST ".local") == 0)
        return INTERFACE_HOME;
    return INTERFACE_NONE;
}

static bool header_is(httpd_req_t *req, const char *key, const char *value)
{
    char header[32];
    return httpd_req_get_hdr_value_str(req, key, header, sizeof(header)) == ESP_OK
        && strcmp(header, value) == 0;
}

static esp_err_t send_text(httpd_req_t *req, const char *status, const char *message)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, message);
}

static cJSON *read_json(httpd_req_t *req)
{
    if (req->content_len == 0 || req->content_len > 4096)
        return NULL;
    char content_type[24];
    if (httpd_req_get_hdr_value_str(req, "Content-Type", content_type, sizeof(content_type)) != ESP_OK
        || strcmp(content_type, "application/json") != 0)
        return NULL;

    char *body = malloc(req->content_len + 1);
    if (!body)
        return NULL;
    size_t read = 0;
    while (read < req->content_len) {
        int count = httpd_req_recv(req, body + read, req->content_len - read);
        if (count <= 0) {
            free(body);
            return NULL;
        }
        read += (size_t)count;
    }
    body[read] = '\0';
    cJSON *json = cJSON_ParseWithOpts(body, NULL, true);
    free(body);
    return json;
}

static const char *field(const cJSON *json, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, key));
}

static esp_err_t setup_wifi(httpd_req_t *req, setup_t *setup, const cJSON *json)
{
    const char *ssid = field(json, "ssid");
    const char *password = field(json, "password");
    if (!ssid || !password || !spotify_join_wifi(ssid, password))
        return send_text(req, "400 Bad Request", "Enter a Wi-Fi name and a valid password.");

    setup->pairing.expires_at = 0;
    return send_text(req, "200 OK", "Connecting. Wait for the home address below, then switch to home Wi-Fi.");
}

static bool base64_url(const unsigned char input[32], char output[44])
{
    unsigned char encoded[48];
    size_t size;
    if (mbedtls_base64_encode(encoded, sizeof(encoded), &size, input, 32) != 0 || size != 44)
        return false;
    for (size_t i = 0; i < 43; ++i)
        output[i] = encoded[i] == '+' ? '-' : encoded[i] == '/' ? '_' : (char)encoded[i];
    output[43] = '\0';
    return true;
}

static bool make_pairing(spotify_pairing_t *pairing)
{
    unsigned char random[32];
    esp_fill_random(random, sizeof(random));
    if (!base64_url(random, pairing->state))
        return false;
    esp_fill_random(random, sizeof(random));
    return base64_url(random, pairing->verifier);
}

static esp_err_t start_pairing(httpd_req_t *req, setup_t *setup, const cJSON *json)
{
    const char *client = field(json, "client_id");
    const char *callback = field(json, "callback");
    if (!client || strlen(client) != 32 || strspn(client, "0123456789abcdefABCDEF") != 32
        || !callback || strlen(callback) >= sizeof(setup->pairing.callback)
        || strncmp(callback, "https://", 8) != 0 || !callback[8]
        || strpbrk(callback, " \r\n\t#"))
        return send_text(req, "400 Bad Request", "Enter the Spotify Client ID and registered HTTPS callback URL.");
    if (!spotify_clock_ready())
        return send_text(req, "503 Service Unavailable", "The Stamp is waiting for Wi-Fi and clock sync. Try again in a few seconds.");

    spotify_pairing_t *pairing = &setup->pairing;
    pairing->expires_at = 0;
    unsigned char digest[32];
    char challenge[44];
    if (!make_pairing(pairing)
        || mbedtls_sha256_ret((const unsigned char *)pairing->verifier, 43, digest, 0) != 0
        || !base64_url(digest, challenge))
        return send_text(req, "500 Internal Server Error", "Could not start authorization.");

    strcpy(pairing->client_id, client);
    strcpy(pairing->callback, callback);
    char url[1100];
    char *cursor = stpcpy(url, "https://accounts.spotify.com/authorize?response_type=code"
        "&scope=user-read-currently-playing&code_challenge_method=S256&client_id=");
    cursor = spotify_form_value(cursor, client);
    cursor = spotify_form_value(stpcpy(cursor, "&redirect_uri="), callback);
    cursor = spotify_form_value(stpcpy(cursor, "&state="), pairing->state);
    spotify_form_value(stpcpy(cursor, "&code_challenge="), challenge);
    pairing->expires_at = esp_timer_get_time() + INT64_C(600000000);
    return send_text(req, "200 OK", url);
}

static esp_err_t finish_pairing(httpd_req_t *req, setup_t *setup, const cJSON *json)
{
    spotify_pairing_t *pairing = &setup->pairing;
    const char *state = field(json, "state");
    const char *code = field(json, "code");
    if (!state || !code || !*code || strlen(code) > 2048
        || !pairing->expires_at || esp_timer_get_time() >= pairing->expires_at
        || strcmp(state, pairing->state) != 0)
        return send_text(req, "400 Bad Request", "Pairing response invalid or expired. Start authorization again.");
    if (!spotify_clock_ready())
        return send_text(req, "503 Service Unavailable", "The Stamp needs an internet connection before it can pair.");

    int status = spotify_exchange_code(pairing, code);
    memset(pairing, 0, sizeof(*pairing));
    if (status != 200)
        return send_text(req, "502 Bad Gateway", "Spotify pairing failed. Check app access and start authorization again.");

    return send_text(req, "200 OK", "Spotify connected.");
}

static esp_err_t portal_status(httpd_req_t *req, const setup_t *setup, portal_interface_t interface)
{
    char address[24] = "";
    esp_netif_ip_info_t ip;
    if ((xEventGroupGetBits(setup->events) & GOT_IP)
        && esp_netif_get_ip_info(setup->sta, &ip) == ESP_OK)
        snprintf(address, sizeof(address), IPSTR, IP2STR(&ip.ip));
    const esp_partition_t *slot = esp_ota_get_running_partition();
    cJSON *json = cJSON_CreateObject();
    if (!json) return ESP_FAIL;
    cJSON_AddBoolToObject(json, "setup", interface == INTERFACE_SETUP);
    cJSON_AddStringToObject(json, "address", address);
    if (interface == INTERFACE_HOME) {
        spotify_status_t status;
        spotify_status(&status);
        cJSON_AddStringToObject(json, "ssid", status.ssid);
        cJSON_AddBoolToObject(json, "paired", status.paired);
        cJSON_AddStringToObject(json, "client_id", status.client_id);
        cJSON_AddStringToObject(json, "callback", status.callback);
        cJSON_AddStringToObject(json, "playback", status.playback);
        cJSON_AddNumberToObject(json, "error", status.error);
        cJSON_AddBoolToObject(json, "pattern", artwork_pattern_enabled());
        cJSON_AddBoolToObject(json, "effects", artwork_effects());
        cJSON_AddBoolToObject(json, "artwork", artwork_ready());
        cJSON_AddStringToObject(json, "slot", slot->label);
        cJSON_AddStringToObject(json, "version", esp_ota_get_app_description()->version);
        cJSON_AddNumberToObject(json, "fps10", artwork_fps_tenths());
        cJSON_AddNumberToObject(json, "heap", esp_get_free_heap_size());
    }
    char *body = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (!body) return ESP_FAIL;
    httpd_resp_set_type(req, "application/json");
    esp_err_t result = httpd_resp_sendstr(req, body);
    cJSON_free(body);
    return result;
}

// The server handles one request at a time. A check only fetches metadata.
// An install must match the exact result the user reviewed.
static Release checked;

static esp_http_client_handle_t open_release(const char *name)
{
    char url[160];
    snprintf(url, sizeof url, RELEASE_BASE "%s", name);
    esp_http_client_config_t cfg = {
        .url = url, .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true, .timeout_ms = 12000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return NULL;
    esp_http_client_set_header(client, "Accept-Encoding", "identity");
    esp_http_client_set_header(client, "Cache-Control", "no-cache");
    if (esp_http_client_open(client, 0) != ESP_OK || esp_http_client_fetch_headers(client) < 0) {
        esp_http_client_cleanup(client);
        return NULL;
    }
    return client;
}

static esp_err_t check_release(httpd_req_t *req)
{
    checked = (Release){0};
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (!target || !spotify_clock_ready())
        return send_text(req, "503 Service Unavailable", "Waiting for Wi-Fi, clock sync or an update slot.");
    esp_http_client_handle_t client = open_release("manifest.json");
    if (!client)
        return send_text(req, "502 Bad Gateway", "Could not connect to GitHub Pages. Try again later.");
    int status = esp_http_client_get_status_code(client);
    char body[768];
    int n = status == 200 ? esp_http_client_read_response(client, body, sizeof body) : 0;
    bool complete = n > 0 && n < sizeof body && esp_http_client_is_complete_data_received(client);
    esp_http_client_cleanup(client);
    if (!complete)
        return send_text(req, "502 Bad Gateway", "The firmware manifest is unavailable. Manual upload is still available.");
    body[n] = 0;
    if (strlen(body) != n || !release_parse(body, esp_ota_get_app_description()->version, target->size, &checked))
        return send_text(req, "502 Bad Gateway", "Invalid or incompatible firmware manifest.");
    snprintf(body, sizeof body, "{\"version\":\"%s\",\"available\":%s,\"size\":%u,\"sha256\":\"%s\"}",
             checked.version, checked.newer ? "true" : "false", (unsigned)checked.size, checked.sha256);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

static bool read_image(httpd_req_t *req, esp_http_client_handle_t remote,
                       char *buffer, size_t size, int64_t deadline)
{
    while (size && esp_timer_get_time() < deadline) {
        int count = remote ? esp_http_client_read(remote, buffer, size) : httpd_req_recv(req, buffer, size);
        if (count <= 0) return false;
        buffer += count;
        size -= (size_t)count;
    }
    return size == 0;
}

// Hash the bytes actually written to the inactive slot, in bounded chunks.
static bool verify_release(const esp_partition_t *target, char *buffer, size_t capacity)
{
    mbedtls_sha256_context ctx;
    unsigned char digest[32];
    mbedtls_sha256_init(&ctx);
    bool ok = mbedtls_sha256_starts_ret(&ctx, 0) == 0;
    for (size_t offset = 0; ok && offset < checked.size; offset += capacity) {
        size_t n = checked.size - offset;
        if (n > capacity) n = capacity;
        ok = esp_partition_read(target, offset, buffer, n) == ESP_OK
            && mbedtls_sha256_update_ret(&ctx, (unsigned char *)buffer, n) == 0;
    }
    ok = ok && mbedtls_sha256_finish_ret(&ctx, digest) == 0;
    mbedtls_sha256_free(&ctx);
    if (!ok) return false;
    char hex[65];
    for (int i = 0; i < 32; ++i)
        snprintf(hex + 2*i, 3, "%02x", (unsigned)digest[i]);
    return strcmp(hex, checked.sha256) == 0;
}

static esp_err_t upload_firmware(httpd_req_t *req, esp_http_client_handle_t remote)
{
    enum { HEADER = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) };
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (!target)
        return send_text(req, "503 Service Unavailable", "No inactive OTA slot. Install the OTA layout over USB first.");
    size_t length = remote ? checked.size : req->content_len;
    if (length <= HEADER + sizeof(esp_app_desc_t) || length > target->size
        || (!remote && !header_is(req, "Content-Type", "application/octet-stream")))
        return send_text(req, "400 Bad Request", "Select a Vintage TV application firmware.bin that fits the OTA slot.");

    char buffer[2048];
    size_t prefix = HEADER + sizeof(esp_app_desc_t);
    int64_t deadline = esp_timer_get_time() + INT64_C(180000000);
    if (!read_image(req, remote, buffer, prefix, deadline))
        return send_text(req, "408 Request Timeout", "The firmware upload was interrupted.");
    esp_app_desc_t image, current;
    memcpy(&image, buffer + HEADER, sizeof(image));
    if ((unsigned char)buffer[0] != ESP_IMAGE_HEADER_MAGIC
        || image.magic_word != ESP_APP_DESC_MAGIC_WORD
        || esp_ota_get_partition_description(esp_ota_get_running_partition(), &current) != ESP_OK
        || memcmp(image.project_name, current.project_name, sizeof(image.project_name)) != 0
        || memcmp(image.version, "ota-", 4) != 0
        || (remote && strncmp(image.version, checked.version, sizeof image.version) != 0))
        return send_text(req, "400 Bad Request", "Select an OTA-capable Vintage TV application firmware.bin.");

    esp_ota_handle_t update;
    if (esp_ota_begin(target, length, &update) != ESP_OK)
        return send_text(req, "503 Service Unavailable", "The inactive slot is unavailable. Try again after startup.");
    esp_err_t result = esp_ota_write(update, buffer, prefix);
    size_t remaining = length - prefix;
    while (result == ESP_OK && remaining) {
        size_t size = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
        if (!read_image(req, remote, buffer, size, deadline)) {
            esp_ota_abort(update);
            return send_text(req, "408 Request Timeout", "The firmware upload was interrupted.");
        }
        result = esp_ota_write(update, buffer, size);
        remaining -= size;
    }
    if (result != ESP_OK) {
        esp_ota_abort(update);
        return send_text(req, "500 Internal Server Error", "Could not write the inactive slot.");
    }
    if (esp_ota_end(update) != ESP_OK)
        return send_text(req, "400 Bad Request", "The firmware image failed ESP32 validation.");
    if (remote && !verify_release(target, buffer, sizeof buffer))
        return send_text(req, "400 Bad Request", "Firmware checksum mismatch. The running firmware is unchanged.");
    if (esp_ota_set_boot_partition(target) != ESP_OK)
        return send_text(req, "500 Internal Server Error", "Could not schedule the firmware for boot.");

    result = send_text(req, "200 OK", "Firmware installed. The Stamp is restarting.");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return result;
}

static esp_err_t install_release(httpd_req_t *req, const cJSON *json)
{
    const char *version = field(json, "version"), *hash = field(json, "sha256");
    if (!checked.newer || !version || !hash || strcmp(version, checked.version) || strcmp(hash, checked.sha256))
        return send_text(req, "409 Conflict", "Check for updates again before installing.");
    char file[24];
    snprintf(file, sizeof file, "%s.bin", checked.version);
    esp_http_client_handle_t client = open_release(file);
    if (!client)
        return send_text(req, "502 Bad Gateway", "Could not connect to the firmware host.");
    esp_err_t result;
    if (esp_http_client_get_status_code(client) == 200
        && esp_http_client_get_content_length(client) == checked.size)
        result = upload_firmware(req, client);
    else
        result = send_text(req, "502 Bad Gateway", "Firmware unavailable or size mismatch. Check again later.");
    esp_http_client_cleanup(client);
    return result;
}

static esp_err_t preview(httpd_req_t *req)
{
    uint32_t block[320]; // Eight rows, never hold the display lock over network I/O.
    enum { WORDS = sizeof block / sizeof block[0] };
    _Static_assert(PATTERN_WORDS % WORDS == 0, "Incomplete preview block");
    httpd_resp_set_type(req, "application/octet-stream");
    for (unsigned offset = 0; offset < PATTERN_WORDS; offset += WORDS) {
        if (!artwork_preview(block, offset, WORDS)) {
            if (offset) return ESP_FAIL;
            return send_text(req, "503 Service Unavailable", "Preview paused during TV setup.");
        }
        if (httpd_resp_send_chunk(req, (const char *)block, sizeof block) != ESP_OK)
            return ESP_FAIL;
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

// Each client pull returns one packed 4-bpp frame. The browser bounds
// outstanding pulls so the server can service other routes between frames.
static esp_err_t preview_socket(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        char host[32], origin[48], expected[48];
        if (request_interface(req, req->user_ctx) != INTERFACE_HOME ||
            httpd_req_get_hdr_value_str(req, "Host", host, sizeof host) != ESP_OK ||
            httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof origin) != ESP_OK)
            return ESP_FAIL;
        snprintf(expected, sizeof expected, "http://%s", host);
        if (strcasecmp(origin, expected)) return ESP_FAIL;
        int yes = 1;
        setsockopt(httpd_req_to_sockfd(req), IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
        return ESP_OK;
    }
    uint8_t mode;
    httpd_ws_frame_t pull = {.payload = &mode};
    if (httpd_ws_recv_frame(req, &pull, 1) != ESP_OK || pull.type != HTTPD_WS_TYPE_TEXT
        || !pull.final || pull.len != 1 || (mode != 'S' && mode != 'F'))
        return ESP_FAIL;
    enum { WORDS = PATTERN_WORDS / 4 };
    uint32_t *block = malloc(WORDS * sizeof *block);
    if (!block) return ESP_FAIL;
    esp_err_t result = ESP_OK;
    int chunks = mode == 'S' ? 1 : 4;
    for (int i = 0; i < chunks; ++i) {
        bool ok = mode == 'S' ? artwork_thumbnail(block) : artwork_preview(block, i * WORDS, WORDS);
        if (!ok) {
            result = ESP_FAIL;
            break;
        }
        httpd_ws_frame_t message = {
            .type = i ? HTTPD_WS_TYPE_CONTINUE : HTTPD_WS_TYPE_BINARY,
            .fragmented = chunks > 1, .final = i + 1 == chunks,
            .payload = (uint8_t *)block, .len = WORDS * sizeof *block,
        };
        result = httpd_ws_send_frame(req, &message);
        if (result != ESP_OK) break;
    }
    free(block);
    return result;
}

static esp_err_t handle(httpd_req_t *req)
{
    setup_t *setup = req->user_ctx;
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    portal_interface_t interface = request_interface(req, setup);
    if (interface == INTERFACE_NONE)
        return send_text(req, "403 Forbidden", "Open the portal from home Wi-Fi or VintageTV-Setup.");
    if (req->method == HTTP_GET) {
        if (strcmp(req->uri, "/status") == 0)
            return portal_status(req, setup, interface);
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        return httpd_resp_send(req, setup_page, sizeof(setup_page));
    }
    bool wifi = strcmp(req->uri, "/wifi") == 0;
    // Setup access is gated by the random WPA2 key on TV. On the trusted
    // LAN require the local Host/interface and a non-simple request header.
    if (!header_is(req, "X-VintageTV-Request", "1")
        || (interface == INTERFACE_SETUP) != wifi)
        return send_text(req, "403 Forbidden", "Use setup Wi-Fi for network setup and home Wi-Fi for settings.");

    if (strcmp(req->uri, "/preview") == 0)
        return preview(req);
    if (strcmp(req->uri, "/update") == 0)
        return upload_firmware(req, NULL);
    if (strcmp(req->uri, "/updates/check") == 0)
        return check_release(req);
    cJSON *json = read_json(req);
    if (!cJSON_IsObject(json)) {
        cJSON_Delete(json);
        return send_text(req, "400 Bad Request", "Invalid setup request.");
    }

    esp_err_t result;
    if (wifi)
        result = setup_wifi(req, setup, json);
    else if (strcmp(req->uri, "/updates/install") == 0)
        result = install_release(req, json);
    else if (strcmp(req->uri, "/spotify/start") == 0)
        result = start_pairing(req, setup, json);
    else if (strcmp(req->uri, "/spotify/finish") == 0)
        result = finish_pairing(req, setup, json);
    else {
        cJSON *pattern = cJSON_GetObjectItemCaseSensitive(json, "pattern");
        if (cJSON_IsBool(pattern)) {
            cJSON *effects = cJSON_GetObjectItemCaseSensitive(json, "effects");
            if (cJSON_IsBool(effects)) artwork_set_effects(cJSON_IsTrue(effects));
            artwork_set_pattern(cJSON_IsTrue(pattern));
            result = send_text(req, "200 OK", cJSON_IsTrue(pattern) ? "Test pattern selected." : "Spotify artwork selected.");
        } else {
            result = send_text(req, "400 Bad Request", "Select a display mode.");
        }
    }
    cJSON_Delete(json);
    return result;
}

bool setup_start(esp_netif_t *sta, esp_netif_t *ap, EventGroupHandle_t events)
{
    static setup_t setup;
    setup.sta = sta;
    setup.ap = ap;
    setup.events = events;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_uri_handlers = 11;
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 8;
    httpd_handle_t server;
    if (httpd_start(&server, &config) != ESP_OK)
        return false;

    httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = handle, .user_ctx = &setup },
        { .uri = "/status", .method = HTTP_GET, .handler = handle, .user_ctx = &setup },
        { .uri = "/stream", .method = HTTP_GET, .handler = preview_socket, .user_ctx = &setup, .is_websocket = true },
        { .uri = "/preview", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
        { .uri = "/wifi", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
        { .uri = "/spotify/start", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
        { .uri = "/spotify/finish", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
        { .uri = "/display", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
        { .uri = "/updates/check", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
        { .uri = "/updates/install", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
        { .uri = "/update", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        if (httpd_register_uri_handler(server, &routes[i]) != ESP_OK) {
            httpd_stop(server);
            return false;
        }
    }

    return true;
}
