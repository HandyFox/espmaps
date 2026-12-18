// Routing tests: hierarchy travel times against the builder's Dijkstra
// results, and route geometry sanity on random snapped trips.
//
// usage: test_route FILE.emrt TESTS.txt
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "em_geo.h"
#include "em_io.h"
#include "em_route.h"

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s FILE.emrt TESTS.txt\n", argv[0]);
        return 2;
    }
    em_cache_init(8 << 20);
    em_router_t *r = em_router_open(argv[1]);
    if (!r) return 1;
    FILE *tf = fopen(argv[2], "r");
    if (!tf) return 1;
    unsigned s, t;
    long long d;
    int n = 0, bad = 0;
    double t0 = now_s();
    uint64_t settled = 0;
    while (fscanf(tf, "%u %u %lld", &s, &t, &d) == 3) {
        uint32_t got = em_router_node_time(r, s, t);
        long long g = got == 0xFFFFFFFFu ? -1 : (long long)got;
        settled += em_router_last_settled(r);
        if (g != d) {
            if (bad < 10) fprintf(stderr, "MISMATCH %u->%u expected %lld got %lld\n", s, t, d, g);
            bad++;
        }
        n++;
    }
    fclose(tf);
    double dt = now_s() - t0;
    printf("node queries: %d, mismatches: %d, %.3f ms/query, %.0f settled/query\n", n, bad, dt * 1000 / n,
           (double)settled / n);

    // Random trips between snapped points near random nodes.
    srand(42);
    uint32_t nn = em_router_node_count(r);
    int trips = 0, ok = 0, broken = 0;
    double sum_ms = 0;
    for (int i = 0; i < 300; i++) {
        em_node_t a, b;
        em_router_node(r, rand() % nn, &a);
        em_router_node(r, rand() % nn, &b);
        double alat = a.lat * 1e-7 + 0.0004, alon = a.lon * 1e-7 - 0.0003;
        double blat = b.lat * 1e-7 - 0.0002, blon = b.lon * 1e-7 + 0.0005;
        em_snap_t sa, sb;
        em_snap_opts_t o = {.heading = -1, .destination = true, .max_m = 500};
        if (!em_router_snap(r, alat, alon, &o, &sa) || !em_router_snap(r, blat, blon, &o, &sb)) continue;
        trips++;
        em_route_t rt;
        double q0 = now_s();
        if (!em_router_route(r, &sa, &sb, &rt)) continue;
        sum_ms += (now_s() - q0) * 1000;
        ok++;
        // Consecutive edges must share a node in travel direction.
        bool good = true;
        uint32_t prev_end = 0;
        double time_ds = 0;
        for (uint32_t k = 0; k < rt.n_edges; k++) {
            em_edge_t e;
            em_router_edge(r, rt.edges[k].edge, &e);
            uint32_t st = rt.edges[k].reverse ? e.to : e.from;
            uint32_t en = rt.edges[k].reverse ? e.from : e.to;
            if (!(rt.edges[k].reverse ? (e.flags & EM_F_BWD) : (e.flags & EM_F_FWD))) good = false;
            if (k > 0 && st != prev_end) good = false;
            prev_end = en;
            if (k > 0 && k + 1 < rt.n_edges) time_ds += e.time_ds;
        }
        // Shape: starts at the start snap, ends at the end snap, no jumps.
        double ds = em_haversine_m(rt.lat[0] * 1e-7, rt.lon[0] * 1e-7, sa.lat, sa.lon);
        double de = em_haversine_m(rt.lat[rt.n_pts - 1] * 1e-7, rt.lon[rt.n_pts - 1] * 1e-7, sb.lat, sb.lon);
        if (ds > 5 || de > 5) good = false;
        for (uint32_t k = 1; k < rt.n_pts; k++) {
            if (rt.dist[k] - rt.dist[k - 1] > 20000) good = false;
        }
        if (rt.n_edges > 2 && time_ds / 10.0 > rt.total_s + 1) good = false;
        if (!good) {
            broken++;
            if (broken < 5)
                fprintf(stderr, "bad route %d: edges %u pts %u ds %.1f de %.1f\n", i, rt.n_edges, rt.n_pts, ds, de);
        }
        em_route_free(&rt);
    }
    printf("trips: %d snapped, %d routed, %d broken, %.3f ms/route\n", trips, ok, broken, ok ? sum_ms / ok : 0);
    uint64_t hits, misses;
    em_cache_stats(&hits, &misses);
    printf("cache: %llu hits, %llu misses\n", (unsigned long long)hits, (unsigned long long)misses);
    em_router_close(r);
    return (bad || broken || ok < trips * 0.9) ? 1 : 0;
}
