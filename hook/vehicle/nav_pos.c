/*
 * Stock DSINavigation PosPosition receiver, verbose NMEA diagnostics, and opt-in
 * GGA/RMC coordinate override (/mnt/app/carplay_nav_gnss or /tmp/carplay_nav_gnss).
 */
#include "nav_pos.h"

#include "../framework/bus.h"
#include "../framework/bus_protocol.h"
#include "../framework/logging.h"

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

DEFINE_LOG_MODULE(NAVPOS);

#define NAV_POS_FRESH_MS      3000u
#define NAV_POS_CAN_FRESH_MS  1500u
#define NAV_POS_LOG_PERIOD_MS 2000u
#define NAV_POS_MARKER_MS     2000u

#define NAV_POS_MARKER_PERSIST "/mnt/app/carplay_nav_gnss"
#define NAV_POS_MARKER_TMP     "/tmp/carplay_nav_gnss"

/* ---------------- pure helpers ---------------- */

static uint16_t read_le16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool nav_pos_parse_cmd(const uint8_t* p, size_t len, nav_pos_t* out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!p || len < NAV_POS_CMD_LEN || p[0] != 1u) return false;
    out->flags = p[1];
    out->state = p[2];
    out->used_sats = p[3];
    out->lat_ticks = (int32_t)read_le32(p + 4);
    out->lon_ticks = (int32_t)read_le32(p + 8);
    out->height_m = (int32_t)read_le32(p + 12);
    out->heading_deg = read_le16(p + 16);
    out->speed_raw = read_le16(p + 18);
    out->hdop_x100 = read_le16(p + 20);
    out->reliability = read_le16(p + 22);
    out->java_ms = read_le32(p + 24);
    return true;
}

typedef struct {
    const char* ptr;
    size_t len;
} nmea_field_t;

static size_t split_nmea_fields(const char* in, size_t in_len, nmea_field_t* fields, size_t max_fields) {
    const char* star;
    const char* cur;
    const char* end;
    size_t count = 0;

    if (!in || in_len < 7 || in[0] != '$') return 0;
    star = (const char*)memchr(in, '*', in_len);
    end = star ? star : (in + in_len);
    cur = in + 1;
    while (count < max_fields) {
        const char* comma = (const char*)memchr(cur, ',', (size_t)(end - cur));
        fields[count].ptr = cur;
        if (!comma) {
            fields[count].len = (size_t)(end - cur);
            count++;
            break;
        }
        fields[count].len = (size_t)(comma - cur);
        count++;
        cur = comma + 1;
    }
    return count;
}

static size_t append_nmea_checksum(char* buf, size_t len, size_t max) {
    unsigned cs = 0;
    int r;
    if (!buf || len < 2 || buf[0] != '$' || len + 4 > max) return 0;
    for (size_t i = 1; i < len; ++i) cs ^= (unsigned char)buf[i];
    r = snprintf(buf + len, max - len, "*%02X", cs & 0xFFu);
    if (r != 3) return 0;
    return len + 3u;
}

/* Convert WGS84 ticks to NMEA ddmm.mmmm (lat) or dddmm.mmmm (lon), with rounding carry. */
static void format_nmea_coord(int32_t ticks, bool is_lon, char* out, size_t out_max, char* hemi) {
    double deg = (double)ticks / NAV_POS_TICKS_PER_DEGREE;
    double abs_deg;
    uint64_t total_min_1e4;
    unsigned deg_int, rem, min_int, min_frac;

    if (deg < 0.0) {
        *hemi = is_lon ? 'W' : 'S';
        abs_deg = -deg;
    } else {
        *hemi = is_lon ? 'E' : 'N';
        abs_deg = deg;
    }
    if (is_lon && abs_deg > 180.0) abs_deg = 180.0;
    if (!is_lon && abs_deg > 90.0) abs_deg = 90.0;

    total_min_1e4 = (uint64_t)(abs_deg * 600000.0 + 0.5);
    deg_int = (unsigned)(total_min_1e4 / 600000u);
    rem = (unsigned)(total_min_1e4 % 600000u);
    min_int = rem / 10000u;
    min_frac = rem % 10000u;

    snprintf(out, out_max, is_lon ? "%03u%02u.%04u" : "%02u%02u.%04u", deg_int, min_int, min_frac);
}

/* Car logs 018 & 020 verified PosPosition.getDirectionAngle() is counter-clockwise
 * (e.g. driving West 275 deg reports 87 deg). Convert to NMEA 0183 clockwise true course. */
static unsigned nav_pos_nmea_heading(uint16_t ccw_deg) {
    return (360u - (unsigned)(ccw_deg % 360u)) % 360u;
}

size_t nav_pos_rewrite_gga(const char* in, size_t in_len, const nav_pos_t* pos, char* out, size_t out_max) {
    nmea_field_t f[16];
    size_t nf;
    char lat_s[16], lon_s[16], ns = 'N', ew = 'E';
    unsigned sats;
    unsigned hdop_x100;
    int n;

    if (!in || !pos || !out || out_max < 96) return 0;
    nf = split_nmea_fields(in, in_len, f, 16);
    if (nf < 10 || f[0].len != 5 || memcmp(f[0].ptr + 2, "GGA", 3) != 0) return 0;

    format_nmea_coord(pos->lat_ticks, false, lat_s, sizeof(lat_s), &ns);
    format_nmea_coord(pos->lon_ticks, true, lon_s, sizeof(lon_s), &ew);

    sats = pos->used_sats >= 6u ? pos->used_sats : 8u;
    if (sats > 99u) sats = 99u;
    hdop_x100 = (pos->hdop_x100 >= 50u && pos->hdop_x100 <= 250u) ? pos->hdop_x100 : 90u;

    const char* geoid = (nf > 11 && f[11].len > 0 && f[11].len < 12) ? f[11].ptr : "0.0";
    size_t geoid_len = (nf > 11 && f[11].len > 0 && f[11].len < 12) ? f[11].len : 3u;

    n = snprintf(out, out_max, "$%.*s,%.*s,%s,%c,%s,%c,1,%02u,%u.%02u,%ld.0,M,%.*s,M,,", (int)f[0].len, f[0].ptr,
                 (int)f[1].len, f[1].ptr, lat_s, ns, lon_s, ew, sats, hdop_x100 / 100u, hdop_x100 % 100u,
                 (long)pos->height_m, (int)geoid_len, geoid);
    if (n <= 0 || (size_t)n >= out_max) return 0;
    return append_nmea_checksum(out, (size_t)n, out_max);
}

size_t nav_pos_rewrite_rmc(const char* in, size_t in_len, const nav_pos_t* pos, bool have_can_speed,
                           uint16_t can_speed_cms, char* out, size_t out_max) {
    nmea_field_t f[16];
    size_t nf;
    char lat_s[16], lon_s[16], ns = 'N', ew = 'E';
    char spd_s[16];
    unsigned hdg;
    int n;

    if (!in || !pos || !out || out_max < 96) return 0;
    nf = split_nmea_fields(in, in_len, f, 16);
    if (nf < 10 || f[0].len != 5 || memcmp(f[0].ptr + 2, "RMC", 3) != 0) return 0;

    format_nmea_coord(pos->lat_ticks, false, lat_s, sizeof(lat_s), &ns);
    format_nmea_coord(pos->lon_ticks, true, lon_s, sizeof(lon_s), &ew);

    if (have_can_speed) {
        /* 1 cm/s = 0.0194384449 knots */
        double knots = (double)can_speed_cms * 0.0194384449;
        snprintf(spd_s, sizeof(spd_s), "%.1f", knots);
    } else if (f[7].len > 0 && f[7].len < sizeof(spd_s)) {
        memcpy(spd_s, f[7].ptr, f[7].len);
        spd_s[f[7].len] = '\0';
    } else {
        strcpy(spd_s, "0.0");
    }

    hdg = nav_pos_nmea_heading(pos->heading_deg);
    const char* mag = (nf > 10 && f[10].len < 12) ? f[10].ptr : "";
    size_t mag_len = (nf > 10 && f[10].len < 12) ? f[10].len : 0u;
    const char* mag_ew = (nf > 11 && f[11].len < 4) ? f[11].ptr : "";
    size_t mag_ew_len = (nf > 11 && f[11].len < 4) ? f[11].len : 0u;

    n = snprintf(out, out_max, "$%.*s,%.*s,A,%s,%c,%s,%c,%s,%u.0,%.*s,%.*s,%.*s,A", (int)f[0].len, f[0].ptr,
                 (int)f[1].len, f[1].ptr, lat_s, ns, lon_s, ew, spd_s, hdg, (int)f[9].len, f[9].ptr, (int)mag_len,
                 mag, (int)mag_ew_len, mag_ew);
    if (n <= 0 || (size_t)n >= out_max) return 0;
    return append_nmea_checksum(out, (size_t)n, out_max);
}

/* ---------------- runtime state ---------------- */

static pthread_mutex_t g_nav_lock = PTHREAD_MUTEX_INITIALIZER;
static nav_pos_t g_nav_pos;
static bool g_nav_have;
static uint32_t g_nav_at_ms;
static uint16_t g_can_speed_cms;
static bool g_can_have;
static uint32_t g_can_at_ms;
static bool g_override_on;
static uint32_t g_marker_at_ms;
static uint32_t g_last_log_gga_ms;
static uint32_t g_last_log_rmc_ms;

static uint32_t nav_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L));
}

static bool nav_override_enabled_locked(uint32_t now) {
    if (g_marker_at_ms == 0u || now - g_marker_at_ms >= NAV_POS_MARKER_MS) {
        bool prev = g_override_on;
        g_override_on =
            access(NAV_POS_MARKER_PERSIST, F_OK) == 0 || access(NAV_POS_MARKER_TMP, F_OK) == 0;
        g_marker_at_ms = now ? now : 1u;
        if (g_override_on != prev) {
            LOG_WARN(LOG_MODULE, "GNSS override %s (%s)", g_override_on ? "ON" : "OFF", NAV_POS_MARKER_PERSIST);
        }
    }
    return g_override_on;
}

static void nav_on_cmd(uint16_t type, uint8_t flags, const uint8_t* data, uint32_t len, void* user) {
    nav_pos_t pos;
    (void)type;
    (void)flags;
    (void)user;
    if (!nav_pos_parse_cmd(data, len, &pos)) return;
    pthread_mutex_lock(&g_nav_lock);
    g_nav_pos = pos;
    g_nav_have = true;
    g_nav_at_ms = nav_now_ms();
    pthread_mutex_unlock(&g_nav_lock);
}

void nav_pos_note_can_speed(uint16_t speed_cms, uint32_t now_ms) {
    pthread_mutex_lock(&g_nav_lock);
    g_can_speed_cms = speed_cms;
    g_can_have = true;
    g_can_at_ms = now_ms;
    pthread_mutex_unlock(&g_nav_lock);
}

void nav_pos_init(void) {
    pthread_mutex_lock(&g_nav_lock);
    g_nav_have = false;
    g_can_have = false;
    g_marker_at_ms = 0u;
    g_last_log_gga_ms = 0u;
    g_last_log_rmc_ms = 0u;
    (void)nav_override_enabled_locked(nav_now_ms());
    pthread_mutex_unlock(&g_nav_lock);
    bus_on(CMD_NAV_POS, nav_on_cmd, NULL);
}

void nav_pos_shutdown(void) {
    bus_off(CMD_NAV_POS);
}

static size_t nav_pos_handle_nmea(const char* sentence, size_t length, char* out, size_t out_max, bool allow_rewrite) {
    bool is_gga, is_rmc;
    uint32_t now;
    nav_pos_t pos;
    bool have_pos = false, pos_fresh = false, pos_valid = false;
    bool have_can = false;
    uint16_t can_cms = 0;
    bool override_on = false;
    bool do_log = false;
    size_t rewritten = 0;

    if (!sentence || length < 10) return 0;
    is_gga = memcmp(sentence + 3, "GGA,", 4) == 0;
    is_rmc = memcmp(sentence + 3, "RMC,", 4) == 0;
    if (!is_gga && !is_rmc) return 0;

    now = nav_now_ms();
    pthread_mutex_lock(&g_nav_lock);
    override_on = allow_rewrite && nav_override_enabled_locked(now);
    if (g_nav_have) {
        pos = g_nav_pos;
        have_pos = true;
        pos_fresh = (now - g_nav_at_ms) <= NAV_POS_FRESH_MS;
        pos_valid = pos_fresh && ((pos.flags & NAV_POS_FLAG_VALID) != 0);
    }
    if (g_can_have && (now - g_can_at_ms) <= NAV_POS_CAN_FRESH_MS) {
        have_can = true;
        can_cms = g_can_speed_cms;
    }
    if (log_verbose()) {
        uint32_t* last = is_gga ? &g_last_log_gga_ms : &g_last_log_rmc_ms;
        if (*last == 0u || now - *last >= NAV_POS_LOG_PERIOD_MS) {
            *last = now ? now : 1u;
            do_log = true;
        }
    }
    pthread_mutex_unlock(&g_nav_lock);

    if (override_on && pos_valid && out && out_max) {
        rewritten = is_gga ? nav_pos_rewrite_gga(sentence, length, &pos, out, out_max)
                           : nav_pos_rewrite_rmc(sentence, length, &pos, have_can, can_cms, out, out_max);
    }

    if (do_log) {
        if (have_pos) {
            LOG_INFO(LOG_MODULE, "%s in=[%.*s] nav=(%.6f,%.6f alt=%ld hdg=%u spd=%u st=%u flg=0x%02x fresh=%d) ovr=%d",
                     allow_rewrite ? "wl" : "usb", (int)length, sentence,
                     (double)pos.lat_ticks / NAV_POS_TICKS_PER_DEGREE,
                     (double)pos.lon_ticks / NAV_POS_TICKS_PER_DEGREE, (long)pos.height_m, (unsigned)pos.heading_deg,
                     (unsigned)pos.speed_raw, (unsigned)pos.state, (unsigned)pos.flags, pos_fresh ? 1 : 0,
                     rewritten ? 1 : 0);
        } else {
            LOG_INFO(LOG_MODULE, "%s in=[%.*s] nav=none ovr=0", allow_rewrite ? "wl" : "usb", (int)length, sentence);
        }
        if (rewritten) {
            LOG_INFO(LOG_MODULE, "wl out=[%.*s]", (int)rewritten, out);
        }
    }
    return rewritten;
}

size_t nav_pos_process_nmea(const char* sentence, size_t length, char* out, size_t out_max) {
    return nav_pos_handle_nmea(sentence, length, out, out_max, true);
}

void nav_pos_observe_nmea(const char* sentence, size_t length) {
    (void)nav_pos_handle_nmea(sentence, length, NULL, 0, false);
}
