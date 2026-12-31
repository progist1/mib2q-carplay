/* nav_pos_test: CMD_NAV_POS binary decode, GGA/RMC rewrite with WGS84 ticks -> NMEA ddmm.mmmm,
 * CCW->CW heading conversion, rounding carry, hemispheres, CAN speed -> knots, and NMEA XOR checksum. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "framework/bus.h"
#include "vehicle/nav_pos.h"

hook_result_t bus_on(uint16_t type, bus_handler_t handler, void* user) {
    (void)type;
    (void)handler;
    (void)user;
    return HOOK_OK;
}

void bus_off(uint16_t type) {
    (void)type;
}

static void check_nmea_checksum(const char* s, size_t len) {
    unsigned cs = 0, got = 0;
    assert(len >= 10);
    assert(s[0] == '$');
    assert(s[len - 3] == '*');
    for (size_t i = 1; i < len - 3; ++i) cs ^= (unsigned char)s[i];
    assert(sscanf(s + len - 2, "%02X", &got) == 1);
    assert(cs == got);
}

static void put_le16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

int main(void) {
    uint8_t pkt[NAV_POS_CMD_LEN];
    nav_pos_t pos;
    char out[161];
    size_t n;

    /* 1. Binary CMD_NAV_POS decode (Moscow: 55.751244 N, 37.618423 E). */
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 1;
    pkt[1] = NAV_POS_FLAG_VALID | NAV_POS_FLAG_CALIBRATED | NAV_POS_FLAG_MAP_MATCHED;
    pkt[2] = 2;
    pkt[3] = 10;
    put_le32(pkt + 4, (uint32_t)(int32_t)(55.751244 * NAV_POS_TICKS_PER_DEGREE + 0.5));
    put_le32(pkt + 8, (uint32_t)(int32_t)(37.618423 * NAV_POS_TICKS_PER_DEGREE + 0.5));
    put_le32(pkt + 12, (uint32_t)(int32_t)145);
    put_le16(pkt + 16, 273);
    put_le16(pkt + 18, 60);
    put_le16(pkt + 20, 85);
    put_le16(pkt + 22, 0x0600);
    put_le32(pkt + 24, 123456u);

    assert(!nav_pos_parse_cmd(pkt, NAV_POS_CMD_LEN - 1, &pos));
    pkt[0] = 2;
    assert(!nav_pos_parse_cmd(pkt, NAV_POS_CMD_LEN, &pos));
    pkt[0] = 1;
    assert(nav_pos_parse_cmd(pkt, NAV_POS_CMD_LEN, &pos));
    assert(pos.flags == (NAV_POS_FLAG_VALID | NAV_POS_FLAG_CALIBRATED | NAV_POS_FLAG_MAP_MATCHED));
    assert(pos.state == 2);
    assert(pos.used_sats == 10);
    assert(pos.height_m == 145);
    assert(pos.heading_deg == 273);
    assert(pos.hdop_x100 == 85);

    /* 2. GGA rewrite: spoofed coordinates replaced, UTC time & geoid kept. */
    const char* in_gga = "$GPGGA,123519.00,4000.0000,N,03000.0000,E,1,04,4.5,10.0,M,14.2,M,,*55";
    n = nav_pos_rewrite_gga(in_gga, strlen(in_gga), &pos, out, sizeof(out));
    assert(n > 0);
    check_nmea_checksum(out, n);
    assert(strstr(out, "$GPGGA,123519.00,5545.0746,N,03737.1054,E,1,10,0.85,145.0,M,14.2,M,,*") == out);

    /* 3. Low sats / bad HDOP in PosPosition (e.g. calibrated DR) clamps to 08 / 0.90. */
    pos.used_sats = 2;
    pos.hdop_x100 = 999;
    n = nav_pos_rewrite_gga(in_gga, strlen(in_gga), &pos, out, sizeof(out));
    assert(n > 0);
    check_nmea_checksum(out, n);
    assert(strstr(out, ",1,08,0.90,145.0,M,14.2,M,,*") != NULL);

    /* 4. RMC rewrite with CAN speed (1000 cm/s = 19.4 knots), heading CCW 273 -> CW 87, status A. */
    const char* in_rmc = "$GNRMC,123519.00,V,4000.0000,N,03000.0000,E,0.0,0.0,131226,3.1,E,N*00";
    n = nav_pos_rewrite_rmc(in_rmc, strlen(in_rmc), &pos, true, 1000u, out, sizeof(out));
    assert(n > 0);
    check_nmea_checksum(out, n);
    assert(strstr(out, "$GNRMC,123519.00,A,5545.0746,N,03737.1054,E,19.4,87.0,131226,3.1,E,A*") == out);

    /* 5. RMC without CAN speed preserves incoming speed. */
    const char* in_rmc2 = "$GPRMC,123519,A,4000.0000,N,03000.0000,E,22.4,084.4,131226,,*00";
    n = nav_pos_rewrite_rmc(in_rmc2, strlen(in_rmc2), &pos, false, 0u, out, sizeof(out));
    assert(n > 0);
    check_nmea_checksum(out, n);
    assert(strstr(out, ",22.4,87.0,131226,,,A*") != NULL);

    /* 6. Southern & Western hemispheres + rounding carry near 60.0000 minutes. */
    pos.lat_ticks = -(int32_t)(33.9999999 * NAV_POS_TICKS_PER_DEGREE);
    pos.lon_ticks = -(int32_t)(151.2093 * NAV_POS_TICKS_PER_DEGREE + 0.5);
    pos.used_sats = 9;
    pos.hdop_x100 = 110;
    n = nav_pos_rewrite_gga(in_gga, strlen(in_gga), &pos, out, sizeof(out));
    assert(n > 0);
    check_nmea_checksum(out, n);
    assert(strstr(out, "$GPGGA,123519.00,3400.0000,S,15112.5580,W,1,09,1.10,") == out);

    /* 7. Reject non-GGA/RMC sentences. */
    const char* other = "$GPGSA,A,3,01,02,03,,,,,,,,,,,1.5,1.0,1.1*33";
    assert(nav_pos_rewrite_gga(other, strlen(other), &pos, out, sizeof(out)) == 0);
    assert(nav_pos_rewrite_rmc(other, strlen(other), &pos, false, 0, out, sizeof(out)) == 0);

    puts("nav_pos_test: CMD_NAV_POS decode, GGA/RMC rewrite, CCW->CW heading, carry, hemispheres, checksum PASS");
    return 0;
}
