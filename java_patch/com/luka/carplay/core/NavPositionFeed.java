/*
 * NavPositionFeed -- forwards stock DSINavigation PosPosition snapshots from
 * ClusterService.updateSoPosPosition() to libcarplay_hook.so over CarplayBus (CMD_NAV_POS).
 *
 * Used for:
 *  1) Verbose-only diagnostics (/tmp/carplay_java.log when carplay_verbose is active):
 *     compare stock navigation's filtered/map-matched position against raw NMEA GGA/RMC.
 *  2) Opt-in GNSS override in the hook (/mnt/app/carplay_nav_gnss): rewrite GGA/RMC
 *     coordinates with the stock navigation position to resist GPS spoofing.
 *
 * Java 1.4 / Foundation 1.1 compatible.
 */
package com.luka.carplay.core;

import com.luka.carplay.bus.CarplayBus;
import com.luka.carplay.framework.Log;

import org.dsi.ifc.navigation.PosPosition;

public final class NavPositionFeed {
    private static final String TAG = "NavPos";

    public static final int PAYLOAD_LEN = 28;
    public static final int FLAG_VALID = 0x01;
    public static final int FLAG_CALIBRATED = 0x02;
    public static final int FLAG_MAP_MATCHED = 0x04;
    public static final int FLAG_DIGITIZED = 0x08;

    /* DSINavigation.NAV_GPS_TICKS_PER_DEGR (verified from GeoMetric.wgs84ToDegree). */
    public static final long TICKS_PER_DEGREE = 11930464L;

    private static final long MIN_SEND_MS = 200L;
    private static final long VERBOSE_LOG_MS = 2000L;

    private static final Object LOCK = new Object();
    private static long lastSendAt;
    private static long lastLogAt;

    private NavPositionFeed() {}

    public static void onPosition(PosPosition pos) {
        if (pos == null) return;
        try {
            CarplayBus bus = CarplayBus.getInstance();
            if (!bus.isConnected()) return;

            long now = System.currentTimeMillis();
            boolean shouldLog;
            synchronized (LOCK) {
                if (now >= lastSendAt && now - lastSendAt < MIN_SEND_MS) return;
                lastSendAt = now;
                shouldLog = (lastLogAt == 0L || now < lastLogAt || now - lastLogAt >= VERBOSE_LOG_MS);
                if (shouldLog) lastLogAt = now;
            }

            int state = pos.getState();
            int lat = pos.getLatitude();
            int lon = pos.getLongitude();
            int height = pos.getHeight();
            int heading = pos.getDirectionAngle();
            int speed = pos.getSpeed();
            int usedSats = pos.getUsedSatellites();
            int rel = pos.getReliability();
            double hdop = pos.getHdop();
            /* Car log 015 verified PosPosition.getHdop() is in tenths (8.0 -> 0.80, 10.0 -> 1.00). */
            int hdopX100 = clamp((int) (hdop * 10.0 + 0.5), 0, 9999);

            int flags = 0;
            if ((state == 1 || state == 2 || pos.isCalibrated() || pos.isMatchedToDigitalMap())
                    && (lat != 0 || lon != 0)) {
                flags |= FLAG_VALID;
            }
            if (pos.isCalibrated()) flags |= FLAG_CALIBRATED;
            if (pos.isMatchedToDigitalMap()) flags |= FLAG_MAP_MATCHED;
            if (pos.isInsideDigitizedArea()) flags |= FLAG_DIGITIZED;

            byte[] payload =
                    encode(
                            flags,
                            state,
                            usedSats,
                            lat,
                            lon,
                            height,
                            heading,
                            speed,
                            hdopX100,
                            rel,
                            now);
            bus.sendBinary(CarplayBus.CMD_NAV_POS, payload);

            if (shouldLog) {
                Log.i(
                        TAG,
                        "pos lat="
                                + formatDeg(lat)
                                + " lon="
                                + formatDeg(lon)
                                + " alt="
                                + height
                                + " hdg="
                                + heading
                                + " spd="
                                + speed
                                + " state="
                                + state
                                + " sats="
                                + usedSats
                                + "/"
                                + pos.getVisibleSatellites()
                                + " hdop="
                                + (hdopX100 / 100)
                                + "."
                                + pad2(hdopX100 % 100)
                                + " rel=0x"
                                + Integer.toHexString(rel & 0xFFFF)
                                + " flg=0x"
                                + Integer.toHexString(flags)
                                + " raw="
                                + lat
                                + ","
                                + lon);
            }
        } catch (Throwable t) {
            /* Never disturb ClusterService compass/GPS updates. */
        }
    }

    /** CMD_NAV_POS payload (hook/framework/bus_protocol.h), little-endian, 28 bytes. */
    public static byte[] encode(
            int flags,
            int state,
            int usedSats,
            int latTicks,
            int lonTicks,
            int heightM,
            int headingDeg,
            int speedRaw,
            int hdopX100,
            int reliability,
            long nowMs) {
        byte[] p = new byte[PAYLOAD_LEN];
        int hdg = headingDeg % 360;
        if (hdg < 0) hdg += 360;
        int spd = clamp(speedRaw, 0, 65535);
        int sats = clamp(usedSats, 0, 99);
        int hdop = clamp(hdopX100, 0, 9999);
        int st = clamp(state, 0, 255);

        p[0] = 1;
        p[1] = (byte) flags;
        p[2] = (byte) st;
        p[3] = (byte) sats;
        putI32(p, 4, latTicks);
        putI32(p, 8, lonTicks);
        putI32(p, 12, heightM);
        putU16(p, 16, hdg);
        putU16(p, 18, spd);
        putU16(p, 20, hdop);
        putU16(p, 22, reliability & 0xFFFF);
        putI32(p, 24, (int) nowMs);
        return p;
    }

    static String formatDeg(int ticks) {
        long micro = ((long) ticks * 1000000L) / TICKS_PER_DEGREE;
        boolean neg = micro < 0L;
        if (neg) micro = -micro;
        long whole = micro / 1000000L;
        long frac = micro % 1000000L;
        StringBuffer sb = new StringBuffer(14);
        if (neg) sb.append('-');
        sb.append(whole).append('.');
        String f = Long.toString(frac);
        for (int i = f.length(); i < 6; i++) sb.append('0');
        sb.append(f);
        return sb.toString();
    }

    private static String pad2(int v) {
        return v < 10 ? "0" + v : Integer.toString(v);
    }

    private static int clamp(int v, int lo, int hi) {
        if (v < lo) return lo;
        if (v > hi) return hi;
        return v;
    }

    private static void putU16(byte[] p, int off, int v) {
        p[off] = (byte) v;
        p[off + 1] = (byte) (v >> 8);
    }

    private static void putI32(byte[] p, int off, int v) {
        p[off] = (byte) v;
        p[off + 1] = (byte) (v >> 8);
        p[off + 2] = (byte) (v >> 16);
        p[off + 3] = (byte) (v >> 24);
    }
}
