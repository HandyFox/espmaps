#include "em_guide.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "em_geo.h"
#include "em_icons.h"

typedef struct {
    em_edge_t e;
    char street[64], ref[32], dest[64];
    bool rev;
    uint32_t start_node, end_node;
    uint32_t first_pt;  // first shape point of the leg
} leg_t;

static const em_road_camera_t *g_cams;
static int g_ncams;

void em_guide_set_cameras(const em_road_camera_t *cams, int n) {
    g_cams = cams;
    g_ncams = n;
}

static uint16_t lane_bit(const char *t, int len) {
    static const struct {
        const char *s;
        uint16_t b;
    } map[] = {{"through", EM_LANE_THROUGH},
               {"left", EM_LANE_LEFT},
               {"slight_left", EM_LANE_SLIGHT_LEFT},
               {"sharp_left", EM_LANE_SHARP_LEFT},
               {"right", EM_LANE_RIGHT},
               {"slight_right", EM_LANE_SLIGHT_RIGHT},
               {"sharp_right", EM_LANE_SHARP_RIGHT},
               {"reverse", EM_LANE_UTURN},
               {"merge_to_left", EM_LANE_MERGE},
               {"merge_to_right", EM_LANE_MERGE}};
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if ((int)strlen(map[i].s) == len && strncmp(map[i].s, t, len) == 0) return map[i].b;
    return 0;  // "none" and unknown values
}

// Arrows that fit a maneuver, best first.
static int wanted_arrows(em_mtype_t t, uint16_t *pref) {
    switch (t) {
        case EM_M_STRAIGHT:
            pref[0] = EM_LANE_THROUGH;
            return 1;
        case EM_M_LEFT:
            pref[0] = EM_LANE_LEFT;
            pref[1] = EM_LANE_SHARP_LEFT | EM_LANE_SLIGHT_LEFT;
            return 2;
        case EM_M_RIGHT:
            pref[0] = EM_LANE_RIGHT;
            pref[1] = EM_LANE_SHARP_RIGHT | EM_LANE_SLIGHT_RIGHT;
            return 2;
        case EM_M_SHARP_LEFT:
            pref[0] = EM_LANE_SHARP_LEFT;
            pref[1] = EM_LANE_LEFT;
            return 2;
        case EM_M_SHARP_RIGHT:
            pref[0] = EM_LANE_SHARP_RIGHT;
            pref[1] = EM_LANE_RIGHT;
            return 2;
        case EM_M_SLIGHT_LEFT:
        case EM_M_KEEP_LEFT:
        case EM_M_RAMP_LEFT:
            pref[0] = EM_LANE_SLIGHT_LEFT;
            pref[1] = EM_LANE_LEFT;
            return 2;
        case EM_M_SLIGHT_RIGHT:
        case EM_M_KEEP_RIGHT:
        case EM_M_RAMP_RIGHT:
            pref[0] = EM_LANE_SLIGHT_RIGHT;
            pref[1] = EM_LANE_RIGHT;
            return 2;
        case EM_M_UTURN:
            pref[0] = EM_LANE_UTURN;
            pref[1] = EM_LANE_LEFT;
            return 2;
        default:
            return 0;
    }
}

int em_parse_lanes(const char *s, em_mtype_t want, em_lane_t *out, int max) {
    if (!s || !s[0]) return 0;
    int n = 0;
    bool any_marked = false;
    const char *p = s;
    for (;;) {
        const char *e = strchr(p, '|');
        int len = e ? (int)(e - p) : (int)strlen(p);
        if (n == max) return 0;  // more lanes than we can draw
        uint16_t dirs = 0;
        const char *q = p;
        while (q < p + len) {
            const char *sc = memchr(q, ';', (size_t)(p + len - q));
            int tl = sc ? (int)(sc - q) : (int)(p + len - q);
            dirs |= lane_bit(q, tl);
            q += tl + 1;
        }
        if (dirs) any_marked = true;
        out[n].dirs = dirs;
        out[n].use = 0;
        n++;
        if (!e) break;
        p = e + 1;
    }
    if (!any_marked) return 0;
    // Unmarked lanes go straight.
    for (int i = 0; i < n; i++)
        if (!out[i].dirs) out[i].dirs = EM_LANE_THROUGH;
    uint16_t pref[2];
    int np = wanted_arrows(want, pref);
    int good = 0;
    for (int k = 0; k < np && !good; k++)
        for (int i = 0; i < n; i++)
            if (out[i].dirs & pref[k]) {
                uint16_t m = out[i].dirs & pref[k];
                out[i].use = m & (uint16_t)(-(int16_t)m);  // lowest matching bit
                good++;
            }
    // Lanes are only worth showing when some, but not all, fit.
    if (!good || good == n) return 0;
    return n;
}

static bool is_highway(const leg_t *l) { return l->e.cls <= EM_CLASS_TRUNK && !(l->e.flags & EM_F_LINK); }
static bool is_link(const leg_t *l) { return (l->e.flags & EM_F_LINK) != 0; }

// Name shown for a road: freeways by number, streets by name.
static void road_name(const leg_t *l, char *out, int len) {
    if ((l->e.cls <= EM_CLASS_TRUNK) && l->ref[0]) snprintf(out, len, "%s", l->ref);
    else if (l->street[0]) snprintf(out, len, "%s", l->street);
    else if (l->ref[0]) snprintf(out, len, "%s", l->ref);
    else out[0] = 0;
}

static const char *compass(float b) {
    static const char *d[8] = {"north", "northeast", "east", "southeast", "south", "southwest", "west", "northwest"};
    int i = (int)floorf(fmodf(b + 22.5f + 360, 360) / 45);
    return d[i & 7];
}

// Bearing of the route around shape point j, looking back (dir < 0) or ahead.
static float bearing_at(const em_route_t *rt, uint32_t j, int dir) {
    uint32_t k = j;
    for (;;) {
        if (dir < 0) {
            if (k == 0) break;
            k--;
        } else {
            if (k + 1 >= rt->n_pts) break;
            k++;
        }
        if (fabsf(rt->dist[k] - rt->dist[j]) >= 12) break;
    }
    if (k == j) return 0;
    double la1 = rt->lat[dir < 0 ? k : j] * 1e-7, lo1 = rt->lon[dir < 0 ? k : j] * 1e-7;
    double la2 = rt->lat[dir < 0 ? j : k] * 1e-7, lo2 = rt->lon[dir < 0 ? j : k] * 1e-7;
    return (float)em_bearing(la1, lo1, la2, lo2);
}

static em_maneuver_t *push(em_guide_t *g, int *cap) {
    if (g->nm == *cap) {
        *cap = *cap ? *cap * 2 : 32;
        g->m = realloc(g->m, sizeof(em_maneuver_t) * *cap);
    }
    em_maneuver_t *m = &g->m[g->nm++];
    memset(m, 0, sizeof *m);
    return m;
}

static const char *ordinal(int n) {
    static const char *o[] = {"", "1st", "2nd", "3rd", "4th", "5th", "6th", "7th", "8th"};
    return n >= 1 && n <= 8 ? o[n] : "next";
}

// Drivable edges leaving `node` other than `a` and `b`.
static int other_options(em_router_t *r, uint32_t node, uint32_t a, uint32_t b, bool roundabout_only_exits) {
    uint32_t ids[32];
    int n = em_router_node_edges(r, node, ids, 32), cnt = 0;
    for (int i = 0; i < n; i++) {
        if (ids[i] == a || ids[i] == b) continue;
        em_edge_t e;
        if (!em_router_edge(r, ids[i], &e)) continue;
        bool out = (e.from == node && (e.flags & EM_F_FWD)) || (e.to == node && (e.flags & EM_F_BWD));
        if (!out) continue;
        if (roundabout_only_exits && (e.flags & EM_F_ROUNDABOUT)) continue;
        cnt++;
    }
    return cnt;
}

// Bearing of an edge leaving `node` (looking ~15 m along it).
static bool leave_bearing(em_router_t *r, uint32_t id, const em_edge_t *e, uint32_t node, float *out) {
    static int32_t la[512], lo[512];
    int n = em_router_edge_shape(r, id, la, lo, 512);
    if (n < 2) return false;
    bool fwd = e->from == node;
    int i0 = fwd ? 0 : n - 1, step = fwd ? 1 : -1;
    int k = i0 + step;
    while (k + step >= 0 && k + step < n &&
           em_haversine_m(la[i0] * 1e-7, lo[i0] * 1e-7, la[k] * 1e-7, lo[k] * 1e-7) < 15)
        k += step;
    *out = (float)em_bearing(la[i0] * 1e-7, lo[i0] * 1e-7, la[k] * 1e-7, lo[k] * 1e-7);
    return true;
}

// A real fork: another freeway or ramp branch leaving `node` within 50
// degrees of the direction we arrive in (side streets and, when we stay on
// the freeway, exit ramps don't count). Gives the branch's turn angle.
static bool fork_branch(em_router_t *r, uint32_t node, uint32_t a, uint32_t b, float in_b, bool ramps_count,
                        float *branch_ang) {
    uint32_t ids[32];
    int n = em_router_node_edges(r, node, ids, 32);
    bool found = false;
    float best = 1e9f;
    for (int i = 0; i < n; i++) {
        if (ids[i] == a || ids[i] == b) continue;
        em_edge_t e;
        if (!em_router_edge(r, ids[i], &e)) continue;
        bool out = (e.from == node && (e.flags & EM_F_FWD)) || (e.to == node && (e.flags & EM_F_BWD));
        if (!out) continue;
        bool link = (e.flags & EM_F_LINK) != 0, hw = e.cls <= EM_CLASS_TRUNK && !link;
        if (!(hw || (link && ramps_count))) continue;
        float bb;
        if (!leave_bearing(r, ids[i], &e, node, &bb)) continue;
        float d = (float)em_angle_diff(in_b, bb);
        if (fabsf(d) < 50 && fabsf(d) < fabsf(best)) {
            best = d;
            found = true;
        }
    }
    if (found) *branch_ang = best;
    return found;
}

// The road that covers the most distance: freeways by their first number
// ("I-80" for "I-80;US-30"), other roads by name.
static void main_road(const leg_t *L, uint32_t n, char *out, int len) {
    typedef struct { char key[72]; float m; } acc_t;
    int cap = 256, na = 0;
    acc_t *a = malloc(sizeof(acc_t) * cap);
    out[0] = 0;
    if (!a) return;
    char run[72] = "";
    float run_m = 0;
    for (uint32_t i = 0; i <= n; i++) {
        char key[72] = "";
        if (i < n) {
            road_name(&L[i], key, sizeof key);
            char *semi = strchr(key, ';');
            if (semi) *semi = 0;
        }
        if (i < n && strcmp(key, run) == 0) {
            run_m += L[i].e.len_dm * 0.1f;
            continue;
        }
        if (run[0] && run_m > 0) {
            int k = 0;
            while (k < na && strcmp(a[k].key, run) != 0) k++;
            if (k == na) {
                if (na == cap) {
                    acc_t *b = realloc(a, sizeof(acc_t) * cap * 2);
                    if (!b) break;
                    a = b;
                    cap *= 2;
                }
                snprintf(a[na].key, sizeof a[na].key, "%s", run);
                a[na++].m = 0;
            }
            a[k].m += run_m;
        }
        if (i < n) {
            snprintf(run, sizeof run, "%s", key);
            run_m = L[i].e.len_dm * 0.1f;
        }
    }
    float best = 0;
    for (int k = 0; k < na; k++)
        if (a[k].m > best) {
            best = a[k].m;
            snprintf(out, len, "%s", a[k].key);
        }
    free(a);
}

// Lanes on the approach to maneuver k (the last stretch before the junction).
static void fill_lanes(em_guide_t *g, int k) {
    em_maneuver_t *m = &g->m[k];
    if (m->lanes_done) return;
    m->lanes_done = true;
    m->n_lanes = 0;
    if (!g->router || m->type == EM_M_DEPART || m->type == EM_M_ARRIVE || m->type == EM_M_WAYPOINT) return;
    em_route_t *R = &g->route;
    uint32_t i = m->approach;
    if (i >= R->n_edges) return;
    char lanes[128];
    em_router_lanes(g->router, R->edges[i].edge, R->edges[i].reverse, lanes, sizeof lanes);
    if (!lanes[0] && i > 0) {
        em_edge_t e;
        if (em_router_edge(g->router, R->edges[i].edge, &e) && e.len_dm < 600)
            em_router_lanes(g->router, R->edges[i - 1].edge, R->edges[i - 1].reverse, lanes, sizeof lanes);
    }
    m->n_lanes = (uint8_t)em_parse_lanes(lanes, m->type, m->lanes, EM_MAX_LANES);
}

bool em_guide_init(em_guide_t *g, em_router_t *r, em_route_t *rt) {
    memset(g, 0, sizeof *g);
    g->router = r;
    g->route = *rt;
    memset(rt, 0, sizeof *rt);
    em_route_t *R = &g->route;
    if (R->n_pts < 2 || R->n_edges == 0) return false;
    uint32_t n = R->n_edges;
    leg_t *L = calloc(n, sizeof(leg_t));
    if (!L) return false;
    for (uint32_t i = 0; i < n; i++) {
        em_router_edge(r, R->edges[i].edge, &L[i].e);
        em_router_name(r, L[i].e.name, L[i].street, sizeof L[i].street, L[i].ref, sizeof L[i].ref, L[i].dest,
                       sizeof L[i].dest);
        L[i].rev = R->edges[i].reverse;
        L[i].start_node = L[i].rev ? L[i].e.to : L[i].e.from;
        L[i].end_node = L[i].rev ? L[i].e.from : L[i].e.to;
        L[i].first_pt = UINT32_MAX;
    }
    for (uint32_t k = 0; k < R->n_pts; k++) {
        uint32_t li = R->pt_edge[k];
        if (li < n && L[li].first_pt == UINT32_MAX) L[li].first_pt = k;
    }
    for (uint32_t i = 0; i < n; i++)
        if (L[i].first_pt == UINT32_MAX) L[i].first_pt = i ? L[i - 1].first_pt : 0;
    // A leg's first shape point equal to the junction node is merged into the
    // previous leg's last point: step back onto the junction itself.
    for (uint32_t i = 1; i < n; i++)
        if (L[i].first_pt > 0 && R->pt_edge[L[i].first_pt - 1] != i) L[i].first_pt--;

    // travel time at each point: each leg's time spread by distance
    g->cum_s = malloc(sizeof(float) * R->n_pts);
    double t = 0;
    for (uint32_t k = 0; k < R->n_pts; k++) {
        if (k > 0) {
            uint32_t li = R->pt_edge[k - 1] < n ? R->pt_edge[k - 1] : n - 1;
            double len = L[li].e.len_dm / 10.0;
            double secs = L[li].e.time_ds / 10.0;
            double d = R->dist[k] - R->dist[k - 1];
            t += len > 0 ? d / len * secs : 0;
        }
        g->cum_s[k] = (float)t;
    }
    // scale to the router's total
    if (t > 0 && R->total_s > 0)
        for (uint32_t k = 0; k < R->n_pts; k++) g->cum_s[k] = (float)(g->cum_s[k] * R->total_s / t);

    int cap = 0;
    char name[72], prev_name[72];
    // depart
    em_maneuver_t *m = push(g, &cap);
    m->type = EM_M_DEPART;
    road_name(&L[0], name, sizeof name);
    float b0 = bearing_at(R, 0, 1);
    snprintf(m->road, sizeof m->road, "%s", name);
    if (name[0]) snprintf(m->text, sizeof m->text, "Head %s on %s", compass(b0), name);
    else snprintf(m->text, sizeof m->text, "Head %s", compass(b0));
    snprintf(prev_name, sizeof prev_name, "%s", name);

    int via_k = 0;
    for (uint32_t i = 0; i + 1 < n; i++) {
        leg_t *a = &L[i], *b = &L[i + 1];
        uint32_t jp = b->first_pt;
        if (via_k < (int)R->n_via && i + 1 == R->via_edge[via_k]) {
            // An intermediate stop: no junction analysis across it.
            uint32_t vp = R->via_pt[via_k] < R->n_pts ? R->via_pt[via_k] : R->n_pts - 1;
            m = push(g, &cap);
            m->type = EM_M_WAYPOINT;
            m->pt = vp;
            m->at_m = R->dist[vp];
            m->at_s = g->cum_s[vp];
            m->stop = (int8_t)(via_k + 1);
            snprintf(m->text, sizeof m->text, "Arrive at stop %d", via_k + 1);
            road_name(b, name, sizeof name);
            snprintf(m->road, sizeof m->road, "%s", name);
            snprintf(prev_name, sizeof prev_name, "%s", name);
            via_k++;
            continue;
        }
        float in_b = bearing_at(R, jp, -1), out_b = bearing_at(R, jp, 1);
        float ang = (float)em_angle_diff(in_b, out_b);
        float aa = fabsf(ang);
        // The road we turn onto: skip short connector pieces right after the junction.
        road_name(b, name, sizeof name);
        {
            float run = b->e.len_dm / 10.0f;
            for (uint32_t k = i + 2; k < n && run < 25 && !(L[k].e.flags & EM_F_ROUNDABOUT); k++) {
                char nn[72];
                road_name(&L[k], nn, sizeof nn);
                if (nn[0]) snprintf(name, sizeof name, "%s", nn);
                run += L[k].e.len_dm / 10.0f;
            }
        }
        int others = other_options(r, a->end_node, R->edges[i].edge, R->edges[i + 1].edge, false);
        float fork_ang = 0;
        bool name_changed = name[0] && strcmp(name, prev_name) != 0;
        em_mtype_t type = EM_M_STRAIGHT;
        char text[128] = "", toward[72] = "";
        int8_t exit_no = 0;
        bool emit = false;
        bool a_round = a->e.flags & EM_F_ROUNDABOUT, b_round = b->e.flags & EM_F_ROUNDABOUT;
        if (getenv("EM_GUIDE_DEBUG"))
            fprintf(stderr, "  j%u @%.0fm a=%s(%.0fm) b=%s(%.0fm) name=%s prev=%s ang=%.0f others=%d\n", (unsigned)i, R->dist[jp], a->street,
                    a->e.len_dm / 10.0, b->street, b->e.len_dm / 10.0, name, prev_name, ang, others);
        if (a_round && b_round) continue;  // inside a roundabout
        if (a_round && !b_round) {
            snprintf(prev_name, sizeof prev_name, "%s", name);
            continue;  // announced on entry
        }
        if (!a_round && b_round) {
            // count exits until we leave
            uint32_t k = i + 1;
            int exits = 0;
            while (k < n && (L[k].e.flags & EM_F_ROUNDABOUT)) {
                if (other_options(r, L[k].end_node, R->edges[k].edge, k + 1 < n ? R->edges[k + 1].edge : UINT32_MAX,
                                  true) > 0 ||
                    (k + 1 < n && !(L[k + 1].e.flags & EM_F_ROUNDABOUT)))
                    exits++;
                if (k + 1 < n && !(L[k + 1].e.flags & EM_F_ROUNDABOUT)) break;
                k++;
            }
            char exit_road[72] = "";
            if (k + 1 < n) road_name(&L[k + 1], exit_road, sizeof exit_road);
            type = EM_M_ROUNDABOUT;
            exit_no = (int8_t)(exits < 1 ? 1 : exits);
            if (exit_road[0])
                snprintf(text, sizeof text, "At the roundabout, take the %s exit onto %s", ordinal(exit_no), exit_road);
            else
                snprintf(text, sizeof text, "At the roundabout, take the %s exit", ordinal(exit_no));
            snprintf(name, sizeof name, "%s", exit_road);
            emit = true;
        } else if ((b->e.flags & EM_F_FERRY) && !(a->e.flags & EM_F_FERRY)) {
            type = EM_M_FERRY;
            snprintf(text, sizeof text, "Take the ferry%s%s", name[0] ? ": " : "", name);
            emit = true;
        } else if (is_highway(a) && is_link(b)) {
            // exit from a freeway
            char exitn[16];
            em_router_exit(r, a->end_node, exitn, sizeof exitn);
            type = ang < 0 ? EM_M_RAMP_LEFT : EM_M_RAMP_RIGHT;
            if (others == 0 && aa < 25) type = ang < 0 ? EM_M_KEEP_LEFT : EM_M_KEEP_RIGHT;
            if (b->dest[0]) snprintf(toward, sizeof toward, "toward %s", b->dest);
            if (exitn[0]) snprintf(text, sizeof text, "Take exit %s%s%s", exitn, toward[0] ? " " : "", toward);
            else snprintf(text, sizeof text, "Take the exit%s%s", toward[0] ? " " : "", toward);
            emit = true;
        } else if (is_link(a) && is_highway(b)) {
            type = EM_M_MERGE;
            if (name[0]) snprintf(text, sizeof text, "Merge onto %s", name);
            else snprintf(text, sizeof text, "Merge");
            emit = true;
        } else if (!is_link(a) && !is_highway(a) && is_link(b)) {
            // onto a ramp: name it after the freeway it leads to
            char target[72] = "";
            for (uint32_t k = i + 1; k < n && !target[0]; k++)
                if (!is_link(&L[k])) road_name(&L[k], target, sizeof target);
            type = ang < 0 ? EM_M_RAMP_LEFT : EM_M_RAMP_RIGHT;
            if (b->dest[0]) snprintf(toward, sizeof toward, "toward %s", b->dest);
            if (target[0]) snprintf(text, sizeof text, "Take the ramp onto %s", target);
            else snprintf(text, sizeof text, "Take the ramp%s%s", toward[0] ? " " : "", toward);
            snprintf(name, sizeof name, "%s", target);
            emit = true;
        } else if (others > 0 && aa < 35 && (is_link(a) || is_highway(a)) && (is_link(b) || is_highway(b)) &&
                   fork_branch(r, a->end_node, R->edges[i].edge, R->edges[i + 1].edge, in_b, is_link(b), &fork_ang)) {
            // fork on freeways and ramps: keep to the side away from the other branch
            bool left = ang < fork_ang;
            type = left ? EM_M_KEEP_LEFT : EM_M_KEEP_RIGHT;
            if (b->dest[0]) snprintf(toward, sizeof toward, "toward %s", b->dest);
            if (name[0] && strcmp(name, prev_name) == 0) snprintf(text, sizeof text, "Keep %s to stay on %s", left ? "left" : "right", name);
            else if (name[0]) snprintf(text, sizeof text, "Keep %s onto %s", left ? "left" : "right", name);
            else snprintf(text, sizeof text, "Keep %s%s%s", left ? "left" : "right", toward[0] ? " " : "", toward);
            emit = true;
        } else if (aa < 35 && is_highway(a) && is_highway(b) && !name_changed) {
            // staying on the freeway / expressway past exits and cross streets
        } else {
            bool turn = aa >= 40 || (aa >= 20 && others > 0 && name_changed);
            if (others == 0 && !name_changed) turn = false;  // the road just bends
            if (turn) {
                if (aa > 165) type = EM_M_UTURN;
                else if (aa > 130) type = ang < 0 ? EM_M_SHARP_LEFT : EM_M_SHARP_RIGHT;
                else if (aa > 45) type = ang < 0 ? EM_M_LEFT : EM_M_RIGHT;
                else type = ang < 0 ? EM_M_SLIGHT_LEFT : EM_M_SLIGHT_RIGHT;
                static const char *verbs[] = {"", "Continue", "Slight left", "Slight right", "Turn left", "Turn right",
                                              "Sharp left", "Sharp right", "Make a U-turn"};
                if (name[0] && !name_changed) snprintf(text, sizeof text, "%s to stay on %s", verbs[type], name);
                else if (name[0]) snprintf(text, sizeof text, "%s onto %s", verbs[type], name);
                else snprintf(text, sizeof text, "%s", verbs[type]);
                emit = true;
            } else if (name_changed && others > 0 && !is_link(a) && !is_link(b)) {
                type = EM_M_STRAIGHT;
                snprintf(text, sizeof text, "Continue onto %s", name);
                emit = true;
            }
        }
        if (name[0]) snprintf(prev_name, sizeof prev_name, "%s", name);
        if (!emit) continue;
        m = push(g, &cap);
        m->type = type;
        m->pt = jp;
        m->at_m = R->dist[jp];
        m->at_s = g->cum_s[jp];
        m->exit_no = exit_no;
        snprintf(m->road, sizeof m->road, "%s", name);
        snprintf(m->text, sizeof m->text, "%s", text);
        snprintf(m->toward, sizeof m->toward, "%s", toward);
        m->approach = i;
    }
    // Junctions a few meters apart (divided roads, short connectors) read as one maneuver.
    static const char *verbs2[] = {"", "Continue", "Slight left", "Slight right", "Turn left", "Turn right",
                                   "Sharp left", "Sharp right", "Make a U-turn"};
    for (int i = 1; i + 1 < g->nm;) {
        em_maneuver_t *x = &g->m[i], *y = &g->m[i + 1];
        bool simple_x = x->type >= EM_M_STRAIGHT && x->type <= EM_M_UTURN;
        bool simple_y = y->type >= EM_M_STRAIGHT && y->type <= EM_M_UTURN;
        if (simple_x && simple_y && y->at_m - x->at_m < 40) {
            em_mtype_t t2 = x->type;
            bool xl = x->type == EM_M_LEFT || x->type == EM_M_SHARP_LEFT, yl = y->type == EM_M_LEFT || y->type == EM_M_SHARP_LEFT;
            bool xr = x->type == EM_M_RIGHT || x->type == EM_M_SHARP_RIGHT, yr = y->type == EM_M_RIGHT || y->type == EM_M_SHARP_RIGHT;
            if ((xl && yl) || (xr && yr)) t2 = EM_M_UTURN;
            else if (x->type == EM_M_STRAIGHT) t2 = y->type;
            x->type = t2;
            char road[sizeof x->road];
            memcpy(road, y->road, sizeof road);
            road[sizeof road - 1] = 0;
            memcpy(x->road, road, sizeof road);
            if (t2 == EM_M_STRAIGHT) snprintf(x->text, sizeof x->text, "Continue onto %s", road);
            else if (road[0]) snprintf(x->text, sizeof x->text, "%s onto %s", verbs2[t2], road);
            else snprintf(x->text, sizeof x->text, "%s", verbs2[t2]);
            memmove(&g->m[i + 1], &g->m[i + 2], sizeof(em_maneuver_t) * (g->nm - i - 2));
            g->nm--;
            continue;
        }
        i++;
    }
    // arrive
    m = push(g, &cap);
    m->type = EM_M_ARRIVE;
    m->pt = R->n_pts - 1;
    m->at_m = R->dist[R->n_pts - 1];
    m->at_s = g->cum_s[R->n_pts - 1];
    snprintf(m->text, sizeof m->text, "Arrive at your destination");
    main_road(L, n, g->via, sizeof g->via);
    // Speed limits per route edge.
    g->limits = calloc(n, 1);
    if (g->limits)
        for (uint32_t i = 0; i < n; i++) g->limits[i] = (uint8_t)em_router_speed_limit(r, R->edges[i].edge, L[i].rev);
    free(L);
    // Cameras within 20 m of the route (cameras are sorted by latitude).
    if (g_cams && g_ncams > 0) {
        const double M = EM_EARTH_R * EM_DEG2RAD;
        const double pad = 20.0;
        int capc = 0;
        for (uint32_t k = 0; k + 1 < R->n_pts; k++) {
            int32_t la0 = R->lat[k] < R->lat[k + 1] ? R->lat[k] : R->lat[k + 1];
            int32_t la1 = R->lat[k] < R->lat[k + 1] ? R->lat[k + 1] : R->lat[k];
            int32_t lo0 = R->lon[k] < R->lon[k + 1] ? R->lon[k] : R->lon[k + 1];
            int32_t lo1 = R->lon[k] < R->lon[k + 1] ? R->lon[k + 1] : R->lon[k];
            double coslat = cos(R->lat[k] * 1e-7 * EM_DEG2RAD);
            int32_t dla = (int32_t)(pad / M * 1e7) + 1, dlo = (int32_t)(pad / (M * (coslat > 0.1 ? coslat : 0.1)) * 1e7) + 1;
            // first camera with lat >= la0 - dla
            int lo = 0, hi = g_ncams;
            while (lo < hi) {
                int mid = (lo + hi) / 2;
                if (g_cams[mid].lat < la0 - dla) lo = mid + 1;
                else hi = mid;
            }
            for (int c = lo; c < g_ncams && g_cams[c].lat <= la1 + dla; c++) {
                if (g_cams[c].lon < lo0 - dlo || g_cams[c].lon > lo1 + dlo) continue;
                double cx = g_cams[c].lon * 1e-7, cy = g_cams[c].lat * 1e-7;
                double ax = (R->lon[k] * 1e-7 - cx) * coslat * M, ay = (R->lat[k] * 1e-7 - cy) * M;
                double bx = (R->lon[k + 1] * 1e-7 - cx) * coslat * M, by = (R->lat[k + 1] * 1e-7 - cy) * M;
                double vx = bx - ax, vy = by - ay, l2 = vx * vx + vy * vy;
                double t = l2 > 0 ? -(ax * vx + ay * vy) / l2 : 0;
                if (t < 0) t = 0;
                if (t > 1) t = 1;
                double px = ax + vx * t, py = ay + vy * t;
                if (px * px + py * py > pad * pad) continue;
                float at = R->dist[k] + (float)(t * sqrt(l2));
                // the same camera near several segments: keep one
                bool dup = false;
                for (int q = g->ncams - 1; q >= 0 && q >= g->ncams - 8; q--)
                    if (fabsf(g->cams[q].at_m - at) < 30) dup = true;
                if (dup) continue;
                if (g->ncams == capc) {
                    capc = capc ? capc * 2 : 16;
                    g->cams = realloc(g->cams, sizeof(em_route_camera_t) * capc);
                }
                g->cams[g->ncams++] = (em_route_camera_t){at, g_cams[c].kind, g_cams[c].limit_mph};
            }
        }
    }
    g->next = g->nm > 1 ? 1 : 0;
    // Lanes for the first stretch now; the rest as the car gets near.
    for (int k = 0; k < g->nm && g->m[k].at_m < 20000; k++) fill_lanes(g, k);
    return true;
}

void em_guide_free(em_guide_t *g) {
    em_route_free(&g->route);
    free(g->m);
    free(g->cum_s);
    free(g->limits);
    free(g->cams);
    memset(g, 0, sizeof *g);
}

void em_guide_update(em_guide_t *g, double lat, double lon, float heading, float speed, em_guide_state_t *st) {
    memset(st, 0, sizeof *st);
    em_route_t *R = &g->route;
    if (R->n_pts < 2) return;
    const double M = EM_EARTH_R * EM_DEG2RAD;
    double coslat = cos(lat * EM_DEG2RAD);
    uint32_t from = g->seg > 3 ? g->seg - 3 : 0;
    double best = 1e18, best_t = 0;
    uint32_t best_k = g->seg;
    for (uint32_t k = from; k + 1 < R->n_pts; k++) {
        if (R->dist[k] > g->progress_m + 2500 && k > g->seg + 10) break;
        double ax = (R->lon[k] * 1e-7 - lon) * coslat * M, ay = (R->lat[k] * 1e-7 - lat) * M;
        double bx = (R->lon[k + 1] * 1e-7 - lon) * coslat * M, by = (R->lat[k + 1] * 1e-7 - lat) * M;
        double vx = bx - ax, vy = by - ay, l2 = vx * vx + vy * vy;
        double t = l2 > 0 ? -(ax * vx + ay * vy) / l2 : 0;
        if (t < 0) t = 0;
        if (t > 1) t = 1;
        double px = ax + vx * t, py = ay + vy * t;
        double d = sqrt(px * px + py * py);
        double cost = d;
        if (heading >= 0 && speed > 3 && l2 > 1) {
            double sb = atan2(vx, vy) / EM_DEG2RAD;
            if (fabs(em_angle_diff(heading, sb)) > 100) cost += 50;
        }
        // stay near where we were: going backwards or jumping far ahead is unlikely
        if (R->dist[k + 1] + 30 < g->progress_m) cost += 25;
        float ahead = R->dist[k] - g->progress_m;
        if (ahead > 150) cost += (ahead - 150) * 0.5;
        if (cost < best) {
            best = cost;
            best_k = k;
            best_t = t;
            st->off_route = false;
            g->off_m = (float)d;
        }
    }
    g->seg = best_k;
    float seglen = R->dist[best_k + 1] - R->dist[best_k];
    float prog = R->dist[best_k] + (float)best_t * seglen;
    if (prog > g->progress_m || g->progress_m - prog > 30) g->progress_m = prog;
    st->snap_lat = (R->lat[best_k] + (R->lat[best_k + 1] - R->lat[best_k]) * best_t) * 1e-7;
    st->snap_lon = (R->lon[best_k] + (R->lon[best_k + 1] - R->lon[best_k]) * best_t) * 1e-7;
    st->route_bearing = (float)em_bearing(R->lat[best_k] * 1e-7, R->lon[best_k] * 1e-7, R->lat[best_k + 1] * 1e-7,
                                          R->lon[best_k + 1] * 1e-7);
    float limit = 40 + (speed > 20 ? 15 : 0);
    if (g->off_m > limit) g->off_count++;
    else g->off_count = 0;
    st->off_route = g->off_count >= 3;
    float total = R->dist[R->n_pts - 1];
    st->progress_m = g->progress_m;
    st->remaining_m = total - g->progress_m;
    if (st->remaining_m < 0) st->remaining_m = 0;
    float cs = g->cum_s[best_k] + (g->cum_s[best_k + 1] - g->cum_s[best_k]) * (float)best_t;
    st->remaining_s = g->cum_s[R->n_pts - 1] - cs;
    if (st->remaining_s < 0) st->remaining_s = 0;
    while (g->next < g->nm && g->m[g->next].at_m <= g->progress_m + 3) g->next++;
    if (g->next >= g->nm) g->next = g->nm - 1;
    st->next = g->next;
    for (int k = g->next; k < g->nm && k < g->next + 3; k++) fill_lanes(g, k);
    st->to_next_m = g->m[g->next].at_m - g->progress_m;
    if (st->to_next_m < 0) st->to_next_m = 0;
    if (st->remaining_m < 25 && g->off_m < 60) g->arrived = true;
    st->arrived = g->arrived;
    // Speed limit of the edge under the car.
    uint32_t ei = R->pt_edge[best_k];
    st->limit_mph = (g->limits && ei < R->n_edges) ? g->limits[ei] : 0;
    // Next camera ahead.
    for (int c = 0; c < g->ncams; c++) {
        float d = g->cams[c].at_m - g->progress_m;
        if (d < -10) continue;
        if (d <= 500) {
            st->cam_kind = g->cams[c].kind;
            st->cam_limit_mph = g->cams[c].limit_mph;
            st->cam_dist_m = d < 0 ? 0 : d;
        }
        break;
    }
    // Intermediate stops.
    for (uint32_t v = 0; v < R->n_via; v++) {
        uint32_t vp = R->via_pt[v] < R->n_pts ? R->via_pt[v] : R->n_pts - 1;
        if (R->dist[vp] <= g->progress_m + 25) {
            st->stops_passed = (int)v + 1;
            continue;
        }
        st->to_stop_m = R->dist[vp] - g->progress_m;
        st->to_stop_s = g->cum_s[vp] - cs;
        break;
    }
}

void em_format_distance(float meters, char *out, int len) {
    float miles = meters / 1609.344f;
    if (miles < 0.1f) {
        float ft = meters * 3.28084f;
        int r = ft < 100 ? (int)(lroundf(ft / 10) * 10) : (int)(lroundf(ft / 50) * 50);
        if (r < 10) r = 10;
        snprintf(out, len, "%d ft", r);
    } else if (miles < 10) {
        snprintf(out, len, "%.1f mi", miles);
    } else {
        snprintf(out, len, "%d mi", (int)lroundf(miles));
    }
}

void em_format_duration(float s, char *out, int len) {
    int mins = (int)lroundf(s / 60);
    if (mins < 1) mins = 1;
    if (mins < 60) snprintf(out, len, "%d min", mins);
    else if (mins % 60 == 0) snprintf(out, len, "%d hr", mins / 60);
    else snprintf(out, len, "%d hr %d min", mins / 60, mins % 60);
}

const char *em_maneuver_icon(em_mtype_t t) {
    switch (t) {
        case EM_M_DEPART: return ICON_NAVIGATION;
        case EM_M_STRAIGHT: return ICON_STRAIGHT;
        case EM_M_SLIGHT_LEFT: return ICON_TURN_SLIGHT_LEFT;
        case EM_M_SLIGHT_RIGHT: return ICON_TURN_SLIGHT_RIGHT;
        case EM_M_LEFT: return ICON_TURN_LEFT;
        case EM_M_RIGHT: return ICON_TURN_RIGHT;
        case EM_M_SHARP_LEFT: return ICON_TURN_SHARP_LEFT;
        case EM_M_SHARP_RIGHT: return ICON_TURN_SHARP_RIGHT;
        case EM_M_UTURN: return ICON_U_TURN_LEFT;
        case EM_M_KEEP_LEFT: return ICON_FORK_LEFT;
        case EM_M_KEEP_RIGHT: return ICON_FORK_RIGHT;
        case EM_M_RAMP_LEFT: return ICON_RAMP_LEFT;
        case EM_M_RAMP_RIGHT: return ICON_RAMP_RIGHT;
        case EM_M_MERGE: return ICON_MERGE;
        case EM_M_ROUNDABOUT: return ICON_ROUNDABOUT_RIGHT;
        case EM_M_FERRY: return ICON_DIRECTIONS_BUS;
        case EM_M_ARRIVE: return ICON_FLAG;
        case EM_M_WAYPOINT: return ICON_FLAG;
    }
    return ICON_STRAIGHT;
}
