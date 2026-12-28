// SPDX-License-Identifier: MIT OR GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

enum { GOT_IP = BIT0, SETUP_AP = BIT1, SPOTIFY_CHANGED = BIT2, SPOTIFY_TOKEN_CAPACITY = 1024 };
#define PORTAL_HOST "vintagetv"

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

// Safe to serialize on the home network. No credentials or pairing secrets.
typedef struct {
    char client_id[65], callback[257], ssid[33];
    const char *playback;
    int error;
    bool paired;
} spotify_status_t;
void spotify_status(spotify_status_t *status);
bool spotify_clock_ready(void);
bool spotify_join_wifi(const char *ssid, const char *password);
int spotify_exchange_code(const spotify_pairing_t *pairing, const char *code);
char *spotify_form_value(char *output, const char *value);
bool setup_start(esp_netif_t *sta, esp_netif_t *ap, EventGroupHandle_t events);
