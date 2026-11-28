// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_gsp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_SIGNAL_SIGN_MAX 32    /**< Sign buffer bytes, including NUL. */
#define APP_SIGNAL_PHRASE_MAX 128 /**< Phrase buffer bytes, including NUL. */
#define APP_SIGNAL_CAPTION_MAX 160 /**< Caption buffer bytes, including NUL. */

/** Background severity; unknown server values map to APP_SIGNAL_LEVEL_IDLE. */
typedef enum {
    APP_SIGNAL_LEVEL_IDLE = 0,
    APP_SIGNAL_LEVEL_LOW,
    APP_SIGNAL_LEVEL_MEDIUM,
    APP_SIGNAL_LEVEL_HIGH,
} app_signal_level_t;

/** One reading as seen by the UI; plain value type with no pointers. */
typedef struct {
    bool online;                         /**< False while requests are failing. */
    uint32_t seq;                        /**< Server sequence; a change triggers redraw. */
    char sign[APP_SIGNAL_SIGN_MAX];      /**< UTF-8, NUL-terminated. */
    char phrase[APP_SIGNAL_PHRASE_MAX];  /**< UTF-8, NUL-terminated. */
    float conf;                          /**< Confidence 0.0..1.0 (clamped for display). */
    app_signal_level_t level;
    char caption[APP_SIGNAL_CAPTION_MAX]; /**< Hearing-person transcript; "" hides it. */
} app_signal_reading_t;

/** Fill *out with the latest reading; runs on the GSP render task every
 * APP_SIGNAL_POLL_MS. Must not block. Returns false when nothing is available,
 * which the controller treats as offline. */
typedef bool (*app_signal_fetch_fn)(void *ctx, app_signal_reading_t *out);

/** Opaque UI controller; ownership and threading contracts: ../README.md. */
typedef struct app_signal *app_signal_handle_t;

/** Map a server level string ("high", "medium", "low", "idle") to the enum. */
app_signal_level_t app_signal_level_from_string(const char *level);

/** Create the controller and start its poll timer. fetch is borrowed and called
 * with fetch_ctx; both must outlive the controller. Clears *out_handle on failure. */
esp_gsp_err_t app_signal_create(esp_gsp_handle_t ui, app_signal_fetch_fn fetch,
                                void *fetch_ctx, app_signal_handle_t *out_handle);

/** Stop the timer, release the controller and clear *handle. Quiesce GSP first. */
esp_gsp_err_t app_signal_destroy(app_signal_handle_t *handle);

#ifdef __cplusplus
}
#endif
