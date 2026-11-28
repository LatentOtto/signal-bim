// SPDX-License-Identifier: Apache-2.0
/* Mosaico mic -> UDP -> laptop bridge, and laptop bridge -> UDP -> speaker.
 * Single instance. Tasks: mic (owns mic buffers, sends), rx (owns rx buffer,
 * fills the ring), play (owns play buffers, drains the ring to the speaker).
 * last_rx_us is the only cross-task scalar (atomic 64-bit read is not
 * guaranteed on RV32, so it is guarded by a spinlock). */
#include "app_audio.h"

#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "bsp/esp_mosaico.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"

#define CODEC_CHANNELS 2                       /* BSP default slot layout. */
#define FRAME_SAMPLES (APP_AUDIO_FRAME_BYTES / 2)
#define STEREO_FRAME_BYTES (APP_AUDIO_FRAME_BYTES * CODEC_CHANNELS)
#define MIC_GAIN_DB 30.0f
#define SPEAKER_VOLUME 70
#define RING_BYTES (APP_AUDIO_FRAME_BYTES * 40)     /* 800 ms */
#define PREBUFFER_BYTES (APP_AUDIO_FRAME_BYTES * 5) /* 100 ms jitter cushion */
#define MIC_GATE_US (300 * 1000)  /* Mute uplink while (and shortly after) the agent talks. */
#define RX_MAX_BYTES 1400
#define STATS_PERIOD_US (5 * 1000 * 1000)
#define TASK_STACK 4096

static const char *TAG = "app_audio";

static struct {
    bool started;
    int sock;
    struct sockaddr_in peer;
    esp_codec_dev_handle_t mic;
    esp_codec_dev_handle_t spk;
    RingbufHandle_t ring;
    portMUX_TYPE lock;
    int64_t last_rx_us;            /* Guarded by lock. */
    uint32_t tx_frames, gated_frames, rx_frames, dropped, underruns;  /* Stats only. */
    int16_t mic_stereo[FRAME_SAMPLES * CODEC_CHANNELS];
    int16_t mic_mono[FRAME_SAMPLES];
    uint8_t rx_buf[RX_MAX_BYTES];
    int16_t play_stereo[FRAME_SAMPLES * CODEC_CHANNELS];
} au = {.sock = -1, .lock = portMUX_INITIALIZER_UNLOCKED};

static int64_t last_rx(void)
{
    portENTER_CRITICAL(&au.lock);
    const int64_t t = au.last_rx_us;
    portEXIT_CRITICAL(&au.lock);
    return t;
}

static void mic_task(void *arg)
{
    (void)arg;
    int64_t next_stats = esp_timer_get_time() + STATS_PERIOD_US;
    for (;;) {
        if (esp_codec_dev_read(au.mic, au.mic_stereo, STEREO_FRAME_BYTES) != ESP_CODEC_DEV_OK) {
            vTaskDelay(pdMS_TO_TICKS(APP_AUDIO_FRAME_MS));
            continue;
        }
        const int64_t now = esp_timer_get_time();
        if (now - last_rx() < MIC_GATE_US) {
            ++au.gated_frames;
        } else {
            for (int i = 0; i < FRAME_SAMPLES; ++i) {
                au.mic_mono[i] = (int16_t)(((int32_t)au.mic_stereo[2 * i] + au.mic_stereo[2 * i + 1]) / 2);
            }
            if (sendto(au.sock, au.mic_mono, APP_AUDIO_FRAME_BYTES, 0,
                       (const struct sockaddr *)&au.peer, sizeof(au.peer)) == APP_AUDIO_FRAME_BYTES) {
                ++au.tx_frames;
            }
        }
        if (now >= next_stats) {
            ESP_LOGI(TAG, "tx=%u gated=%u rx=%u dropped=%u underruns=%u",
                     (unsigned)au.tx_frames, (unsigned)au.gated_frames, (unsigned)au.rx_frames,
                     (unsigned)au.dropped, (unsigned)au.underruns);
            next_stats = now + STATS_PERIOD_US;
        }
    }
}

static void rx_task(void *arg)
{
    (void)arg;
    for (;;) {
        const int n = recvfrom(au.sock, au.rx_buf, sizeof(au.rx_buf), 0, NULL, NULL);
        if (n <= 0 || (n & 1)) {
            continue;
        }
        portENTER_CRITICAL(&au.lock);
        au.last_rx_us = esp_timer_get_time();
        portEXIT_CRITICAL(&au.lock);
        ++au.rx_frames;
        if (xRingbufferSend(au.ring, au.rx_buf, (size_t)n, 0) != pdTRUE) {
            ++au.dropped;
        }
    }
}

static void play_task(void *arg)
{
    (void)arg;
    bool buffering = true;
    for (;;) {
        size_t got = 0;
        const int16_t *mono = NULL;
        if (buffering) {
            UBaseType_t waiting = 0;
            vRingbufferGetInfo(au.ring, NULL, NULL, NULL, NULL, &waiting);
            buffering = waiting < PREBUFFER_BYTES;
        }
        if (!buffering) {
            mono = xRingbufferReceiveUpTo(au.ring, &got, pdMS_TO_TICKS(APP_AUDIO_FRAME_MS),
                                          APP_AUDIO_FRAME_BYTES);
            if (!mono) {
                buffering = true;
                ++au.underruns;
            }
        }
        const size_t samples = mono ? got / 2 : FRAME_SAMPLES;
        for (size_t i = 0; i < samples; ++i) {
            const int16_t v = mono ? mono[i] : 0;
            au.play_stereo[2 * i] = v;
            au.play_stereo[2 * i + 1] = v;
        }
        if (mono) {
            vRingbufferReturnItem(au.ring, (void *)mono);
        }
        /* Blocking write paces this loop at real time, silence included. */
        esp_codec_dev_write(au.spk, au.play_stereo, (int)(samples * 2 * CODEC_CHANNELS));
    }
}

static esp_err_t open_codecs(void)
{
    au.mic = bsp_audio_codec_microphone_init();
    au.spk = bsp_audio_codec_speaker_init();
    if (!au.mic || !au.spk) {
        return ESP_FAIL;
    }
    esp_codec_dev_sample_info_t fmt = {
        .sample_rate = APP_AUDIO_SAMPLE_RATE,
        .bits_per_sample = 16,
        .channel = CODEC_CHANNELS,
        .channel_mask = 0,
    };
    if (esp_codec_dev_open(au.mic, &fmt) != ESP_CODEC_DEV_OK ||
            esp_codec_dev_open(au.spk, &fmt) != ESP_CODEC_DEV_OK ||
            esp_codec_dev_set_in_gain(au.mic, MIC_GAIN_DB) != ESP_CODEC_DEV_OK ||
            esp_codec_dev_set_out_vol(au.spk, SPEAKER_VOLUME) != ESP_CODEC_DEV_OK) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t open_socket(const app_audio_config_t *config)
{
    au.sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (au.sock < 0) {
        return ESP_FAIL;
    }
    struct sockaddr_in local = {
        .sin_family = AF_INET,
        .sin_port = htons(config->local_port),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    au.peer = (struct sockaddr_in) {
        .sin_family = AF_INET,
        .sin_port = htons(config->peer_port),
    };
    if (inet_pton(AF_INET, config->peer_ip, &au.peer.sin_addr) != 1 ||
            bind(au.sock, (struct sockaddr *)&local, sizeof(local)) != 0) {
        close(au.sock);
        au.sock = -1;
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t app_audio_start(const app_audio_config_t *config)
{
    if (!config || !config->peer_ip) {
        return ESP_ERR_INVALID_ARG;
    }
    if (au.started) {
        return ESP_ERR_INVALID_STATE;
    }
    if (open_codecs() != ESP_OK) {
        ESP_LOGE(TAG, "Codec open failed");
        return ESP_FAIL;
    }
    au.ring = xRingbufferCreateWithCaps(RING_BYTES, RINGBUF_TYPE_BYTEBUF, MALLOC_CAP_SPIRAM);
    if (!au.ring) {
        return ESP_ERR_NO_MEM;
    }
    if (open_socket(config) != ESP_OK) {
        ESP_LOGE(TAG, "UDP socket setup failed");
        vRingbufferDeleteWithCaps(au.ring);
        au.ring = NULL;
        return ESP_FAIL;
    }
    /* Tasks are never deleted; a partial start leaves the service degraded but safe. */
    if (xTaskCreate(play_task, "audio_play", TASK_STACK, NULL, 6, NULL) != pdPASS ||
            xTaskCreate(rx_task, "audio_rx", TASK_STACK, NULL, 5, NULL) != pdPASS ||
            xTaskCreate(mic_task, "audio_mic", TASK_STACK, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Audio task creation failed");
        return ESP_ERR_NO_MEM;
    }
    au.started = true;
    ESP_LOGI(TAG, "Streaming mic to %s:%u, speaker on UDP %u (16 kHz mono)",
             config->peer_ip, config->peer_port, config->local_port);
    return ESP_OK;
}
