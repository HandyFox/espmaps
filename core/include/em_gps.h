// GPS: NMEA 0183 parsing (u-blox and others) and sun position for automatic
// night mode.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool valid;        // position fix
    double lat, lon;
    float speed_mps;
    float heading;     // course over ground, degrees (< 0 unknown)
    float hdop;
    float alt_m;
    int sats;
    int64_t unix_time; // from RMC date + time (0 if unknown)
} em_fix_t;

typedef struct {
    char line[160];
    int n;
    em_fix_t fix;
    uint32_t sentences, bad_checksums;
    int gga_quality;
} em_nmea_t;

void em_nmea_init(em_nmea_t *p);
// Feeds raw bytes. Returns true when a sentence updated the position (RMC).
bool em_nmea_feed(em_nmea_t *p, const char *data, int len);

// Sun altitude in degrees at a time and place.
double em_sun_altitude(int64_t unix_time, double lat, double lon);

#ifdef __cplusplus
}
#endif
