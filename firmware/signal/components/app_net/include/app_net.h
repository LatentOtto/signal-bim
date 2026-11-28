// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_NET_TEXT_MAX 128   /**< phrase buffer bytes, including NUL. */
#define APP_NET_SHORT_MAX 32   /**< sign/level buffer bytes, including NUL. */
#define APP_NET_CAPTION_MAX 160 /**< caption buffer bytes, including NUL. */

typedef struct {
    const char *ssid;      /**< Borrowed; copied during app_net_start(). */
    const char *password;  /**< Borrowed; copied during app_net_start(). */
    const char *url;       /**< Borrowed; must stay valid for the program lifetime. */
    uint32_t poll_ms;      /**< Delay between GET requests. */
} app_net_config_t;

/** Latest server reading; value copy. */
typedef struct {
    bool online;                       /**< Last request(s) succeeded and parsed. */
    uint32_t seq;
    char sign[APP_NET_SHORT_MAX];
    char phrase[APP_NET_TEXT_MAX];
    float conf;
    char level[APP_NET_SHORT_MAX];
    char caption[APP_NET_CAPTION_MAX]; /**< Optional hearing-person transcript; "" if absent. */
} app_net_reading_t;

/** Start Wi-Fi STA (auto-reconnect) and the HTTP poll task. Call once from task
 * context after nvs_flash_init(). The service lives until reboot. */
esp_err_t app_net_start(const app_net_config_t *config);

/** Copy the latest reading. Safe from any task; never blocks for long. */
void app_net_read(app_net_reading_t *out);

#ifdef __cplusplus
}
#endif
