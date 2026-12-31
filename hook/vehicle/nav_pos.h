/*
 * Stock DSINavigation PosPosition receiver, verbose NMEA diagnostics, and opt-in
 * GGA/RMC coordinate override (/mnt/app/carplay_nav_gnss or /tmp/carplay_nav_gnss).
 */
#ifndef CARPLAY_NAV_POS_H
#define CARPLAY_NAV_POS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NAV_POS_CMD_LEN          28u
#define NAV_POS_FLAG_VALID       0x01u
#define NAV_POS_FLAG_CALIBRATED  0x02u
#define NAV_POS_FLAG_MAP_MATCHED 0x04u
#define NAV_POS_FLAG_DIGITIZED   0x08u

/* DSINavigation.NAV_GPS_TICKS_PER_DEGR (verified from GeoMetric.wgs84ToDegree). */
#define NAV_POS_TICKS_PER_DEGREE 11930464.0

typedef struct {
    uint8_t flags;
    uint8_t state;
    uint8_t used_sats;
    int32_t lat_ticks;
    int32_t lon_ticks;
    int32_t height_m;
    uint16_t heading_deg;
    uint16_t speed_raw;
    uint16_t hdop_x100;
    uint16_t reliability;
    uint32_t java_ms;
} nav_pos_t;

/* Pure helpers (unit-tested on host). */
bool nav_pos_parse_cmd(const uint8_t* p, size_t len, nav_pos_t* out);

/* Rewrites a validated NMEA GGA/RMC sentence (without trailing CR/LF) with coordinates,
 * altitude, heading, speed and validity from `pos`. Returns length written (> 0) or 0 on
 * error/unsupported sentence. */
size_t nav_pos_rewrite_gga(const char* in, size_t in_len, const nav_pos_t* pos, char* out, size_t out_max);
size_t nav_pos_rewrite_rmc(const char* in, size_t in_len, const nav_pos_t* pos, bool have_can_speed,
                           uint16_t can_speed_cms, char* out, size_t out_max);

/* Runtime integration (called from vehicle_hook.c and hook_framework.c). */
void nav_pos_init(void);
void nav_pos_shutdown(void);
void nav_pos_note_can_speed(uint16_t speed_cms, uint32_t now_ms);

/* Wireless NMEA path: logs verbose diagnostics and, when /mnt/app/carplay_nav_gnss (or
 * /tmp/carplay_nav_gnss) exists and a fresh valid PosPosition is available, writes the
 * rewritten sentence into `out` and returns its length. Returns 0 to keep `sentence` as-is. */
size_t nav_pos_process_nmea(const char* sentence, size_t length, char* out, size_t out_max);

/* Wired NMEA observation (verbose diagnostics only; does not modify the sentence). */
void nav_pos_observe_nmea(const char* sentence, size_t length);

#endif /* CARPLAY_NAV_POS_H */
