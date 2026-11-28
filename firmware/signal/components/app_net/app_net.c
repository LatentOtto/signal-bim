// SPDX-License-Identifier: Apache-2.0
/* Wi-Fi station plus a periodic HTTP GET of the latest-sign JSON.
 * Single instance (device service until reboot). The poll task is the only
 * writer of `latest`; readers copy it under `lock`. */
#include "app_net.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define BODY_MAX 1024
#define HTTP_TIMEOUT_MS 1500
#define OFFLINE_AFTER_FAILURES 3   /* ~1 s of failures before "Connecting…". */
#define POLL_TASK_STACK 6144
#define POLL_TASK_PRIO 4

static const char *TAG = "app_net";

static struct {
    bool started;
    SemaphoreHandle_t lock;
    app_net_reading_t latest;   /* Guarded by lock. */
    app_net_reading_t parsed;   /* Poll-task scratch. */
    const char *url;
    uint32_t poll_ms;
    char body[BODY_MAX + 1];    /* Poll-task scratch. */
    size_t body_len;
    bool overflow;
} net;

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *e = data;
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %d); retrying", e->reason);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "Wi-Fi connected, IP " IPSTR, IP2STR(&e->ip_info.ip));
    }
}

static esp_err_t http_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_DATA) {
        size_t room = BODY_MAX - net.body_len;
        size_t n = (size_t)evt->data_len;
        if (n > room) {
            n = room;
            net.overflow = true;
        }
        memcpy(net.body + net.body_len, evt->data, n);
        net.body_len += n;
    }
    return ESP_OK;
}

static void copy_str(char *dst, size_t size, const cJSON *item)
{
    snprintf(dst, size, "%s", cJSON_IsString(item) ? item->valuestring : "");
}

static bool parse_body(app_net_reading_t *out)
{
    cJSON *root = cJSON_Parse(net.body);
    if (!root) {
        return false;
    }
    const cJSON *seq = cJSON_GetObjectItemCaseSensitive(root, "seq");
    const bool ok = cJSON_IsNumber(seq);
    if (ok) {
        const cJSON *conf = cJSON_GetObjectItemCaseSensitive(root, "conf");
        out->seq = (uint32_t)seq->valuedouble;
        out->conf = cJSON_IsNumber(conf) ? (float)conf->valuedouble : 0.0f;
        copy_str(out->sign, sizeof(out->sign), cJSON_GetObjectItemCaseSensitive(root, "sign"));
        copy_str(out->phrase, sizeof(out->phrase), cJSON_GetObjectItemCaseSensitive(root, "phrase"));
        copy_str(out->level, sizeof(out->level), cJSON_GetObjectItemCaseSensitive(root, "level"));
        copy_str(out->caption, sizeof(out->caption), cJSON_GetObjectItemCaseSensitive(root, "caption"));
        out->online = true;
    }
    cJSON_Delete(root);
    return ok;
}

static void poll_task(void *arg)
{
    (void)arg;
    const esp_http_client_config_t cfg = {
        .url = net.url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .event_handler = http_event,
        .keep_alive_enable = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        ESP_LOGE(TAG, "HTTP client init failed");
        vTaskDelete(NULL);
        return;
    }
    unsigned failures = OFFLINE_AFTER_FAILURES;
    uint32_t last_seq = UINT32_MAX;
    for (;;) {
        net.body_len = 0;
        net.overflow = false;
        const esp_err_t err = esp_http_client_perform(client);
        const int status = esp_http_client_get_status_code(client);
        net.body[net.body_len] = '\0';
        bool ok = err == ESP_OK && status == 200 && !net.overflow;
        if (ok) {
            memset(&net.parsed, 0, sizeof(net.parsed));
            ok = parse_body(&net.parsed);
        }
        if (ok) {
            failures = 0;
            if (net.parsed.seq != last_seq) {
                ESP_LOGI(TAG, "seq=%u sign=%s level=%s conf=%.2f", (unsigned)net.parsed.seq,
                         net.parsed.sign, net.parsed.level, (double)net.parsed.conf);
                last_seq = net.parsed.seq;
            }
            xSemaphoreTake(net.lock, portMAX_DELAY);
            net.latest = net.parsed;
            xSemaphoreGive(net.lock);
        } else {
            if (failures == OFFLINE_AFTER_FAILURES - 1) {
                ESP_LOGW(TAG, "GET %s failing (err=%s, status=%d)", net.url,
                         esp_err_to_name(err), status);
            }
            if (failures < OFFLINE_AFTER_FAILURES) {
                ++failures;
            }
            if (failures >= OFFLINE_AFTER_FAILURES) {
                xSemaphoreTake(net.lock, portMAX_DELAY);
                net.latest.online = false;
                xSemaphoreGive(net.lock);
            }
            if (err != ESP_OK) {
                /* Drop a possibly broken keep-alive socket before retrying. */
                esp_http_client_close(client);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(net.poll_ms));
    }
}

static esp_err_t start_wifi(const app_net_config_t *config)
{
    esp_err_t err = esp_netif_init();
    if (err == ESP_OK) {
        err = esp_event_loop_create_default();
        if (err == ESP_ERR_INVALID_STATE) {
            err = ESP_OK;   /* Another service already created it. */
        }
    }
    if (err != ESP_OK) {
        return err;
    }
    if (!esp_netif_create_default_wifi_sta()) {
        return ESP_ERR_NO_MEM;
    }
    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init);
    if (err == ESP_OK) {
        err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL);
    }
    if (err == ESP_OK) {
        err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL);
    }
    wifi_config_t wc = {0};
    snprintf((char *)wc.sta.ssid, sizeof(wc.sta.ssid), "%s", config->ssid);
    snprintf((char *)wc.sta.password, sizeof(wc.sta.password), "%s", config->password);
    wc.sta.threshold.authmode = config->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    if (err == ESP_OK) {
        /* Credentials come from source constants; never persist a copy to NVS. */
        err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    }
    if (err == ESP_OK) {
        err = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    }
    if (err == ESP_OK) {
        /* Low latency matters more than power for a 300 ms poll. */
        err = esp_wifi_set_ps(WIFI_PS_NONE);
    }
    if (err == ESP_OK) {
        err = esp_wifi_start();
    }
    memset(&wc, 0, sizeof(wc));
    return err;
}

esp_err_t app_net_start(const app_net_config_t *config)
{
    if (!config || !config->ssid || !config->password || !config->url || config->poll_ms == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (net.started) {
        return ESP_ERR_INVALID_STATE;
    }
    net.lock = xSemaphoreCreateMutex();
    if (!net.lock) {
        return ESP_ERR_NO_MEM;
    }
    net.url = config->url;
    net.poll_ms = config->poll_ms;
    esp_err_t err = start_wifi(config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed: %s", esp_err_to_name(err));
        return err;
    }
    if (xTaskCreate(poll_task, "app_net_poll", POLL_TASK_STACK, NULL, POLL_TASK_PRIO,
                    NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    net.started = true;
    ESP_LOGI(TAG, "Polling %s every %u ms", net.url, (unsigned)net.poll_ms);
    return ESP_OK;
}

void app_net_read(app_net_reading_t *out)
{
    if (!out) {
        return;
    }
    if (!net.started) {
        memset(out, 0, sizeof(*out));
        return;
    }
    xSemaphoreTake(net.lock, portMAX_DELAY);
    *out = net.latest;
    xSemaphoreGive(net.lock);
}
