// SPDX-License-Identifier: Apache-2.0
/* Desktop adapter: replays a scripted feed through the same controller the
 * device uses. Ticks arrive every 100 ms on the bridge's render loop. */
#include <stdio.h>
#include <string.h>
#include "app_signal.h"
#include "gsp_sim_bridge.h"

typedef struct {
    unsigned until_tick;   /* Step is active while tick < until_tick. */
    bool online;
    uint32_t seq;
    const char *sign;
    const char *phrase;
    float conf;
    const char *level;
} script_step_t;

/* Connecting, every level, a long phrase, an outage, then recovery. Loops. */
static const script_step_t SCRIPT[] = {
    {15, false, 0, "", "", 0.0f, "idle"},
    {35, true, 1, "HELLO", "Hello!", 0.88f, "high"},
    {55, true, 2, "HELP", "I need help, please.", 0.93f, "high"},
    {75, true, 3, "WATER", "Can I have some water?", 0.61f, "medium"},
    {95, true, 4, "PAIN", "It hurts here.", 0.34f, "low"},
    {115, true, 5, "", "", 0.0f, "idle"},
    {135, false, 5, "", "", 0.0f, "idle"},
    {155, true, 6, "THANKS", "Thank you very much for everything", 0.97f, "high"},
};
#define SCRIPT_TICKS 155

static struct {
    app_signal_handle_t controller;
    unsigned tick;
} backend;

static bool fake_fetch(void *ctx, app_signal_reading_t *out)
{
    (void)ctx;
    const unsigned t = backend.tick++ % SCRIPT_TICKS;
    const script_step_t *step = &SCRIPT[0];
    for (size_t i = 0; i < sizeof(SCRIPT) / sizeof(SCRIPT[0]); ++i) {
        if (t < SCRIPT[i].until_tick) {
            step = &SCRIPT[i];
            break;
        }
    }
    memset(out, 0, sizeof(*out));
    out->online = step->online;
    out->seq = step->seq;
    snprintf(out->sign, sizeof(out->sign), "%s", step->sign);
    snprintf(out->phrase, sizeof(out->phrase), "%s", step->phrase);
    out->conf = step->conf;
    out->level = app_signal_level_from_string(step->level);
    return true;
}

esp_gsp_err_t gsp_bridge_app_init(esp_gsp_handle_t ui)
{
    return app_signal_create(ui, fake_fetch, NULL, &backend.controller);
}

void gsp_bridge_app_deinit(esp_gsp_handle_t ui)
{
    (void)ui;
    fprintf(stderr, "signal_backend: ticks=%u\n", backend.tick);
    const esp_gsp_err_t err = app_signal_destroy(&backend.controller);
    if (err != ESP_GSP_OK) {
        fprintf(stderr, "signal_backend: cleanup failed (%d)\n", err);
    }
}
