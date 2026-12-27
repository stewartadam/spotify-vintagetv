// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#include "setup.h"

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha256.h"

#include "setup_page.h"

typedef struct {
    spotify_settings_t *settings;
    esp_netif_t *ap;
    EventGroupHandle_t events;
    spotify_pairing_t pairing;
} setup_t;

static bool from_setup_network(httpd_req_t *req, const setup_t *setup)
{
    struct sockaddr_in local = { 0 };
    socklen_t length = sizeof(local);
    esp_netif_ip_info_t ip;
    char host[32];
    return httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) == ESP_OK
        && (strcmp(host, "192.168.4.1") == 0 || strcmp(host, "192.168.4.1:80") == 0)
        && getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&local, &length) == 0
        && local.sin_family == AF_INET
        && esp_netif_get_ip_info(setup->ap, &ip) == ESP_OK
        && local.sin_addr.s_addr == ip.ip.addr;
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
    if (!ssid || !*ssid || strlen(ssid) >= sizeof(setup->settings->ssid)
        || !password || strlen(password) >= sizeof(setup->settings->password))
        return send_text(req, "400 Bad Request", "Enter a Wi-Fi name and a valid password.");

    setup->pairing.expires_at = 0;
    strcpy(setup->settings->ssid, ssid);
    strcpy(setup->settings->password, password);
    if (!spotify_connect_wifi(setup->settings))
        return send_text(req, "503 Service Unavailable", "Could not start the Wi-Fi connection. Try again.");
    return send_text(req, "200 OK", "Connecting. Your phone may need to rejoin VintageTV-Setup.");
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

    int status = spotify_exchange_code(pairing, code, setup->settings);
    memset(pairing, 0, sizeof(*pairing));
    if (status != 200)
        return send_text(req, "502 Bad Gateway", "Spotify pairing failed. Check app access and start authorization again.");

    esp_err_t result = send_text(req, "200 OK", "Spotify connected. You can return your phone to its usual Wi-Fi.");
    xEventGroupSetBits(setup->events, PAIRED);
    return result;
}

static esp_err_t handle(httpd_req_t *req)
{
    setup_t *setup = req->user_ctx;
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (!from_setup_network(req, setup))
        return send_text(req, "403 Forbidden", "Join VintageTV-Setup to configure this device.");
    if (req->method == HTTP_GET) {
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        return httpd_resp_send(req, setup_page, sizeof(setup_page));
    }
    cJSON *json = read_json(req);
    if (!cJSON_IsObject(json)) {
        cJSON_Delete(json);
        return send_text(req, "400 Bad Request", "Invalid setup request.");
    }

    esp_err_t result;
    if (strcmp(req->uri, "/wifi") == 0)
        result = setup_wifi(req, setup, json);
    else if (strcmp(req->uri, "/spotify/start") == 0)
        result = start_pairing(req, setup, json);
    else
        result = finish_pairing(req, setup, json);
    cJSON_Delete(json);
    return result;
}

bool setup_run(spotify_settings_t *settings, esp_netif_t *ap, EventGroupHandle_t events)
{
    setup_t setup = { .settings = settings, .ap = ap, .events = events };
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;
    httpd_handle_t server;
    if (httpd_start(&server, &config) != ESP_OK)
        return false;

    httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = handle, .user_ctx = &setup },
        { .uri = "/wifi", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
        { .uri = "/spotify/start", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
        { .uri = "/spotify/finish", .method = HTTP_POST, .handler = handle, .user_ctx = &setup },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        if (httpd_register_uri_handler(server, &routes[i]) != ESP_OK) {
            httpd_stop(server);
            return false;
        }
    }

    EventBits_t result = xEventGroupWaitBits(events, PAIRED, pdTRUE, pdTRUE,
                                             pdMS_TO_TICKS(20 * 60 * 1000));
    if (result & PAIRED)
        vTaskDelay(pdMS_TO_TICKS(1000));
    httpd_stop(server);
    return (result & PAIRED) != 0;
}
