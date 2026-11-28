// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Wire format both ways: raw 16 kHz mono signed 16-bit little-endian PCM,
 * one 20 ms frame (640 bytes) per UDP datagram. */
#define APP_AUDIO_SAMPLE_RATE 16000
#define APP_AUDIO_FRAME_MS 20
#define APP_AUDIO_FRAME_BYTES (APP_AUDIO_SAMPLE_RATE / 1000 * APP_AUDIO_FRAME_MS * 2)

typedef struct {
    const char *peer_ip;   /**< Laptop bridge IPv4; borrowed, must outlive the service. */
    uint16_t peer_port;    /**< Laptop UDP port that receives mic frames. */
    uint16_t local_port;   /**< Device UDP port; the bridge sends speaker frames here. */
} app_audio_config_t;

/** Open mic + speaker and start the UDP streaming tasks. Call once from task
 * context after networking (esp_netif) is initialized. Lives until reboot. */
esp_err_t app_audio_start(const app_audio_config_t *config);

#ifdef __cplusplus
}
#endif
