// Small geographic helpers.
#pragma once
#include <math.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EM_PI 3.14159265358979323846
#define EM_DEG2RAD (EM_PI / 180.0)
#define EM_EARTH_R 6371008.8

static inline double em_haversine_m(double lat1, double lon1, double lat2, double lon2) {
    double p1 = lat1 * EM_DEG2RAD, p2 = lat2 * EM_DEG2RAD;
    double dp = (lat2 - lat1) * EM_DEG2RAD, dl = (lon2 - lon1) * EM_DEG2RAD;
    double a = sin(dp / 2) * sin(dp / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
    return 2 * EM_EARTH_R * asin(sqrt(a));
}

// Initial bearing from point 1 to point 2, degrees 0..360 (0 = north).
static inline double em_bearing(double lat1, double lon1, double lat2, double lon2) {
    double p1 = lat1 * EM_DEG2RAD, p2 = lat2 * EM_DEG2RAD, dl = (lon2 - lon1) * EM_DEG2RAD;
    double y = sin(dl) * cos(p2);
    double x = cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl);
    double b = atan2(y, x) / EM_DEG2RAD;
    return b < 0 ? b + 360 : b;
}

// Signed difference b - a in degrees, -180..180.
static inline double em_angle_diff(double a, double b) {
    double d = fmod(b - a + 540.0, 360.0) - 180.0;
    return d;
}

// Web Mercator: world coordinates in 0..1.
static inline double em_merc_x(double lon) { return (lon + 180.0) / 360.0; }
static inline double em_merc_y(double lat) {
    if (lat > 85.0511) lat = 85.0511;
    if (lat < -85.0511) lat = -85.0511;
    double s = sin(lat * EM_DEG2RAD);
    return 0.5 - log((1 + s) / (1 - s)) / (4 * EM_PI);
}
static inline double em_merc_lon(double x) { return x * 360.0 - 180.0; }
static inline double em_merc_lat(double y) {
    double n = EM_PI - 2.0 * EM_PI * y;
    return atan(sinh(n)) / EM_DEG2RAD;
}

#ifdef __cplusplus
}
#endif
