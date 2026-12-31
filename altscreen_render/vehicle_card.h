/* Vehicle data card composited over decoded CarPlay map frames.
 * Ported from luka-dev/mib2q-carplay-rgi PR #198 and extended with:
 * - position 4: filled inside the Q5 MU1329 right-side KDK popup frame (1091,84 210x153)
 * - optional /tmp/carplay_vehicle_card_rect ("x y w h") live geometry override
 * - up to 4 rows and CARD_OIL_LEVEL (9) verified on P5092/MU1329.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef ALTSCREEN_VEHICLE_CARD_H
#define ALTSCREEN_VEHICLE_CARD_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vehicle_card_font.h"

#define VEHICLE_CARD_PATH "/tmp/carplay_vehicle_card"
#define YANDEX_LIMIT_CARD_PATH "/tmp/carplay_yandex_limit_card"
#define VEHICLE_CARD_RECT_PATH "/tmp/carplay_vehicle_card_rect"
#define VEHICLE_CARD_RECT_SMALL_PATH "/tmp/carplay_vehicle_card_rect_small"
#define VEHICLE_CARD_GBX_TEST_PATH "/tmp/carplay_gbx_test"
#define VEHICLE_CARD_ROW_H 26
#define VEHICLE_CARD_PADDING 6
#define VEHICLE_CARD_INSET 10
#define VEHICLE_CARD_LABEL_GAP 8
#define VEHICLE_CARD_RADIUS 10
#define VEHICLE_CARD_ALPHA 238
#define VEHICLE_CARD_MAX_CONSUMPTION_TENTHS 9999
#define VEHICLE_CARD_UNAVAILABLE (-9999999)
#define VEHICLE_CARD_BOTTOM 378
#define VEHICLE_CARD_MAX_ROWS 4
#define YANDEX_LIMIT_BADGE_SIZE 56
#define YANDEX_LIMIT_RISE 27

/* Default KDK popup rectangle on the 1440x540 video canvas (videoDst=(0,26), popup=(1091,110) 210x153). */
#define VEHICLE_CARD_KDK_X 1091
#define VEHICLE_CARD_KDK_Y 84
#define VEHICLE_CARD_KDK_W 210
#define VEHICLE_CARD_KDK_H 153
#define VEHICLE_CARD_KDK_HEADER_PAD 22

/* Small VIEW (big dials) in-tube KDK hole inside the right speedometer below the native maneuver header. */
#define VEHICLE_CARD_KDK_SMALL_X 1091
#define VEHICLE_CARD_KDK_SMALL_Y 175
#define VEHICLE_CARD_KDK_SMALL_W 210
#define VEHICLE_CARD_KDK_SMALL_H 118
#define VEHICLE_CARD_KDK_SMALL_HEADER_PAD 4

enum {
    CARD_OFF = 0,
    CARD_GEAR = 1,
    CARD_TRIP = 5,
    CARD_ODOMETER = 6,
    CARD_RANGE = 7,
    CARD_SPEED = 8,
    CARD_FUEL = 9,
    CARD_LONG_CONSUMPTION = 10,
    CARD_SHORT_CONSUMPTION = 11,
    CARD_OIL_LEVEL = 12,
    CARD_ETA_LEFT = 13,
    CARD_YANDEX_LIMIT = 14
};

typedef struct {
    long long timestamp_ms;
    int position;
    int decimal_comma;
    int gbx_alert; /* 0=normal/hidden, 1=cold (<50C), 2=hot (>110C) */
    int gbx_temp_c; /* actual gearbox oil temperature in C or VEHICLE_CARD_UNAVAILABLE */
    int count;
    int fields[VEHICLE_CARD_MAX_ROWS];
    int units[VEHICLE_CARD_MAX_ROWS];
    int values[VEHICLE_CARD_MAX_ROWS];
} vehicle_card_t;

typedef struct {
    const char *label;
    const char *unit;
    char value[24];
    int value_width;
    int unit_width;
    int unit_gap;
    int readout_width;
    int fuel_icon;
} vehicle_card_row_t;

typedef struct {
    int x, y;
    int width, height;
    int header_pad;
    int sharp;
    int gbx_alert;
    int gbx_temp_c;
    int count;
    int yandex_limit;
    vehicle_card_row_t rows[VEHICLE_CARD_MAX_ROWS];
} vehicle_card_layout_t;

static inline FILE *vehicle_card_open(void) {
    FILE *file = fopen(VEHICLE_CARD_PATH, "r");
    return file ? file : fopen(YANDEX_LIMIT_CARD_PATH, "r");
}

static int vehicle_card_fresh(const vehicle_card_t *card, long long now_ms) {
    return card->timestamp_ms >= 0 && card->timestamp_ms <= now_ms && now_ms - card->timestamp_ms <= 5000;
}

static int vehicle_card_valid_field(int field, int unit, int value) {
    int missing = value == VEHICLE_CARD_UNAVAILABLE;
    switch (field) {
        case CARD_GEAR:
            return unit == 0 && (missing || (value >= 1 && value <= 4));
        case CARD_TRIP:
        case CARD_ODOMETER:
        case CARD_RANGE:
            return (unit == 0 || unit == 1) && (missing || (value >= 0 && value <= 9999999));
        case CARD_SPEED:
            return (unit == 0 || unit == 1) && (missing || (value >= 0 && value <= 999));
        case CARD_YANDEX_LIMIT:
            return unit == 0 && value >= 1 && value <= 199;
        case CARD_LONG_CONSUMPTION:
        case CARD_SHORT_CONSUMPTION:
            return unit >= 0 && unit <= 2 && (missing || (value >= 0 && value <= VEHICLE_CARD_MAX_CONSUMPTION_TENTHS));
        case CARD_FUEL:
            return (unit == 0 || unit == 1) && (missing || (value >= -1001 && value <= 999 && value != -1));
        case CARD_OIL_LEVEL:
            return unit == 0 && (missing || (value >= 0 && value <= 8));
        case CARD_ETA_LEFT:
            return unit >= -1 && unit <= 1439 && (missing || (value >= 0 && value <= 2359));
        default:
            return 0;
    }
}

/* Format:
 *   5 <ts_ms> <pos> <flags> <f0> <u0> <v0> <f1> <u1> <v1> <f2> <u2> <v2> <f3> <u3> <v3>\n
 * pos: 0=off, 1=bottom-left, 2=bottom-center, 3=bottom-right, 4=inside KDK popup frame
 * flags: bit 1 = decimal comma
 */
static int vehicle_card_read(FILE *file, long long now_ms, vehicle_card_t *out) {
    char line[192];
    vehicle_card_t card;
    int flags = 0;
    memset(&card, 0, sizeof(card));
    if (!fgets(line, sizeof(line), file) || !strchr(line, '\n')) return 0;
    int n = sscanf(line, "5 %lld %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d", &card.timestamp_ms, &card.position,
                   &flags, &card.fields[0], &card.units[0], &card.values[0], &card.fields[1], &card.units[1],
                   &card.values[1], &card.fields[2], &card.units[2], &card.values[2], &card.fields[3], &card.units[3],
                   &card.values[3], &card.gbx_temp_c);
    if (n < 15 || !vehicle_card_fresh(&card, now_ms) || card.position < 1 || card.position > 5) return 0;
    if (n < 16) card.gbx_temp_c = VEHICLE_CARD_UNAVAILABLE;
    card.decimal_comma = (flags >> 1) & 1;
    card.gbx_alert = (flags >> 2) & 3;
    /* Optional live preview override (/tmp/carplay_gbx_test: "cold", "hot", or "cycle"). */
    FILE *gt = fopen(VEHICLE_CARD_GBX_TEST_PATH, "r");
    if (gt) {
        char mode[16];
        mode[0] = '\0';
        if (fgets(mode, sizeof(mode), gt)) {
            if (strncmp(mode, "cold", 4) == 0) {
                card.gbx_alert = 1;
                card.gbx_temp_c = 38;
            } else if (strncmp(mode, "hot", 3) == 0) {
                card.gbx_alert = 2;
                card.gbx_temp_c = 114;
            } else if (strncmp(mode, "cycle", 5) == 0) {
                if ((now_ms / 2000LL) & 1) {
                    card.gbx_alert = 2;
                    card.gbx_temp_c = 114;
                } else {
                    card.gbx_alert = 1;
                    card.gbx_temp_c = 38;
                }
            }
        }
        fclose(gt);
    }
    card.count = 0;
    for (int i = 0; i < VEHICLE_CARD_MAX_ROWS; i++) {
        if (!vehicle_card_valid_field(card.fields[i], card.units[i], card.values[i]) ||
            (card.fields[i] == CARD_YANDEX_LIMIT && (i != 0 || card.position != 2))) {
            card.fields[i] = CARD_OFF;
            card.units[i] = 0;
            card.values[i] = 0;
        } else {
            card.count++;
        }
    }
    if (card.count == 0 || (card.fields[0] == CARD_YANDEX_LIMIT && card.count != 1)) return 0;
    *out = card;
    return 1;
}

static void vehicle_card_read_rect(int position, int *x, int *y, int *w, int *h) {
    const char *path = position == 5 ? VEHICLE_CARD_RECT_SMALL_PATH : VEHICLE_CARD_RECT_PATH;
    if (position == 5) {
        *x = VEHICLE_CARD_KDK_SMALL_X;
        *y = VEHICLE_CARD_KDK_SMALL_Y;
        *w = VEHICLE_CARD_KDK_SMALL_W;
        *h = VEHICLE_CARD_KDK_SMALL_H;
    } else {
        *x = VEHICLE_CARD_KDK_X;
        *y = VEHICLE_CARD_KDK_Y;
        *w = VEHICLE_CARD_KDK_W;
        *h = VEHICLE_CARD_KDK_H;
    }
    FILE *f = fopen(path, "r");
    if (!f) return;
    int ox, oy, ow, oh;
    if (fscanf(f, "%d %d %d %d", &ox, &oy, &ow, &oh) == 4 && ox >= 0 && oy >= 0 && ow >= 80 && ow <= 600 && oh >= 40 &&
        oh <= 400) {
        *x = ox;
        *y = oy;
        *w = ow;
        *h = oh;
    }
    fclose(f);
}

static int vehicle_card_next_cp(const char **p) {
    unsigned char c = (unsigned char)**p;
    if (c == 0) return 0;
    (*p)++;
    if (c < 0x80) return (int)c;
    if ((c & 0xE0) == 0xC0 && (**p & 0xC0) == 0x80) {
        unsigned char c2 = (unsigned char)**p;
        (*p)++;
        return ((c & 0x1F) << 6) | (c2 & 0x3F);
    }
    return '?';
}

static int vehicle_card_glyph_index(int cp) {
    for (int i = 0; i < VEHICLE_FONT_GLYPH_COUNT; i++) {
        if (vehicle_font_codepoints[i] == (unsigned short)cp) return i;
    }
    return -1;
}

static int vehicle_card_text_width(const char *text, int font) {
    int width = 0;
    int cp;
    while ((cp = vehicle_card_next_cp(&text)) != 0) {
        int index = vehicle_card_glyph_index(cp);
        if (index >= 0) width += vehicle_font_glyphs[font][index].advance;
    }
    return width;
}

static void vehicle_card_mask(unsigned char *pixels, const vehicle_card_layout_t *layout, int x, int y, int width,
                              int rows, const unsigned char *mask, int shade) {
    for (int row = 0; row < rows; row++) {
        if (y + row < 0 || y + row >= layout->height) continue;
        for (int col = 0; col < width; col++) {
            if (x + col < 0 || x + col >= layout->width) continue;
            int n = row * width + col;
            int alpha = n % 2 == 0 ? mask[n / 2] >> 4 : mask[n / 2] & 15;
            unsigned char *pixel = pixels + 4 * ((y + row) * layout->width + x + col);
            for (int k = 0; k < 3; k++)
                pixel[k] = (unsigned char)((shade * alpha + pixel[k] * (15 - alpha) + 7) / 15);
            pixel[3] = (unsigned char)(17 * alpha + (pixel[3] * (15 - alpha) + 7) / 15);
        }
    }
}

static void vehicle_card_text(unsigned char *pixels, const vehicle_card_layout_t *layout, int x, int baseline,
                              const char *text, int font, int shade) {
    int cp;
    while ((cp = vehicle_card_next_cp(&text)) != 0) {
        int index = vehicle_card_glyph_index(cp);
        if (index < 0) continue;
        vehicle_card_mask(pixels, layout, x + vehicle_font_glyphs[font][index].left,
                          baseline + vehicle_font_glyphs[font][index].top, vehicle_font_glyphs[font][index].width,
                          vehicle_font_glyphs[font][index].height,
                          vehicle_font_mask + vehicle_font_glyphs[font][index].offset, shade);
        x += vehicle_font_glyphs[font][index].advance;
    }
}

static int vehicle_card_coverage(int x, int y, int width, int height, int rounded) {
    if (!rounded) return 4;
    int dx = x < width / 2 ? x : width - 1 - x;
    int dy = y < height / 2 ? y : height - 1 - y;
    if (dx >= VEHICLE_CARD_RADIUS || dy >= VEHICLE_CARD_RADIUS) return 4;
    int radius = 4 * VEHICLE_CARD_RADIUS;
    int covered = 0;
    for (int i = 1; i <= 3; i += 2) {
        for (int j = 1; j <= 3; j += 2) {
            int a = radius - (4 * dx + i);
            int b = radius - (4 * dy + j);
            covered += a * a + b * b <= radius * radius;
        }
    }
    return covered;
}

static const char *vehicle_card_format(int field, int unit, int value, int decimal_comma, char *out, size_t size) {
    char dec = decimal_comma ? ',' : '.';
    int missing = value == VEHICLE_CARD_UNAVAILABLE;
    if (missing) snprintf(out, size, "--");
    switch (field) {
        case CARD_GEAR:
            if (!missing) snprintf(out, size, "%c", " DRNP"[value]);
            return "";
        case CARD_TRIP:
            if (!missing) {
                if (value < 100000)
                    snprintf(out, size, "%d%c%d", value / 10, dec, value % 10);
                else
                    snprintf(out, size, "%d", value / 10);
            }
            return unit == 1 ? "mi" : "\xd0\xba\xd0\xbc";
        case CARD_ODOMETER:
        case CARD_RANGE:
            if (!missing) snprintf(out, size, "%d", value);
            return unit == 1 ? "mi" : "\xd0\xba\xd0\xbc";
        case CARD_SPEED:
            if (!missing) snprintf(out, size, "%d", value);
            return unit == 1 ? "mph" : "\xd0\xba\xd0\xbc/\xd1\x87";
        case CARD_FUEL: {
            const char *prefix = value < 0 ? "~" : "";
            int mag = value < 0 ? -value - 2 : value;
            if (unit == 1) {
                if (!missing) snprintf(out, size, "%s%d%c%d", prefix, mag / 10, dec, mag % 10);
                return "gal";
            }
            if (!missing) snprintf(out, size, "%s%d", prefix, mag);
            return "\xd0\xbb";
        }
        case CARD_LONG_CONSUMPTION:
        case CARD_SHORT_CONSUMPTION:
            if (!missing) snprintf(out, size, "%d%c%d", value / 10, dec, value % 10);
            switch (unit) {
                case 1:
                    return "\xd0\xba\xd0\xbc/\xd0\xbb";
                case 2:
                    return "mpg";
                default:
                    return "\xd0\xbb/100";
            }
        case CARD_OIL_LEVEL:
            if (!missing) snprintf(out, size, "%d/8", value);
            return "";
        case CARD_ETA_LEFT: {
            static char rem_buf[20];
            if (!missing) {
                snprintf(out, size, "%02d:%02d", (value / 100) % 24, value % 100);
            }
            if (unit >= 0) {
                if (unit >= 60)
                    snprintf(rem_buf, sizeof(rem_buf), "%d\xd1\x87%02d", unit / 60, unit % 60);
                else
                    snprintf(rem_buf, sizeof(rem_buf), "%d\xd0\xbc", unit);
                return rem_buf;
            }
            return "";
        }
        default:
            out[0] = '\0';
            return "";
    }
}

static vehicle_card_layout_t vehicle_card_layout(const vehicle_card_t *card, int surface_w) {
    static const char *const labels[CARD_ETA_LEFT + 1] = {
        NULL, NULL, NULL, NULL, NULL, "TRIP", "ODO", "RNG", NULL, NULL, "AVG2", "AVG", "OIL", "ETA"
    };
    vehicle_card_layout_t layout;
    int content_width = 0;
    memset(&layout, 0, sizeof(layout));
    if (card->count == 1 && card->position == 2 && card->fields[0] == CARD_YANDEX_LIMIT) {
        layout.width = YANDEX_LIMIT_BADGE_SIZE;
        layout.height = YANDEX_LIMIT_BADGE_SIZE;
        layout.x = surface_w * 3 / 4 - layout.width / 2 - 10;
        layout.y = VEHICLE_CARD_BOTTOM - YANDEX_LIMIT_RISE - layout.height;
        layout.yandex_limit = card->values[0];
        return layout;
    }
    for (int i = 0; i < VEHICLE_CARD_MAX_ROWS; i++) {
        int field = card->fields[i];
        if (field == CARD_OFF) continue;
        vehicle_card_row_t *row = &layout.rows[layout.count++];
        row->label = labels[field];
        row->unit = vehicle_card_format(field, card->units[i], card->values[i], card->decimal_comma, row->value,
                                        sizeof(row->value));
        row->value_width = vehicle_card_text_width(row->value, VEHICLE_FONT_VALUE);
        row->unit_width = vehicle_card_text_width(row->unit, VEHICLE_FONT_SMALL);
        row->unit_gap = *row->unit ? 4 : 0;
        row->fuel_icon = field == CARD_FUEL;
        row->readout_width = row->value_width + row->unit_gap + row->unit_width +
                             (row->fuel_icon ? VEHICLE_FUEL_ICON_SIZE + 4 : 0);
        int width = row->readout_width;
        if (row->label) width += vehicle_card_text_width(row->label, VEHICLE_FONT_SMALL) + VEHICLE_CARD_LABEL_GAP;
        if (width > content_width) content_width = width;
    }
    if (card->position == 4 || card->position == 5) {
        vehicle_card_read_rect(card->position, &layout.x, &layout.y, &layout.width, &layout.height);
        layout.header_pad = card->position == 5 ? VEHICLE_CARD_KDK_SMALL_HEADER_PAD : VEHICLE_CARD_KDK_HEADER_PAD;
        layout.sharp = 1;
        layout.gbx_alert = card->position == 4 ? card->gbx_alert : 0;
        layout.gbx_temp_c = card->gbx_temp_c;
    } else {
        layout.width = (content_width + 2 * VEHICLE_CARD_INSET + 3) & ~3;
        if (layout.width > surface_w - 40) layout.width = surface_w - 40;
        layout.height = 2 * VEHICLE_CARD_PADDING + layout.count * VEHICLE_CARD_ROW_H;
        layout.header_pad = VEHICLE_CARD_PADDING;
        if (card->position == 1)
            layout.x = 72;
        else if (card->position == 3)
            layout.x = surface_w - layout.width - 72;
        else
            layout.x = (surface_w - layout.width) / 2;
        layout.y = VEHICLE_CARD_BOTTOM - layout.height;
    }
    return layout;
}

static void vehicle_card_color_pixel(unsigned char *pixels, const vehicle_card_layout_t *layout, int x, int y, int r,
                                     int g, int b, int a) {
    if (x < 0 || x >= layout->width || y < 0 || y >= layout->height) return;
    unsigned char *px = pixels + 4 * (y * layout->width + x);
    int inv = 255 - a;
    px[0] = (unsigned char)((r * a + px[0] * inv + 127) / 255);
    px[1] = (unsigned char)((g * a + px[1] * inv + 127) / 255);
    px[2] = (unsigned char)((b * a + px[2] * inv + 127) / 255);
    px[3] = (unsigned char)(a + (px[3] * inv + 127) / 255);
}

static void vehicle_card_draw_gbx_badge(unsigned char *pixels, const vehicle_card_layout_t *layout) {
    if (layout->gbx_alert != 1 && layout->gbx_alert != 2) return;
    int cold = layout->gbx_alert == 1;
    int r = cold ? 82 : 255;
    int g = cold ? 182 : 96;
    int b = cold ? 255 : 54;
    int cy = layout->header_pad / 2;
    int right_x = layout->width - VEHICLE_CARD_INSET;
    if (layout->gbx_temp_c != VEHICLE_CARD_UNAVAILABLE) {
        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%d\xc2\xb0" "C", layout->gbx_temp_c);
        int tw = vehicle_card_text_width(tbuf, VEHICLE_FONT_SMALL);
        vehicle_card_text(pixels, layout, right_x - tw, cy + 5, tbuf, VEHICLE_FONT_SMALL, 238);
        right_x -= tw + 6;
    }
    /* Crisp 15x15 snowflake (cold) or warning triangle (hot), no text label. */
    int cx = right_x - 8;
    if (cold) {
        for (int i = -7; i <= 7; i++) {
            vehicle_card_color_pixel(pixels, layout, cx + i, cy, r, g, b, 250);
            vehicle_card_color_pixel(pixels, layout, cx, cy + i, r, g, b, 250);
            if (i >= -5 && i <= 5) {
                vehicle_card_color_pixel(pixels, layout, cx + i, cy + i, r, g, b, 230);
                vehicle_card_color_pixel(pixels, layout, cx + i, cy - i, r, g, b, 230);
            }
        }
        /* Thickened centre & cardinal tips for easy glance reading. */
        vehicle_card_color_pixel(pixels, layout, cx - 1, cy, r, g, b, 240);
        vehicle_card_color_pixel(pixels, layout, cx + 1, cy, r, g, b, 240);
        vehicle_card_color_pixel(pixels, layout, cx, cy - 1, r, g, b, 240);
        vehicle_card_color_pixel(pixels, layout, cx, cy + 1, r, g, b, 240);
        for (int k = -1; k <= 1; k += 2) {
            vehicle_card_color_pixel(pixels, layout, cx + k, cy - 6, r, g, b, 230);
            vehicle_card_color_pixel(pixels, layout, cx + k, cy + 6, r, g, b, 230);
            vehicle_card_color_pixel(pixels, layout, cx - 6, cy + k, r, g, b, 230);
            vehicle_card_color_pixel(pixels, layout, cx + 6, cy + k, r, g, b, 230);
            vehicle_card_color_pixel(pixels, layout, cx + 2 * k, cy - 5, r, g, b, 210);
            vehicle_card_color_pixel(pixels, layout, cx + 2 * k, cy + 5, r, g, b, 210);
            vehicle_card_color_pixel(pixels, layout, cx - 5, cy + 2 * k, r, g, b, 210);
            vehicle_card_color_pixel(pixels, layout, cx + 5, cy + 2 * k, r, g, b, 210);
        }
    } else {
        for (int dy = -7; dy <= 7; dy++) {
            int half = (dy + 7) * 8 / 14;
            for (int dx = -half; dx <= half; dx++) {
                int cut = (dx == 0 && ((dy >= -3 && dy <= 1) || dy == 4));
                if (!cut) vehicle_card_color_pixel(pixels, layout, cx + dx, cy + dy, r, g, b, 250);
            }
        }
    }
}

static void vehicle_card_raster(unsigned char *pixels, const vehicle_card_layout_t *layout) {
    int width = layout->width;
    int height = layout->height;
    if (layout->yandex_limit > 0) {
        int radius = width - 2;
        int inner = radius - 14;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                int dx = 2 * x + 1 - width;
                int dy = 2 * y + 1 - height;
                int distance = dx * dx + dy * dy;
                if (distance <= inner * inner)
                    vehicle_card_color_pixel(pixels, layout, x, y, 255, 255, 255, 255);
                else if (distance <= radius * radius)
                    vehicle_card_color_pixel(pixels, layout, x, y, 235, 49, 34, 255);
            }
        }
        char limit[16];
        snprintf(limit, sizeof(limit), "%d", layout->yandex_limit);
        int x = (width - vehicle_card_text_width(limit, VEHICLE_FONT_VALUE)) / 2;
        vehicle_card_text(pixels, layout, x, height / 2 + 8, limit, VEHICLE_FONT_VALUE, 0);
        return;
    }
    int body_top = layout->header_pad;
    int body_h = height - body_top - (layout->sharp ? 4 : VEHICLE_CARD_PADDING);
    int slot_h = layout->count > 0 ? body_h / layout->count : body_h;
    int rounded = !layout->sharp;
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            int alpha = (VEHICLE_CARD_ALPHA * vehicle_card_coverage(x, y, width, height, rounded) + 2) / 4;
            int divider = 0;
            if (layout->count > 1 && x >= VEHICLE_CARD_INSET && x < width - VEHICLE_CARD_INSET) {
                for (int r = 1; r < layout->count; r++) {
                    if (y == body_top + r * slot_h) {
                        divider = 1;
                        break;
                    }
                }
            }
            unsigned char *pixel = pixels + 4 * (y * width + x);
            pixel[0] = (unsigned char)((divider ? 74 : 34) * alpha / 255);
            pixel[1] = (unsigned char)((divider ? 74 : 34) * alpha / 255);
            pixel[2] = (unsigned char)((divider ? 74 : 34) * alpha / 255);
            pixel[3] = (unsigned char)alpha;
        }
    }
    for (int i = 0; i < layout->count; i++) {
        const vehicle_card_row_t *row = &layout->rows[i];
        int slot_top = body_top + i * slot_h;
        int baseline = slot_top + (slot_h + 14) / 2;
        int x = (width - row->readout_width) / 2;
        if (row->label) {
            vehicle_card_text(pixels, layout, VEHICLE_CARD_INSET, baseline, row->label, VEHICLE_FONT_SMALL, 210);
            x = width - VEHICLE_CARD_INSET - row->readout_width;
        }
        vehicle_card_text(pixels, layout, x, baseline, row->value, VEHICLE_FONT_VALUE, 249);
        x += row->value_width + row->unit_gap;
        vehicle_card_text(pixels, layout, x, baseline, row->unit, VEHICLE_FONT_SMALL, 232);
        if (row->fuel_icon) {
            vehicle_card_mask(pixels, layout, x + row->unit_width + 4, baseline - 16, VEHICLE_FUEL_ICON_SIZE,
                              VEHICLE_FUEL_ICON_SIZE, vehicle_fuel_icon, 249);
        }
    }
    if (layout->header_pad >= VEHICLE_CARD_KDK_HEADER_PAD) vehicle_card_draw_gbx_badge(pixels, layout);
}

#endif
