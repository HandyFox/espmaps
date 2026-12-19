// Search tests and a small query tool.
//
//   test_search PACK.emsx [PACK2.emsx ...] --cases CASES.txt
//   test_search PACK.emsx [...] --near LAT,LON "query" ["query" ...]
//
// Case lines: query | near_lat,near_lon | expect_lat,expect_lon | within_km
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "em_geo.h"
#include "em_io.h"
#include "em_search.h"

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec * 1e-6;
}

int main(int argc, char **argv) {
    em_cache_init(16 << 20);
    em_search_pack_t *packs[64];
    int np = 0;
    const char *cases = NULL;
    double nlat = 0, nlon = 0;
    bool near = false;
    int qstart = argc;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--cases") == 0 && i + 1 < argc) {
            cases = argv[++i];
        } else if (strcmp(argv[i], "--near") == 0 && i + 1 < argc) {
            near = sscanf(argv[++i], "%lf,%lf", &nlat, &nlon) == 2;
        } else if (strstr(argv[i], ".emsx")) {
            packs[np] = em_search_open(argv[i]);
            if (!packs[np]) {
                fprintf(stderr, "cannot open %s\n", argv[i]);
                return 1;
            }
            np++;
        } else {
            qstart = i;
            break;
        }
    }
    em_hit_t hits[10];
    if (cases) {
        FILE *f = fopen(cases, "r");
        if (!f) return 1;
        char line[512];
        int total = 0, pass = 0;
        double ms = 0;
        while (fgets(line, sizeof line, f)) {
            if (line[0] == '#' || strlen(line) < 5) continue;
            char *q = strtok(line, "|"), *nr = strtok(NULL, "|"), *ex = strtok(NULL, "|"), *wk = strtok(NULL, "|\n");
            if (!q || !nr || !ex || !wk) continue;
            while (*q == ' ') q++;
            char *e = q + strlen(q) - 1;
            while (e > q && *e == ' ') *e-- = 0;
            em_query_opts_t o = {.limit = 5};
            o.has_near = sscanf(nr, "%lf,%lf", &o.near_lat, &o.near_lon) == 2;
            double elat, elon, within;
            sscanf(ex, "%lf,%lf", &elat, &elon);
            within = atof(wk);
            double t0 = now_ms();
            int n = em_search(packs, np, q, &o, hits, 5);
            ms += now_ms() - t0;
            int rank = -1;
            for (int i = 0; i < n; i++) {
                if (em_haversine_m(hits[i].lat, hits[i].lon, elat, elon) / 1000 <= within) {
                    rank = i;
                    break;
                }
            }
            total++;
            if (rank >= 0) pass++;
            printf("%s %-34s -> %s%s\n", rank >= 0 ? "ok  " : "FAIL", q, n ? hits[0].name : "(none)",
                   rank > 0 ? " (expected lower)" : "");
            if (rank < 0)
                for (int i = 0; i < n; i++)
                    printf("        %d. %s | %s (%.1f km) %.3f\n", i + 1, hits[i].name, hits[i].label, hits[i].distance_km,
                           hits[i].score);
        }
        printf("passed %d/%d, %.1f ms/query\n", pass, total, ms / (total ? total : 1));
        return pass * 10 >= total * 9 ? 0 : 1;
    }
    for (int i = qstart; i < argc; i++) {
        em_query_opts_t o = {.has_near = near, .near_lat = nlat, .near_lon = nlon, .limit = 8};
        double t0 = now_ms();
        int n = em_search(packs, np, argv[i], &o, hits, 8);
        printf("\"%s\" (%.1f ms)\n", argv[i], now_ms() - t0);
        for (int k = 0; k < n; k++)
            printf("  %d. [%s] %s | %s | %s (%.2f km)%s score %.3f imp %.2f%s\n", k + 1, em_kind_label(hits[k].kind), hits[k].name,
                   hits[k].label, hits[k].category, hits[k].distance_km, hits[k].approximate ? " ~" : "", hits[k].score, hits[k].importance, hits[k].complete ? " COMPLETE" : "");
    }
    return 0;
}
