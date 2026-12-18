// Reads a few tiles and checks they decompress to the expected sizes.
// usage: test_pmtiles FILE.pmtiles z x y expected_len [z x y len ...]
#include <stdio.h>
#include <stdlib.h>
#include "em_io.h"
#include "em_pmtiles.h"
int main(int argc, char **argv) {
    em_cache_init(4 << 20);
    em_pmtiles_t *p = em_pmtiles_open(argv[1]);
    if (!p) { fprintf(stderr, "open failed\n"); return 1; }
    const em_pmtiles_info_t *i = em_pmtiles_info(p);
    printf("zoom %d..%d bbox %.4f,%.4f %.4f,%.4f type %d comp %d\n", i->min_zoom, i->max_zoom, i->min_lat, i->min_lon,
           i->max_lat, i->max_lon, i->tile_type, i->tile_compression);
    int bad = 0;
    if (argc == 4 && argv[2][0] == '-') {
        // --list FILE: lines "z x y len fnv1a32"
        FILE *f = fopen(argv[3], "r");
        int z; unsigned x, y; long want; unsigned long h;
        int n = 0;
        while (f && fscanf(f, "%d %u %u %ld %lu", &z, &x, &y, &want, &h) == 5) {
            size_t len = 0;
            unsigned char *t = em_pmtiles_get(p, z, x, y, &len);
            unsigned int hh = 2166136261u;
            for (size_t k = 0; t && k < len; k++) hh = (hh ^ t[k]) * 16777619u;
            if (!t || (long)len != want || hh != (unsigned int)h) { bad++; if (bad < 5) printf("bad %d/%u/%u\n", z, x, y); }
            free(t);
            n++;
        }
        printf("%d tiles checked, %d bad\n", n, bad);
        return bad;
    }
    for (int a = 2; a + 3 < argc; a += 4) {
        int z = atoi(argv[a]); unsigned x = atoi(argv[a+1]), y = atoi(argv[a+2]); long want = atol(argv[a+3]);
        size_t len = 0;
        unsigned char *t = em_pmtiles_get(p, z, x, y, &len);
        printf("%d/%u/%u -> %ld bytes (want %ld)\n", z, x, y, t ? (long)len : -1L, want);
        if (!t || (long)len != want) bad++;
        free(t);
    }
    em_pmtiles_close(p);
    return bad;
}
