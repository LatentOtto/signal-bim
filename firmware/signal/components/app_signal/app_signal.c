// SPDX-License-Identifier: Apache-2.0

#include "app_signal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bundle_gsp.h"

#define APP_SIGNAL_POLL_MS 100
/* About 18 bold 36 px glyphs fit the 420 px line; labels ellipsize as a backstop. */
#define LINE_CHARS 18
/* About 22 bold 32 px glyphs fit a caption line. */
#define CAPTION_CHARS 22
#define LINE_MAX (APP_SIGNAL_CAPTION_MAX)
#define DETAIL_MAX (APP_SIGNAL_SIGN_MAX + 16)

#define COLOR_HIGH 0x1E8E3E
#define COLOR_MEDIUM 0xFFC400
#define COLOR_LOW 0xD32F2F
#define COLOR_IDLE 0x2B2B2B

static const char CONNECTING_TEXT[] = "Connecting\xE2\x80\xA6";

typedef enum {
    SHOWN_NONE = 0,
    SHOWN_CONNECTING,
    SHOWN_READING,
} shown_t;

/* Owned only by the render task after create(); the fetch callback supplies data. */
struct app_signal {
    esp_gsp_handle_t ui;
    app_signal_fetch_fn fetch;
    void *fetch_ctx;
    void *timer;
    shown_t shown;
    uint32_t shown_seq;
    char shown_caption[APP_SIGNAL_CAPTION_MAX];
    app_signal_reading_t reading;   /* Instance buffer: keeps the render stack small. */
    char line1[LINE_MAX];
    char line2[LINE_MAX];
    char detail[DETAIL_MAX];
    char cap1[LINE_MAX];
    char cap2[LINE_MAX];
};

typedef esp_gsp_err_t (*set_text_fn)(esp_gsp_handle_t, const char *);

app_signal_level_t app_signal_level_from_string(const char *level)
{
    if (!level) {
        return APP_SIGNAL_LEVEL_IDLE;
    }
    if (strcmp(level, "high") == 0) {
        return APP_SIGNAL_LEVEL_HIGH;
    }
    if (strcmp(level, "medium") == 0) {
        return APP_SIGNAL_LEVEL_MEDIUM;
    }
    if (strcmp(level, "low") == 0) {
        return APP_SIGNAL_LEVEL_LOW;
    }
    return APP_SIGNAL_LEVEL_IDLE;
}

static uint32_t level_color(app_signal_level_t level)
{
    switch (level) {
    case APP_SIGNAL_LEVEL_HIGH:
        return COLOR_HIGH;
    case APP_SIGNAL_LEVEL_MEDIUM:
        return COLOR_MEDIUM;
    case APP_SIGNAL_LEVEL_LOW:
        return COLOR_LOW;
    default:
        return COLOR_IDLE;
    }
}

/* Split text into at most two lines of about max_chars at a space; overflow
 * stays on line 2 and the label ellipsizes it. Single-line text goes to line 2
 * when bottom is set (phrase sits above the detail row), else to line 1. */
static void wrap_text(const char *text, size_t max_chars, bool bottom, char *line1, char *line2)
{
    line1[0] = '\0';
    line2[0] = '\0';
    const size_t len = strlen(text);
    if (len <= max_chars) {
        snprintf(bottom ? line2 : line1, LINE_MAX, "%s", text);
        return;
    }
    size_t cut = 0;
    for (size_t i = 0; i <= max_chars && i < len; ++i) {
        if (text[i] == ' ') {
            cut = i;
        }
    }
    size_t rest = cut + 1;
    if (cut == 0) {
        /* No space: hard split, never inside a UTF-8 sequence. */
        cut = max_chars;
        while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80) {
            --cut;
        }
        rest = cut;
    }
    snprintf(line1, LINE_MAX, "%.*s", (int)cut, text);
    snprintf(line2, LINE_MAX, "%s", text + rest);
}

static esp_gsp_err_t show(struct app_signal *s, uint32_t color, const char *l1,
                          const char *l2, const char *detail, const char *c1, const char *c2)
{
    const bool dark = color == COLOR_MEDIUM;   /* Dark text only on yellow. */
    const set_text_fn setters[] = {
        dark ? gsp_signal_dark_line1_set_text : gsp_signal_light_line1_set_text,
        dark ? gsp_signal_dark_line2_set_text : gsp_signal_light_line2_set_text,
        dark ? gsp_signal_dark_detail_set_text : gsp_signal_light_detail_set_text,
        dark ? gsp_signal_dark_cap1_set_text : gsp_signal_light_cap1_set_text,
        dark ? gsp_signal_dark_cap2_set_text : gsp_signal_light_cap2_set_text,
    };
    const char *texts[] = {l1, l2, detail, c1, c2};
    esp_gsp_err_t err = gsp_signal_bg_set_color_rgb888(s->ui, color);
    for (size_t i = 0; err == ESP_GSP_OK && i < sizeof(texts) / sizeof(texts[0]); ++i) {
        err = setters[i](s->ui, texts[i]);
    }
    if (err == ESP_GSP_OK) {
        err = gsp_signal_light_text_set_visible(s->ui, !dark);
    }
    if (err == ESP_GSP_OK) {
        err = gsp_signal_dark_text_set_visible(s->ui, dark);
    }
    return err;
}

static void render_reading(struct app_signal *s)
{
    const app_signal_reading_t *r = &s->reading;
    float conf = r->conf < 0.0f ? 0.0f : (r->conf > 1.0f ? 1.0f : r->conf);
    snprintf(s->detail, sizeof(s->detail), "%s \xC2\xB7 %d%%", r->sign,
             (int)(conf * 100.0f + 0.5f));
    wrap_text(r->phrase, LINE_CHARS, true, s->line1, s->line2);
    wrap_text(r->caption, CAPTION_CHARS, false, s->cap1, s->cap2);
    if (show(s, level_color(r->level), s->line1, s->line2, s->detail, s->cap1, s->cap2) ==
            ESP_GSP_OK) {
        s->shown = SHOWN_READING;
        s->shown_seq = r->seq;
        snprintf(s->shown_caption, sizeof(s->shown_caption), "%s", r->caption);
    }
}

static esp_gsp_err_t show_connecting(struct app_signal *s)
{
    return show(s, COLOR_IDLE, "", CONNECTING_TEXT, "", "", "");
}

static void poll_tick(esp_gsp_handle_t ui, void *ctx)
{
    (void)ui;
    struct app_signal *s = ctx;
    const bool ok = s->fetch(s->fetch_ctx, &s->reading) && s->reading.online;
    if (!ok) {
        if (s->shown != SHOWN_CONNECTING && show_connecting(s) == ESP_GSP_OK) {
            s->shown = SHOWN_CONNECTING;
        }
        return;
    }
    if (s->shown != SHOWN_READING || s->reading.seq != s->shown_seq ||
            strcmp(s->reading.caption, s->shown_caption) != 0) {
        render_reading(s);
    }
}

esp_gsp_err_t app_signal_create(esp_gsp_handle_t ui, app_signal_fetch_fn fetch,
                                void *fetch_ctx, app_signal_handle_t *out_handle)
{
    if (!out_handle) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    *out_handle = NULL;
    if (!ui || !fetch) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    struct app_signal *s = calloc(1, sizeof(*s));
    if (!s) {
        return ESP_GSP_ERR_NO_MEM;
    }
    s->ui = ui;
    s->fetch = fetch;
    s->fetch_ctx = fetch_ctx;
    esp_gsp_err_t err = show_connecting(s);
    if (err == ESP_GSP_OK) {
        s->shown = SHOWN_CONNECTING;
        /* Publish only a fully initialized context; ticks may start now. */
        s->timer = esp_gsp_timer_create(ui, APP_SIGNAL_POLL_MS, poll_tick, s);
        if (!s->timer) {
            err = ESP_GSP_ERR_NO_MEM;
        }
    }
    if (err != ESP_GSP_OK) {
        free(s);
        return err;
    }
    *out_handle = s;
    return ESP_GSP_OK;
}

esp_gsp_err_t app_signal_destroy(app_signal_handle_t *handle)
{
    if (!handle) {
        return ESP_GSP_ERR_INVALID_ARG;
    }
    struct app_signal *s = *handle;
    if (!s) {
        return ESP_GSP_OK;
    }
    if (s->timer) {
        const esp_gsp_err_t err = esp_gsp_timer_delete(s->ui, s->timer);
        if (err != ESP_GSP_OK) {
            return err;
        }
    }
    free(s);
    *handle = NULL;
    return ESP_GSP_OK;
}
