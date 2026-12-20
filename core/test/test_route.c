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

// Consecutive edges share a node in travel direction, edges are driven the
// allowed way, the shape starts and ends at the snaps without jumps, and no
// avoided road is used (except the start and end edges).
static bool route_ok(em_router_t *r, const em_route_t *rt, const em_snap_t *sa, const em_snap_t *sb, unsigned avoid) {
    bool good = true;
    uint32_t prev_end = 0;
    double time_ds = 0;
    for (uint32_t k = 0; k < rt->n_edges; k++) {
        em_edge_t e;
        em_router_edge(r, rt->edges[k].edge, &e);
        uint32_t st = rt->edges[k].reverse ? e.to : e.from;
        uint32_t en = rt->edges[k].reverse ? e.from : e.to;
        if (!(rt->edges[k].reverse ? (e.flags & EM_F_BWD) : (e.flags & EM_F_FWD))) good = false;
        if (k > 0 && st != prev_end) good = false;
        prev_end = en;
        if (k > 0 && k + 1 < rt->n_edges) {
            time_ds += e.time_ds;
            if ((avoid & EM_AVOID_TOLLS) && (e.flags & EM_F_TOLL)) good = false;
            if ((avoid & EM_AVOID_FERRIES) && (e.flags & EM_F_FERRY)) good = false;
            if ((avoid & EM_AVOID_HIGHWAYS) && e.cls == EM_CLASS_MOTORWAY) good = false;
        }
    }
    double ds = em_haversine_m(rt->lat[0] * 1e-7, rt->lon[0] * 1e-7, sa->lat, sa->lon);
    double de = em_haversine_m(rt->lat[rt->n_pts - 1] * 1e-7, rt->lon[rt->n_pts - 1] * 1e-7, sb->lat, sb->lon);
    if (ds > 5 || de > 5) good = false;
    for (uint32_t k = 1; k < rt->n_pts; k++)
        if (rt->dist[k] - rt->dist[k - 1] > 20000) good = false;
    if (rt->n_edges > 2 && time_ds / 10.0 > rt->total_s + 1) good = false;
    return good;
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
    char line[128];
    int n_avoid_tests = 0;
    while (fgets(line, sizeof line, tf)) {
        unsigned avoid = 0;
        int k = sscanf(line, "%u %u %lld %u", &s, &t, &d, &avoid);
        if (k < 3) continue;
        if (k < 4) avoid = 0;
        if (avoid) n_avoid_tests++;
        em_router_set_avoid(r, avoid);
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
    em_router_set_avoid(r, 0);
    double dt = now_s() - t0;
    printf("node queries: %d (%d with avoid options), mismatches: %d, %.3f ms/query, %.0f settled/query\n", n,
           n_avoid_tests, bad, dt * 1000 / n, (double)settled / n);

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
        bool good = route_ok(r, &rt, &sa, &sb, 0);
        if (!good) {
            broken++;
            if (broken < 5)
                fprintf(stderr, "bad route %d: edges %u pts %u\n", i, rt.n_edges, rt.n_pts);
        }
        em_route_free(&rt);
    }
    printf("trips: %d snapped, %d routed, %d broken, %.3f ms/route\n", trips, ok, broken, ok ? sum_ms / ok : 0);

    // Avoid options, alternatives and multi-stop routes (version 2 files).
    if (em_router_version(r) >= 2) {
        int av_ok = 0, av_bad = 0, alts = 0, alt_bad = 0, alt_trips = 0, via_ok = 0, via_bad = 0;
        double alt_ms = 0;
        for (int i = 0; i < 120; i++) {
            em_node_t a, b, c;
            em_router_node(r, rand() % nn, &a);
            em_router_node(r, rand() % nn, &b);
            em_router_node(r, rand() % nn, &c);
            em_snap_t sa, sb, sc;
            em_snap_opts_t o = {.heading = -1, .destination = true, .max_m = 500};
            if (!em_router_snap(r, a.lat * 1e-7, a.lon * 1e-7, &o, &sa) ||
                !em_router_snap(r, b.lat * 1e-7, b.lon * 1e-7, &o, &sb) ||
                !em_router_snap(r, c.lat * 1e-7, c.lon * 1e-7, &o, &sc))
                continue;
            unsigned avoid = (unsigned)(i % 7) + 1;
            em_router_set_avoid(r, avoid);
            em_route_t rt;
            if (em_router_route(r, &sa, &sb, &rt)) {
                if (route_ok(r, &rt, &sa, &sb, avoid)) av_ok++;
                else av_bad++;
                em_route_free(&rt);
            }
            em_router_set_avoid(r, 0);
            if (em_router_route(r, &sa, &sb, &rt)) {
                em_route_t alt[2];
                double q0 = now_s();
                int na = em_router_alternatives(r, &sa, &sb, &rt, alt, 2);
                alt_ms += (now_s() - q0) * 1000;
                alt_trips++;
                for (int k = 0; k < na; k++) {
                    // Valid, not faster than the best, not more than 30% slower.
                    if (!route_ok(r, &alt[k], &sa, &sb, 0) || alt[k].total_s + 0.5 < rt.total_s ||
                        alt[k].total_s > rt.total_s * 1.31 + 1)
                        alt_bad++;
                    em_route_free(&alt[k]);
                }
                alts += na;
                // Via route through c: time = A->C + C->B.
                em_snap_t stops[3] = {sa, sc, sb};
                em_route_t v, l1, l2;
                if (em_router_route_via(r, stops, 3, &v)) {
                    bool g = em_router_route(r, &sa, &sc, &l1) && em_router_route(r, &sc, &sb, &l2);
                    if (g && fabs(v.total_s - l1.total_s - l2.total_s) < 0.01 && v.n_via == 1 &&
                        v.n_edges == l1.n_edges + l2.n_edges)
                        via_ok++;
                    else
                        via_bad++;
                    if (g) {
                        em_route_free(&l1);
                        em_route_free(&l2);
                    }
                    em_route_free(&v);
                }
                em_route_free(&rt);
            }
        }
        printf("avoid routes: %d ok, %d bad; alternatives: %d for %d trips, %d bad, %.1f ms/trip; via: %d ok, %d bad\n",
               av_ok, av_bad, alts, alt_trips, alt_bad, alt_trips ? alt_ms / alt_trips : 0, via_ok, via_bad);
        if (av_bad || alt_bad || via_bad) broken++;
    }
    uint64_t hits, misses;
    em_cache_stats(&hits, &misses);
    printf("cache: %llu hits, %llu misses\n", (unsigned long long)hits, (unsigned long long)misses);
    em_router_close(r);
    return (bad || broken || ok < trips * 0.9) ? 1 : 0;
}
