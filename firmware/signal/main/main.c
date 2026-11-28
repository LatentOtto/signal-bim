// SPDX-License-Identifier: Apache-2.0

/* ---- Demo configuration: edit these three lines ---------------------------- */
#define LAPTOP_IP     "10.196.86.58"
#define WIFI_SSID     "sritheeswaran"
#define WIFI_PASSWORD "your-password"
/* ---------------------------------------------------------------------------- */

#define SIGNAL_URL     "http://" LAPTOP_IP ":8000/latest"
#define SIGNAL_POLL_MS 300
#define AUDIO_LAPTOP_PORT 5005   /* Laptop bridge receives mic audio here. */
#define AUDIO_DEVICE_PORT 5006   /* Device receives speaker audio here. */

#include <stdio.h>
#include "app_audio.h"
#include "app_display.h"
#include "app_net.h"
#include "app_signal.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "iris_ota_support.h"
#include "iris_screen_mirror.h"
#include "nvs_flash.h"
#include "ui_bundle.h"

static const char *TAG = "signal";

/* The composition root retains owned handles, never controller internals. */
static struct {
    esp_gsp_handle_t ui;
    app_signal_handle_t controller;
    app_net_reading_t net_scratch;   /* Render-task only (single fetch caller). */
} application;

/* Adapts app_net's reading to the UI type; runs on the GSP render task. */
static bool fetch_reading(void *ctx, app_signal_reading_t *out)
{
    (void)ctx;
    app_net_reading_t *in = &application.net_scratch;
    app_net_read(in);
    out->online = in->online;
    out->seq = in->seq;
    snprintf(out->sign, sizeof(out->sign), "%s", in->sign);
    snprintf(out->phrase, sizeof(out->phrase), "%s", in->phrase);
    out->conf = in->conf;
    out->level = app_signal_level_from_string(in->level);
    snprintf(out->caption, sizeof(out->caption), "%s", in->caption);
    return true;
}

void app_main(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());
    ESP_ERROR_CHECK(nvs_flash_init());
    /* Recovery must remain reachable even when the UI bundle cannot be loaded. */
    iris_ota_support_start();

    const app_net_config_t net = {
        .ssid = WIFI_SSID,
        .password = WIFI_PASSWORD,
        .url = SIGNAL_URL,
        .poll_ms = SIGNAL_POLL_MS,
    };
    /* The UI still starts (showing "Connecting…") if networking cannot. */
    ESP_ERROR_CHECK_WITHOUT_ABORT(app_net_start(&net));

    const app_audio_config_t audio = {
        .peer_ip = LAPTOP_IP,
        .peer_port = AUDIO_LAPTOP_PORT,
        .local_port = AUDIO_DEVICE_PORT,
    };
    /* Voice relay is optional: the sign display keeps running without it. */
    ESP_ERROR_CHECK_WITHOUT_ABORT(app_audio_start(&audio));

    esp_gsp_config_t config;
    const esp_err_t err = ui_bundle_open(&config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "GSP UI unavailable (0x%x); Recovery RPC remains active", err);
        return;
    }
    esp_gsp_esp_lcd_config_t display;
    const esp_err_t display_err = app_display_init(&display);
    if (display_err != ESP_OK) {
        ESP_LOGE(TAG, "Display unavailable (0x%x); Recovery RPC remains active", display_err);
        return;
    }
    ESP_ERROR_CHECK(iris_screen_mirror_init());
    ESP_ERROR_CHECK(esp_gsp_esp_lcd_start(&config, &display, &application.ui));
    ESP_ERROR_CHECK(iris_screen_mirror_attach(application.ui));
    ESP_ERROR_CHECK(app_signal_create(application.ui, fetch_reading, NULL,
                                      &application.controller));
    /* Device UI/controller live until reboot. */
    ESP_LOGI(TAG, "Signal display ready; polling %s", SIGNAL_URL);
}
