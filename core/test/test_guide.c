// Guidance tests: maneuvers for random trips, a simulated drive along the
// route (no false off-route, arrival at the end), and a detour that must be
// detected.  usage: test_guide FILE.emrt [trips]
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "em_geo.h"
#include "em_guide.h"
#include "em_io.h"

static int lanes_selftest(void) {
    em_lane_t l[EM_MAX_LANES];
    int bad = 0;
    // left turn on "left|through|through;right": lane 0 only
    int n = em_parse_lanes("left|through|through;right", EM_M_LEFT, l, EM_MAX_LANES);
    if (n != 3 || l[0].use != EM_LANE_LEFT || l[1].use || l[2].use) bad++;
    // right turn: lane 2, highlighted as a right arrow
    n = em_parse_lanes("left|through|through;right", EM_M_RIGHT, l, EM_MAX_LANES);
    if (n != 3 || l[2].use != EM_LANE_RIGHT || l[0].use || l[1].use) bad++;
    // freeway exit right
    n = em_parse_lanes("through|through|through;slight_right|slight_right", EM_M_RAMP_RIGHT, l, EM_MAX_LANES);
    if (n != 4 || !l[2].use || !l[3].use || l[0].use) bad++;
    // straight with unmarked lanes
    n = em_parse_lanes("left||", EM_M_STRAIGHT, l, EM_MAX_LANES);
    if (n != 3 || l[0].use || !l[1].use || !l[2].use) bad++;
    // nothing marked, or every lane fits: no lane display
    if (em_parse_lanes("||", EM_M_LEFT, l, EM_MAX_LANES) != 0) bad++;
    if (em_parse_lanes("through|through", EM_M_STRAIGHT, l, EM_MAX_LANES) != 0) bad++;
    printf("lane parser: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

int main(int argc, char **argv) {
    if (lanes_selftest()) return 1;
    if (argc < 2) return 0;
    em_cache_init(8 << 20);
    em_router_t *r = em_router_open(argv[1]);
    if (!r) return 1;
    int trips = argc > 2 ? atoi(argv[2]) : 50, done = 0, fails = 0, printed = 0;
    srand(7);
    uint32_t nn = em_router_node_count(r);
    while (done < trips) {
        em_node_t a, b;
        em_router_node(r, rand() % nn, &a);
        em_router_node(r, rand() % nn, &b);
        em_snap_t sa, sb;
        em_snap_opts_t o = {.heading = -1, .destination = true, .max_m = 300};
        if (!em_router_snap(r, a.lat * 1e-7, a.lon * 1e-7, &o, &sa) || !em_router_snap(r, b.lat * 1e-7, b.lon * 1e-7, &o, &sb)) continue;
        em_route_t rt;
        if (!em_router_route(r, &sa, &sb, &rt) || rt.total_m < 800) { em_route_free(&rt); continue; }
        em_guide_t g;
        if (!em_guide_init(&g, r, &rt)) { fails++; continue; }
        done++;
        if (printed < 2) {
            char d[32], t[32];
            em_format_distance(g.route.total_m, d, sizeof d);
            em_format_duration(g.route.total_s, t, sizeof t);
            printf("Trip %d: %s, %s, %d maneuvers\n", done, d, t, g.nm);
            for (int i = 0; i < g.nm; i++) {
                em_format_distance(g.m[i].at_m, d, sizeof d);
                printf("  %8s  %s%s%s\n", d, g.m[i].text, g.m[i].toward[0] ? " / " : "", g.m[i].toward);
            }
            printed++;
        }
        // drive it: a fix every ~15 m with a little noise
        bool off = false;
        float last_prog = -1;
        em_guide_state_t st = {0};
        for (uint32_t k = 0; k + 1 < g.route.n_pts; k++) {
            double la0 = g.route.lat[k] * 1e-7, lo0 = g.route.lon[k] * 1e-7, la1 = g.route.lat[k + 1] * 1e-7, lo1 = g.route.lon[k + 1] * 1e-7;
            double len = em_haversine_m(la0, lo0, la1, lo1);
            float hd = (float)em_bearing(la0, lo0, la1, lo1);
            for (double s = 0; s < len; s += 15) {
                double f = s / len;
                double la = la0 + (la1 - la0) * f + ((rand() % 100) - 50) * 4e-8, lo = lo0 + (lo1 - lo0) * f + ((rand() % 100) - 50) * 4e-8;
                em_guide_update(&g, la, lo, hd, 13, &st);
                if (st.off_route || st.progress_m + 50 < last_prog) {
                    if (!off) printf("  trip %d: k=%u/%u off_route=%d prog %.0f (was %.0f) off_m %.0f\n", done, k, g.route.n_pts, st.off_route, st.progress_m, last_prog, g.off_m);
                    off = true;
                }
                last_prog = st.progress_m;
            }
        }
        em_guide_update(&g, g.route.lat[g.route.n_pts - 1] * 1e-7, g.route.lon[g.route.n_pts - 1] * 1e-7, -1, 0, &st);
        if (off || !st.arrived) { fails++; printf("trip %d: off=%d arrived=%d\n", done, off, st.arrived); }
        // detour: 150 m beside the midpoint must be flagged after 3 fixes
        em_guide_t g2;
        em_route_t rt2;
        if (em_router_route(r, &sa, &sb, &rt2) && em_guide_init(&g2, r, &rt2)) {
            uint32_t mid = g2.route.n_pts / 2;
            for (uint32_t k = 0; k <= mid; k++) em_guide_update(&g2, g2.route.lat[k] * 1e-7, g2.route.lon[k] * 1e-7, -1, 10, &st);
            double la = g2.route.lat[mid] * 1e-7 + 0.0014, lo = g2.route.lon[mid] * 1e-7;
            // only test detours that really are away from every part of the route
            double nearest = 1e9;
            const double M = EM_EARTH_R * EM_DEG2RAD;
            double coslat = cos(la * EM_DEG2RAD);
            for (uint32_t k = 0; k + 1 < g2.route.n_pts; k++) {  // distance to each segment
                double ax = (g2.route.lon[k] * 1e-7 - lo) * coslat * M, ay = (g2.route.lat[k] * 1e-7 - la) * M;
                double bx = (g2.route.lon[k + 1] * 1e-7 - lo) * coslat * M, by = (g2.route.lat[k + 1] * 1e-7 - la) * M;
                double vx = bx - ax, vy = by - ay, l2 = vx * vx + vy * vy;
                double t = l2 > 0 ? -(ax * vx + ay * vy) / l2 : 0;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                double px = ax + vx * t, py = ay + vy * t, d = sqrt(px * px + py * py);
                if (d < nearest) nearest = d;
            }
            for (int k = 0; k < 4; k++) em_guide_update(&g2, la, lo, -1, 10, &st);
            if (nearest > 120 && !st.off_route) { fails++; printf("trip %d: detour not detected\n", done); }
            em_guide_free(&g2);
        }
        em_guide_free(&g);
    }
    printf("%d trips, %d failures\n", done, fails);
    return fails ? 1 : 0;
}
