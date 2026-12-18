// NMEA parsing and sun position checks.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "em_gps.h"

int main(void) {
    em_nmea_t p;
    em_nmea_init(&p);
    const char *s =
        "$GNGGA,172814.00,3853.86200,N,07702.19000,W,1,09,0.95,22.1,M,-33.0,M,,*4B\r\n"
        "$GNRMC,172814.00,A,3853.86200,N,07702.19000,W,23.4,87.5,181226,,,A*51\r\n"
        "$GNRMC,172815.00,A,3853.86200,N,07702.19000,W,23.4,87.5,181226,,,A*00\r\n";  // bad checksum
    int fails = 0;
    bool up = em_nmea_feed(&p, s, (int)strlen(s));
    if (!up || !p.fix.valid) { printf("no fix\n"); fails++; }
    if (fabs(p.fix.lat - 38.89770) > 1e-4 || fabs(p.fix.lon + 77.03650) > 1e-4) { printf("pos %f %f\n", p.fix.lat, p.fix.lon); fails++; }
    if (fabs(p.fix.speed_mps - 12.04f) > 0.05f || fabs(p.fix.heading - 87.5f) > 0.01f) { printf("speed/heading\n"); fails++; }
    if (p.fix.sats != 9) { printf("sats %d\n", p.fix.sats); fails++; }
    if (p.bad_checksums != 1) { printf("checksum %u\n", p.bad_checksums); fails++; }
    // 2026-12-18 17:28:14 UTC
    if (p.fix.unix_time != 1797614894) { printf("time %lld\n", (long long)p.fix.unix_time); fails++; }
    // Washington DC: midday sun is up, 03:00 UTC (10 pm local) it is down
    double noon = em_sun_altitude(1797614894 - 17 * 3600 - 28 * 60 + 17 * 3600, 38.9, -77.0);
    double night = em_sun_altitude(1797614894 - 17 * 3600 + 27 * 3600, 38.9, -77.0);
    printf("sun at noon %.1f, at 10pm %.1f\n", noon, night);
    if (noon < 15 || night > -10) fails++;
    printf("%s\n", fails ? "FAIL" : "ok");
    return fails;
}
