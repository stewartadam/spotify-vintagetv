// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

enum { GOT_IP = BIT0, PAIRED = BIT1, SPOTIFY_TOKEN_CAPACITY = 1024 };

typedef struct {
    char ssid[33];
    char password[65];
    char client_id[65];
    char refresh_token[SPOTIFY_TOKEN_CAPACITY];
} spotify_settings_t;

typedef struct {
    char client_id[65];
    char callback[257];
    char state[44];
    char verifier[44];
    int64_t expires_at;
} spotify_pairing_t;

bool spotify_clock_ready(void);
bool spotify_connect_wifi(const spotify_settings_t *settings);
bool spotify_save_settings(const spotify_settings_t *settings);
int spotify_exchange_code(const spotify_pairing_t *pairing, const char *code,
                          spotify_settings_t *settings);
char *spotify_form_value(char *output, const char *value);
bool setup_run(spotify_settings_t *settings, esp_netif_t *ap, EventGroupHandle_t events);
