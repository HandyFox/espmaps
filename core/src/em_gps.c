#include "em_gps.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "em_geo.h"

void em_nmea_init(em_nmea_t *p) {
    memset(p, 0, sizeof *p);
    p->fix.heading = -1;
}

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// ddmm.mmmm + hemisphere -> degrees
static double coord(const char *v, const char *h) {
    if (!v[0]) return NAN;
    double x = atof(v);
    int deg = (int)(x / 100);
    double d = deg + (x - deg * 100) / 60.0;
    if (h[0] == 'S' || h[0] == 'W') d = -d;
    return d;
}

static int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static bool sentence(em_nmea_t *p, char *s) {
    // checksum
    char *star = strchr(s, '*');
    if (star) {
        uint8_t sum = 0;
        for (char *c = s + 1; c < star; c++) sum ^= (uint8_t)*c;
        int h1 = hexv(star[1]), h2 = hexv(star[2]);
        if (h1 < 0 || h2 < 0 || ((h1 << 4) | h2) != sum) {
            p->bad_checksums++;
            return false;
        }
        *star = 0;
    }
    p->sentences++;
    char *f[24];
    int nf = 0;
    char *c = s;
    f[nf++] = c;
    while (*c && nf < 24) {
        if (*c == ',') {
            *c = 0;
            f[nf++] = c + 1;
        }
        c++;
    }
    const char *type = f[0] + 3;  // skip "$GP"/"$GN"/...
    if (strlen(f[0]) < 6) return false;
    if (strcmp(type, "RMC") == 0 && nf >= 10) {
        bool ok = f[2][0] == 'A';
        double lat = coord(f[3], f[4]), lon = coord(f[5], f[6]);
        p->fix.valid = ok && !isnan(lat) && !isnan(lon);
        if (p->fix.valid) {
            p->fix.lat = lat;
            p->fix.lon = lon;
        }
        p->fix.speed_mps = f[7][0] ? (float)(atof(f[7]) * 0.514444) : 0;
        p->fix.heading = f[8][0] ? (float)atof(f[8]) : -1;
        if (strlen(f[1]) >= 6 && strlen(f[9]) == 6) {
            int hh = (f[1][0] - '0') * 10 + (f[1][1] - '0'), mi = (f[1][2] - '0') * 10 + (f[1][3] - '0'),
                ss = (f[1][4] - '0') * 10 + (f[1][5] - '0');
            int dd = (f[9][0] - '0') * 10 + (f[9][1] - '0'), mo = (f[9][2] - '0') * 10 + (f[9][3] - '0'),
                yy = (f[9][4] - '0') * 10 + (f[9][5] - '0');
            if (mo >= 1 && mo <= 12 && dd >= 1)
                p->fix.unix_time = days_from_civil(2000 + yy, mo, dd) * 86400 + hh * 3600 + mi * 60 + ss;
        }
        return true;
    }
    if (strcmp(type, "GGA") == 0 && nf >= 10) {
        p->gga_quality = atoi(f[6]);
        p->fix.sats = atoi(f[7]);
        p->fix.hdop = f[8][0] ? (float)atof(f[8]) : 99;
        p->fix.alt_m = f[9][0] ? (float)atof(f[9]) : 0;
        return false;
    }
    return false;
}

bool em_nmea_feed(em_nmea_t *p, const char *data, int len) {
    bool updated = false;
    for (int i = 0; i < len; i++) {
        char ch = data[i];
        if (ch == '$') p->n = 0;
        if (ch == '\r' || ch == '\n') {
            if (p->n > 6 && p->line[0] == '$') {
                p->line[p->n] = 0;
                if (sentence(p, p->line)) updated = true;
            }
            p->n = 0;
            continue;
        }
        if (p->n < (int)sizeof p->line - 1) p->line[p->n++] = ch;
        else p->n = 0;
    }
    return updated;
}

double em_sun_altitude(int64_t t, double lat, double lon) {
    // NOAA approximation
    double jd = t / 86400.0 + 2440587.5;
    double n = jd - 2451545.0;
    double L = fmod(280.460 + 0.9856474 * n, 360);
    double g = fmod(357.528 + 0.9856003 * n, 360) * EM_DEG2RAD;
    double lambda = (L + 1.915 * sin(g) + 0.020 * sin(2 * g)) * EM_DEG2RAD;
    double eps = (23.439 - 0.0000004 * n) * EM_DEG2RAD;
    double decl = asin(sin(eps) * sin(lambda));
    double ra = atan2(cos(eps) * sin(lambda), cos(lambda));
    double gmst = fmod(280.46061837 + 360.98564736629 * n, 360);
    double ha = (gmst + lon) * EM_DEG2RAD - ra;
    double alt = asin(sin(lat * EM_DEG2RAD) * sin(decl) + cos(lat * EM_DEG2RAD) * cos(decl) * cos(ha));
    return alt / EM_DEG2RAD;
}
