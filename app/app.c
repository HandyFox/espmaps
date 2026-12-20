// espmaps application logic: data loading, background workers, camera,
// navigation state and the map overlays. The widgets live in ui.c.
#include "app.h"

#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "app_internal.h"
#include "em_geo.h"
#include "em_gps.h"
#include "em_icons.h"
#include "em_io.h"
#include "em_style.h"
#include "em_text.h"

app_t A;

// ------------------------------------------------------------------ utilities

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

// Files in dir ending with ext (or ext + ".000" for split files), sorted.
static int list_files(const char *dir, const char *ext, char ***out) {
    DIR *d = opendir(dir);
    *out = NULL;
    if (!d) return 0;
    int n = 0, cap = 0;
    char **v = NULL;
    struct dirent *e;
    size_t el = strlen(ext);
    while ((e = readdir(d))) {
        const char *nm = e->d_name;
        size_t l = strlen(nm);
        char base[256];
        if (l > el && strcmp(nm + l - el, ext) == 0) {
            snprintf(base, sizeof base, "%s/%s", dir, nm);
        } else if (l > el + 4 && strncmp(nm + l - el - 4, ext, el) == 0 && strcmp(nm + l - 4, ".000") == 0) {
            snprintf(base, sizeof base, "%s/%.*s", dir, (int)(l - 4), nm);
        } else {
            continue;
        }
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            v = realloc(v, sizeof(char *) * cap);
        }
        v[n++] = strdup(base);
    }
    closedir(d);
    qsort(v, n, sizeof(char *), cmp_str);
    *out = v;
    return n;
}

double app_now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

void app_path(char *out, size_t len, const char *rel) { snprintf(out, len, "%s/%s", A.cfg.data_root, rel); }

// ------------------------------------------------------------------ data

static void load_data(void) {
    char dir[300], **files;
    int n;
    app_path(dir, sizeof dir, "maps");
    n = list_files(dir, ".pmtiles", &files);
    // detailed packs first, the world overview last
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) {
            bool world = strstr(files[i], "world") != NULL;
            if (world != (pass == 1) || A.nmaps >= MAX_PACKS) continue;
            em_pmtiles_t *p = em_pmtiles_open(files[i]);
            if (p) A.maps[A.nmaps++] = p;
        }
    }
    for (int i = 0; i < n; i++) free(files[i]);
    free(files);

    app_path(dir, sizeof dir, "search");
    n = list_files(dir, ".emsx", &files);
    for (int i = 0; i < n && A.nsearch < MAX_PACKS; i++) {
        em_search_pack_t *p = em_search_open(files[i]);
        if (!p) continue;
        A.search[A.nsearch] = p;
        A.search_national[A.nsearch] = strstr(files[i], "us-areas") != NULL;
        em_search_bbox(p, A.search_bbox[A.nsearch]);
        A.nsearch++;
    }
    for (int i = 0; i < n; i++) free(files[i]);
    free(files);

    app_path(dir, sizeof dir, "route/us.emrt");
    A.router = em_router_open(dir);
    if (!A.router) {
        app_path(dir, sizeof dir, "route");
        n = list_files(dir, ".emrt", &files);
        if (n > 0) A.router = em_router_open(files[0]);
        for (int i = 0; i < n; i++) free(files[i]);
        free(files);
    }
    if (A.router) {
        A.nroad_cams = em_router_cameras(A.router, &A.road_cams);
        em_guide_set_cameras(A.road_cams, A.nroad_cams);
    }
    app_path(dir, sizeof dir, "user");
    mkdir(dir, 0777);
}

// ------------------------------------------------------------------ settings and history

void app_save_settings(void) {
    char p[300];
    app_path(p, sizeof p, "user/settings.txt");
    FILE *f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "theme=%d\nlat=%.6f\nlon=%.6f\nzoom=%.2f\nsearch_all=%d\navoid=%u\nnav_north_up=%d\n", A.theme,
            em_merc_lat(A.cam.y), em_merc_lon(A.cam.x), A.cam.zoom, A.search_all, A.avoid, A.nav_north_up);
    fclose(f);
}

static void load_settings(void) {
    char p[300], line[128];
    app_path(p, sizeof p, "user/settings.txt");
    FILE *f = fopen(p, "r");
    double lat = 39.8283, lon = -98.5795, zoom = 4;  // middle of the US
    if (f) {
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, "theme=%d", &A.theme) == 1) continue;
            if (sscanf(line, "lat=%lf", &lat) == 1) continue;
            if (sscanf(line, "lon=%lf", &lon) == 1) continue;
            if (sscanf(line, "zoom=%lf", &zoom) == 1) continue;
            int sa;
            unsigned av;
            if (sscanf(line, "search_all=%d", &sa) == 1) A.search_all = sa;
            if (sscanf(line, "avoid=%u", &av) == 1) A.avoid = av & 7u;
            if (sscanf(line, "nav_north_up=%d", &sa) == 1) A.nav_north_up = sa;
        }
        fclose(f);
    }
    A.cam.x = em_merc_x(lon);
    A.cam.y = em_merc_y(lat);
    A.cam.zoom = zoom;
    A.cam.anchor_x = 0.5f;
    A.cam.anchor_y = 0.5f;
}

static void print_hit(FILE *f, const em_hit_t *h) {
    fprintf(f, "%s\t%s\t%s\t%d\t%.7f\t%.7f\t%s\t%s\n", h->name, h->label, h->category, h->kind, h->lat, h->lon, h->phone,
            h->website);
}

// name, label, category, kind, lat, lon[, phone, website]
static bool parse_hit(char **fields, int nf, em_hit_t *h) {
    if (nf < 6) return false;
    memset(h, 0, sizeof *h);
    snprintf(h->name, sizeof h->name, "%s", fields[0]);
    snprintf(h->label, sizeof h->label, "%s", fields[1]);
    snprintf(h->category, sizeof h->category, "%s", fields[2]);
    h->kind = (uint8_t)atoi(fields[3]);
    h->lat = atof(fields[4]);
    h->lon = atof(fields[5]);
    if (nf > 6) snprintf(h->phone, sizeof h->phone, "%s", fields[6]);
    if (nf > 7) snprintf(h->website, sizeof h->website, "%s", fields[7]);
    h->pack = -1;
    return true;
}

static int split_tabs(char *line, char **fields, int max) {
    int nf = 0;
    char *s = line, *t;
    while (nf < max && (t = strsep(&s, "\t\n"))) fields[nf++] = t;
    if (nf && !fields[nf - 1][0]) nf--;  // trailing newline
    return nf;
}

static bool same_place(const em_hit_t *a, const em_hit_t *b) {
    return strcmp(a->name, b->name) == 0 && fabs(a->lat - b->lat) < 1e-4 && fabs(a->lon - b->lon) < 1e-4;
}

static void save_history(void) {
    char p[300];
    app_path(p, sizeof p, "user/history.tsv");
    FILE *f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < A.nhistory; i++) print_hit(f, &A.history[i]);
    fclose(f);
}

void app_history_add(const em_hit_t *h) {
    // most recent first, no duplicates
    for (int i = 0; i < A.nhistory; i++) {
        if (same_place(&A.history[i], h)) {
            memmove(&A.history[i], &A.history[i + 1], sizeof(em_hit_t) * (A.nhistory - i - 1));
            A.nhistory--;
            break;
        }
    }
    if (A.nhistory == MAX_HISTORY) A.nhistory--;
    memmove(&A.history[1], &A.history[0], sizeof(em_hit_t) * A.nhistory);
    A.history[0] = *h;
    A.nhistory++;
    save_history();
}

void app_history_clear(void) {
    A.nhistory = 0;
    char p[300];
    app_path(p, sizeof p, "user/history.tsv");
    remove(p);
}

static void load_history(void) {
    char p[300], line[768];
    app_path(p, sizeof p, "user/history.tsv");
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (A.nhistory < MAX_HISTORY && fgets(line, sizeof line, f)) {
        char *fields[8];
        int nf = split_tabs(line, fields, 8);
        em_hit_t h;
        if (parse_hit(fields, nf, &h)) A.history[A.nhistory++] = h;
    }
    fclose(f);
}

// ------------------------------------------------------------------ saved places

static void save_saved(void) {
    char p[300];
    app_path(p, sizeof p, "user/saved.tsv");
    FILE *f = fopen(p, "w");
    if (!f) return;
    static const char *tags[] = {"star", "home", "work"};
    for (int i = 0; i < A.nsaved; i++) {
        fprintf(f, "%s\t", tags[A.saved[i].tag]);
        print_hit(f, &A.saved[i].h);
    }
    fclose(f);
}

static void load_saved(void) {
    char p[300], line[768];
    app_path(p, sizeof p, "user/saved.tsv");
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (A.nsaved < MAX_SAVED && fgets(line, sizeof line, f)) {
        char *fields[9];
        int nf = split_tabs(line, fields, 9);
        if (nf < 7) continue;
        saved_t sv;
        sv.tag = strcmp(fields[0], "home") == 0 ? SAVED_HOME : strcmp(fields[0], "work") == 0 ? SAVED_WORK : SAVED_STAR;
        if (parse_hit(fields + 1, nf - 1, &sv.h)) A.saved[A.nsaved++] = sv;
    }
    fclose(f);
}

int app_saved_find(const em_hit_t *h, int tag) {
    for (int i = 0; i < A.nsaved; i++)
        if ((tag < 0 || A.saved[i].tag == tag) && same_place(&A.saved[i].h, h)) return i;
    return -1;
}

const saved_t *app_saved_tagged(int tag) {
    for (int i = 0; i < A.nsaved; i++)
        if (A.saved[i].tag == tag) return &A.saved[i];
    return NULL;
}

void app_saved_remove(int i) {
    if (i < 0 || i >= A.nsaved) return;
    memmove(&A.saved[i], &A.saved[i + 1], sizeof(saved_t) * (A.nsaved - i - 1));
    A.nsaved--;
    save_saved();
}

void app_saved_set(const em_hit_t *h, int tag) {
    if (tag == SAVED_STAR) {
        int i = app_saved_find(h, SAVED_STAR);
        if (i >= 0) {
            app_saved_remove(i);
            return;
        }
    } else {
        // one home, one work
        for (int i = A.nsaved - 1; i >= 0; i--)
            if (A.saved[i].tag == tag) {
                memmove(&A.saved[i], &A.saved[i + 1], sizeof(saved_t) * (A.nsaved - i - 1));
                A.nsaved--;
            }
    }
    if (A.nsaved == MAX_SAVED) return;
    A.saved[A.nsaved].h = *h;
    A.saved[A.nsaved].tag = tag;
    A.nsaved++;
    save_saved();
}

// ------------------------------------------------------------------ trip computer

static void save_trip(void) {
    char p[300];
    app_path(p, sizeof p, "user/trip.txt");
    FILE *f = fopen(p, "w");
    if (!f) return;
    fprintf(f, "dist_m=%.1f\ndrive_s=%.1f\nmax_mps=%.2f\nodo_m=%.1f\n", A.trip.dist_m, A.trip.drive_s, A.trip.max_mps,
            A.trip.odo_m);
    fclose(f);
    A.trip.dirty = false;
    A.trip.last_save = app_now_s();
}

static void load_trip(void) {
    char p[300], line[96];
    app_path(p, sizeof p, "user/trip.txt");
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        if (sscanf(line, "dist_m=%lf", &A.trip.dist_m) == 1) continue;
        if (sscanf(line, "drive_s=%lf", &A.trip.drive_s) == 1) continue;
        if (sscanf(line, "max_mps=%lf", &A.trip.max_mps) == 1) continue;
        sscanf(line, "odo_m=%lf", &A.trip.odo_m);
    }
    fclose(f);
}

void app_trip_reset(void) {
    A.trip.dist_m = 0;
    A.trip.drive_s = 0;
    A.trip.max_mps = 0;
    save_trip();
}

// Adds the distance since the previous fix (moving, plausible jumps only).
// Time comes from the device clock: GPS times are whole seconds, too coarse
// at 5 fixes a second.
static void trip_update(const em_fix_t *f) {
    em_fix_t *p = &A.trip.last;
    double now = app_now_s();
    if (p->valid && f->valid) {
        double dt = now - A.trip.last_t;
        double d = em_haversine_m(p->lat, p->lon, f->lat, f->lon);
        bool moving = f->speed_mps > 1.0f;
        if (moving && dt > 0 && dt < 10 && d < 70 * dt + 20) {
            A.trip.dist_m += d;
            A.trip.odo_m += d;
            A.trip.drive_s += dt;
            if (f->speed_mps > A.trip.max_mps && f->speed_mps < 90) A.trip.max_mps = f->speed_mps;
            A.trip.dirty = true;
        }
    }
    if (f->valid) {
        if (f->speed_mps > 1.0f || !p->valid) *p = *f;  // parked: keep the point
        A.trip.last_t = now;
    }
}

// ------------------------------------------------------------------ workers

static void *tile_worker(void *arg) {
    em_tile_ctx_t *ctx = em_tile_ctx_new();
    (void)arg;
    for (;;) {
        if (em_map_work(A.map, ctx)) {
            A.tiles_dirty = true;
        } else {
            usleep(6000);
        }
    }
    return NULL;
}

// Search packs worth reading near a point: states around it, plus the national areas.
static int packs_near(double lat, double lon, em_search_pack_t **out) {
    int n = 0;
    for (int i = 0; i < A.nsearch; i++) {
        if (A.search_national[i] || A.search_all) {
            out[n++] = A.search[i];
            continue;
        }
        double *b = A.search_bbox[i];
        double m = 0.6;  // ~60 km around
        if (lat >= b[0] - m && lat <= b[2] + m && lon >= b[1] - m && lon <= b[3] + m) out[n++] = A.search[i];
    }
    return n;
}

static void run_job(job_t *j) {
    if (j->type == JOB_SEARCH) {
        em_search_pack_t *packs[MAX_PACKS];
        int np = packs_near(j->lat, j->lon, packs);
        em_query_opts_t o = {.has_near = true, .near_lat = j->lat, .near_lon = j->lon, .limit = MAX_RESULTS};
        j->nresults = em_search(packs, np, j->text, &o, j->results, MAX_RESULTS);
        // Nothing nearby matches every word ("golden gate bridge" from DC): look in
        // every state, list the complete matches first, then the nearby partial ones.
        bool complete = false;
        for (int i = 0; i < j->nresults && i < 5; i++)
            if (j->results[i].complete) complete = true;
        if (!complete && !A.search_all && np < A.nsearch) {
            static em_hit_t far[MAX_RESULTS];
            int nf = em_search(A.search, A.nsearch, j->text, &o, far, MAX_RESULTS);
            static em_hit_t merged[MAX_RESULTS];
            int nm = 0;
            for (int i = 0; i < nf && nm < MAX_RESULTS; i++)
                if (far[i].complete) merged[nm++] = far[i];
            if (nm > 0) {
                for (int i = 0; i < j->nresults && nm < MAX_RESULTS; i++) {
                    bool dup = false;
                    for (int k = 0; k < nm && !dup; k++)
                        dup = merged[k].lat == j->results[i].lat && merged[k].lon == j->results[i].lon &&
                              strcmp(merged[k].name, j->results[i].name) == 0;
                    if (!dup) merged[nm++] = j->results[i];
                }
                memcpy(j->results, merged, sizeof(em_hit_t) * nm);
                j->nresults = nm;
            }
        }
    } else if (j->type == JOB_ROUTE) {
        j->ok = false;
        if (!A.router) {
            snprintf(j->error, sizeof j->error, "No routing data on the SD card");
            return;
        }
        em_router_set_avoid(A.router, j->avoid);
        em_snap_t pts[MAX_TRIP_STOPS + 2];
        int np = 0;
        em_snap_opts_t of = {.heading = j->heading, .destination = false, .max_m = 300};
        em_snap_opts_t ot = {.heading = -1, .destination = true, .max_m = 3000};
        if (!em_router_snap(A.router, j->lat, j->lon, &of, &pts[np])) {
            of.max_m = 3000;
            of.heading = -1;
            if (!em_router_snap(A.router, j->lat, j->lon, &of, &pts[np])) {
                snprintf(j->error, sizeof j->error, "You're not near a road");
                return;
            }
        }
        np++;
        for (int i = 0; i < j->nstops && i < MAX_TRIP_STOPS; i++) {
            if (!em_router_snap(A.router, j->stop_lat[i], j->stop_lon[i], &ot, &pts[np])) {
                snprintf(j->error, sizeof j->error, "Stop %d isn't near a road", i + 1);
                return;
            }
            np++;
        }
        if (!em_router_snap(A.router, j->lat2, j->lon2, &ot, &pts[np])) {
            snprintf(j->error, sizeof j->error, "The destination isn't near a road");
            return;
        }
        np++;
        em_route_t rt;
        double t0 = app_now_s();
        bool ok = np > 2 ? em_router_route_via(A.router, pts, np, &rt) : em_router_route(A.router, &pts[0], &pts[1], &rt);
        if (!ok) {
            snprintf(j->error, sizeof j->error,
                     j->avoid ? "No route found with these avoid options" : "No route found");
            return;
        }
        em_route_t alts[MAX_ROUTES - 1];
        int na = 0;  // alternatives come from a follow-up job (JOB_ALTS)
        j->elapsed = app_now_s() - t0;
        j->guide = calloc(1, sizeof(em_guide_t));
        if (!em_guide_init(j->guide, A.router, &rt)) {
            free(j->guide);
            j->guide = NULL;
            for (int i = 0; i < na; i++) em_route_free(&alts[i]);
            snprintf(j->error, sizeof j->error, "No route found");
            return;
        }
        j->nalts = 0;
        for (int i = 0; i < na; i++) {
            em_guide_t *g = calloc(1, sizeof(em_guide_t));
            if (g && em_guide_init(g, A.router, &alts[i])) {
                j->alts[j->nalts++] = g;
            } else {
                if (g) em_guide_free(g);
                free(g);
                em_route_free(&alts[i]);
            }
        }
        j->ok = true;
    } else if (j->type == JOB_ALTS) {
        j->ok = false;
        j->nalts = 0;
        if (A.router && j->main_edges) {
            em_router_set_avoid(A.router, j->avoid);
            em_snap_t a, b;
            em_snap_opts_t of = {.heading = j->heading, .destination = false, .max_m = 300};
            em_snap_opts_t ot = {.heading = -1, .destination = true, .max_m = 3000};
            bool sa = em_router_snap(A.router, j->lat, j->lon, &of, &a);
            if (!sa) {
                of.max_m = 3000;
                of.heading = -1;
                sa = em_router_snap(A.router, j->lat, j->lon, &of, &a);
            }
            if (sa && em_router_snap(A.router, j->lat2, j->lon2, &ot, &b)) {
                em_route_t main = {.n_edges = j->n_main_edges, .edges = j->main_edges};
                em_route_t alts[MAX_ROUTES - 1];
                int na = em_router_alternatives(A.router, &a, &b, &main, alts, MAX_ROUTES - 1);
                for (int i = 0; i < na; i++) {
                    em_guide_t *g = calloc(1, sizeof(em_guide_t));
                    if (g && em_guide_init(g, A.router, &alts[i])) {
                        j->alts[j->nalts++] = g;
                    } else {
                        if (g) em_guide_free(g);
                        free(g);
                        em_route_free(&alts[i]);
                    }
                }
                j->ok = true;
            }
        }
        free(j->main_edges);
        j->main_edges = NULL;
    } else if (j->type == JOB_WHATSHERE) {
        j->text[0] = 0;
        if (A.router) {
            em_snap_t s;
            em_snap_opts_t o = {.heading = -1, .destination = true, .max_m = 400};
            if (em_router_snap(A.router, j->lat, j->lon, &o, &s)) {
                em_edge_t e;
                em_router_edge(A.router, s.edge, &e);
                char st[64], ref[32];
                em_router_name(A.router, e.name, st, sizeof st, ref, sizeof ref, NULL, 0);
                snprintf(j->text, sizeof j->text, "%s", st[0] ? st : ref);
            }
        }
    }
}

static void free_guide(em_guide_t *g) {
    if (!g) return;
    em_guide_free(g);
    free(g);
}

static void job_drop_guides(job_t *j) {
    free_guide(j->guide);
    j->guide = NULL;
    for (int i = 0; i < j->nalts; i++) free_guide(j->alts[i]);
    j->nalts = 0;
}

static void *job_worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&A.job_lock);
        while (!A.job_pending) pthread_cond_wait(&A.job_cond, &A.job_lock);
        job_t j = A.job_next;
        A.job_pending = false;
        A.job_running = true;
        pthread_mutex_unlock(&A.job_lock);
        run_job(&j);
        pthread_mutex_lock(&A.job_lock);
        if (A.job_has_result) {  // never collected: drop it
            job_drop_guides(&A.job_result);
        }
        A.job_result = j;
        A.job_has_result = true;
        A.job_running = false;
        pthread_mutex_unlock(&A.job_lock);
    }
    return NULL;
}

void app_submit(const job_t *j) {
    static uint32_t seq;
    pthread_mutex_lock(&A.job_lock);
    if (A.job_pending && A.job_next.main_edges) free(A.job_next.main_edges);  // replaced before it ran
    A.job_next = *j;
    A.job_next.seq = ++seq;
    A.job_pending = true;
    pthread_cond_signal(&A.job_cond);
    pthread_mutex_unlock(&A.job_lock);
    if (!A.threads) {
        // run inline (simulator without threads)
        pthread_mutex_lock(&A.job_lock);
        job_t jj = A.job_next;
        A.job_pending = false;
        pthread_mutex_unlock(&A.job_lock);
        run_job(&jj);
        A.job_result = jj;
        A.job_has_result = true;
    }
}

// ------------------------------------------------------------------ GPS

void app_gps_feed(const char *data, int len) {
    pthread_mutex_lock(&A.gps_lock);
    if (em_nmea_feed(&A.nmea, data, len)) {
        A.gps_new = A.nmea.fix;
        A.gps_has_new = true;
    }
    A.gps_bytes += len;
    pthread_mutex_unlock(&A.gps_lock);
}

void app_debug_fix(double lat, double lon, float heading, float speed) {
    pthread_mutex_lock(&A.gps_lock);
    em_fix_t f = {.valid = true, .lat = lat, .lon = lon, .heading = heading, .speed_mps = speed, .sats = 12, .hdop = 0.8f};
    f.unix_time = A.debug_time ? A.debug_time : 0;
    A.gps_new = f;
    A.gps_has_new = true;
    pthread_mutex_unlock(&A.gps_lock);
}

static void on_fix(const em_fix_t *f) {
    bool had = A.fix.valid;
    A.fix = *f;
    A.fix_time = app_now_s();
    if (f->heading >= 0 && f->speed_mps > 1.5f) A.heading = f->heading;
    if (f->unix_time) A.utc = f->unix_time;
    if (f->valid && !had) {
        // first fix: jump there
        if (A.follow || A.cam.zoom < 6) {
            A.follow = true;
            if (A.cam.zoom < 14) A.cam.zoom = 15;
        }
    }
    trip_update(f);
    if (A.nav.active && f->valid) {
        em_guide_state_t st;
        em_guide_update(A.nav.guide, f->lat, f->lon, f->speed_mps > 2 ? f->heading : -1, f->speed_mps, &st);
        A.nav.st = st;
        A.nav.have_state = true;
        int reached = A.nav.stops_base + st.stops_passed;
        if (reached > A.nav.stops_seen && reached <= A.nav.nstops) {
            A.nav.stops_seen = reached;
            snprintf(A.nav.stop_msg, sizeof A.nav.stop_msg, "Arrived at %s", A.nav.stops[reached - 1].name);
            A.nav.stop_msg_until = app_now_s() + 8;
        }
        if (st.off_route && !A.nav.rerouting && !st.arrived) {
            A.nav.rerouting = true;
            // Reroute through the stops not reached yet.
            A.nav.stops_base = reached;
            job_t j = {.type = JOB_ROUTE, .lat = f->lat, .lon = f->lon, .heading = f->speed_mps > 2 ? f->heading : -1,
                       .lat2 = A.nav.dest.lat, .lon2 = A.nav.dest.lon, .reroute = true, .avoid = A.avoid};
            for (int i = reached; i < A.nav.nstops; i++) {
                j.stop_lat[j.nstops] = A.nav.stops[i].lat;
                j.stop_lon[j.nstops] = A.nav.stops[i].lon;
                j.nstops++;
            }
            app_submit(&j);
        }
        if (st.arrived && !A.nav.arrived) {
            A.nav.arrived = true;
            ui_nav_arrived();
        }
    }
    A.overlay_dirty = true;
}

// Position now, extrapolated from the last fix (smooth motion between fixes).
bool app_position(double *lat, double *lon, float *heading) {
    if (!A.fix.valid) return false;
    double dt = app_now_s() - A.fix_time;
    if (dt > 1.5) dt = 1.5;
    double la = A.fix.lat, lo = A.fix.lon;
    if (A.nav.active && A.nav.have_state && !A.nav.st.off_route) {
        la = A.nav.st.snap_lat;
        lo = A.nav.st.snap_lon;
    }
    if (A.fix.speed_mps > 1.5f && A.fix.heading >= 0) {
        double d = A.fix.speed_mps * dt;
        double h = A.fix.heading * EM_DEG2RAD;
        la += d * cos(h) / 111195.0;
        lo += d * sin(h) / (111195.0 * cos(la * EM_DEG2RAD));
    }
    *lat = la;
    *lon = lo;
    if (heading) *heading = A.heading;
    return true;
}

// ------------------------------------------------------------------ camera

void app_camera_fly(double lat, double lon, double zoom) {
    A.anim.active = true;
    A.anim.t0 = app_now_s();
    A.anim.dur = 0.6;
    A.anim.from = A.cam;
    A.anim.to = A.cam;
    A.anim.to.x = em_merc_x(lon);
    A.anim.to.y = em_merc_y(lat);
    A.anim.to.zoom = zoom;
    A.follow = false;
}

// Fits a box into the part of the screen right of the side panel.
void app_camera_fit(double lat0, double lon0, double lat1, double lon1, int left_px) {
    double x0 = em_merc_x(fmin(lon0, lon1)), x1 = em_merc_x(fmax(lon0, lon1));
    double y0 = em_merc_y(fmax(lat0, lat1)), y1 = em_merc_y(fmin(lat0, lat1));
    double vw = A.cfg.width - left_px - 80, vh = A.cfg.height - 120;
    double dx = fmax(x1 - x0, 1e-7), dy = fmax(y1 - y0, 1e-7);
    double z = fmin(log2(vw / (dx * 256)), log2(vh / (dy * 256)));
    if (z > 17) z = 17;
    em_camera_t to = A.cam;
    to.zoom = floor(z * 2) / 2;
    to.bearing = 0;
    // center the box in the free area
    double W = 256 * pow(2, to.zoom);
    double cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    double shift_px = left_px / 2.0;
    to.x = cx - shift_px / W;
    to.y = cy;
    to.anchor_x = 0.5f;
    to.anchor_y = 0.5f;
    A.anim.active = true;
    A.anim.t0 = app_now_s();
    A.anim.dur = 0.7;
    A.anim.from = A.cam;
    A.anim.to = to;
    A.follow = false;
}

static double ease(double t) { return t < 0 ? 0 : t > 1 ? 1 : t * t * (3 - 2 * t); }

static double lerp_angle(double a, double b, double t) { return a + em_angle_diff(a, b) * t; }

static void update_camera(void) {
    double now = app_now_s();
    if (A.anim.active) {
        double t = ease((now - A.anim.t0) / A.anim.dur);
        A.cam.x = A.anim.from.x + (A.anim.to.x - A.anim.from.x) * t;
        A.cam.y = A.anim.from.y + (A.anim.to.y - A.anim.from.y) * t;
        A.cam.zoom = A.anim.from.zoom + (A.anim.to.zoom - A.anim.from.zoom) * t;
        A.cam.bearing = lerp_angle(A.anim.from.bearing, A.anim.to.bearing, t);
        A.cam.anchor_x = A.anim.from.anchor_x + (A.anim.to.anchor_x - A.anim.from.anchor_x) * (float)t;
        A.cam.anchor_y = A.anim.from.anchor_y + (A.anim.to.anchor_y - A.anim.from.anchor_y) * (float)t;
        if (now - A.anim.t0 >= A.anim.dur) A.anim.active = false;
        return;
    }
    // fling
    if (A.fling.active) {
        double dt = now - A.fling.t;
        A.fling.t = now;
        double W = 256 * pow(2, A.cam.zoom);
        double b = A.cam.bearing * EM_DEG2RAD;
        double vx = A.fling.vx, vy = A.fling.vy;
        double dx = vx * cos(b) - vy * sin(b), dy = vx * sin(b) + vy * cos(b);
        A.cam.x -= dx * dt / W;
        A.cam.y -= dy * dt / W;
        double decay = exp(-dt * 4.0);
        A.fling.vx *= decay;
        A.fling.vy *= decay;
        if (hypot(A.fling.vx, A.fling.vy) < 20) A.fling.active = false;
    }
    if (!A.follow) return;
    double lat, lon;
    float heading;
    if (!app_position(&lat, &lon, &heading)) return;
    em_camera_t to = A.cam;
    to.x = em_merc_x(lon);
    to.y = em_merc_y(lat);
    if (A.nav.active) {
        float sp = A.fix.speed_mps;
        double z = sp < 9 ? 17 : sp < 18 ? 16.5 : sp < 27 ? 16 : 15.5;
        if (A.nav.have_state && A.nav.st.to_next_m < 250 && sp < 27) z = fmax(z, 16.5);
        to.zoom = A.cam.zoom + (z - A.cam.zoom) * 0.03;
        to.bearing = A.heading_up ? heading : 0;
        // heading-up: the car low, to see ahead; north-up: ahead can be anywhere
        to.anchor_y = A.heading_up ? 0.70f : 0.55f;
        to.anchor_x = 0.62f;
    } else {
        to.bearing = A.heading_up ? heading : 0;
        to.anchor_x = 0.5f;
        to.anchor_y = 0.5f;
    }
    double k = 0.35;
    A.cam.x += (to.x - A.cam.x) * k;
    A.cam.y += (to.y - A.cam.y) * k;
    A.cam.zoom = to.zoom;
    A.cam.bearing = lerp_angle(A.cam.bearing, to.bearing, 0.25);
    A.cam.anchor_x += (to.anchor_x - A.cam.anchor_x) * 0.15f;
    A.cam.anchor_y += (to.anchor_y - A.cam.anchor_y) * 0.15f;
}

// ------------------------------------------------------------------ overlays

static void project_line(const em_camera_t *cam, const int32_t *lat, const int32_t *lon, uint32_t from, uint32_t n,
                         float *sx, float *sy, uint32_t *count, uint32_t max) {
    uint32_t c = 0;
    float px = -1e9f, py = -1e9f;
    for (uint32_t i = from; i < n && c < max; i++) {
        float x, y;
        em_map_to_screen(cam, A.cfg.width, A.cfg.height, em_merc_x(lon[i] * 1e-7), em_merc_y(lat[i] * 1e-7), &x, &y);
        if (c > 0 && i + 1 < n && fabsf(x - px) < 1.5f && fabsf(y - py) < 1.5f) continue;
        sx[c] = x;
        sy[c] = y;
        px = x;
        py = y;
        c++;
    }
    *count = c;
}

static void draw_line(em_canvas_t *c, const em_camera_t *cam, const em_guide_t *g, uint16_t casing, uint16_t fill,
                      float w) {
    em_raster_t *R = em_map_raster(A.map);
    static float *sx, *sy;
    static uint32_t cap;
    if (cap < g->route.n_pts + 2) {
        cap = g->route.n_pts + 2;
        sx = realloc(sx, sizeof(float) * cap);
        sy = realloc(sy, sizeof(float) * cap);
    }
    uint32_t n;
    project_line(cam, g->route.lat, g->route.lon, 0, g->route.n_pts, sx, sy, &n, cap);
    em_raster_begin(R, c->w, c->h);
    em_raster_stroke(R, sx, sy, (int)n, w + 3);
    em_raster_fill(R, c, 0, 0, casing, 255);
    em_raster_begin(R, c->w, c->h);
    em_raster_stroke(R, sx, sy, (int)n, w);
    em_raster_fill(R, c, 0, 0, fill, 255);
}

static void draw_route(void *ctx, em_canvas_t *c, const em_camera_t *cam) {
    (void)ctx;
    em_guide_t *g = A.nav.active ? A.nav.guide : A.preview;
    if (!g || g->route.n_pts < 2) return;
    const em_palette_t *P = em_style_palette(em_map_night(A.map));
    em_raster_t *R = em_map_raster(A.map);
    float w = (float)fmax(5, fmin(14, (cam->zoom - 9) * 1.4));
    if (!A.nav.active) {
        // other route options in gray, under the chosen one
        bool night = em_map_night(A.map);
        for (int i = 0; i < A.nroutes; i++)
            if (A.routes[i] && A.routes[i] != g)
                draw_line(c, cam, A.routes[i], em_hex(night ? 0x3C4043 : 0x9AA5B1), em_hex(night ? 0x7C8691 : 0xBCC6D0),
                          w);
    }
    static float *sx, *sy;
    static uint32_t cap;
    if (cap < g->route.n_pts + 2) {
        cap = g->route.n_pts + 2;
        sx = realloc(sx, sizeof(float) * cap);
        sy = realloc(sy, sizeof(float) * cap);
    }
    uint32_t from = A.nav.active ? g->seg : 0;
    uint32_t n;
    project_line(cam, g->route.lat, g->route.lon, from, g->route.n_pts, sx, sy, &n, cap);
    if (A.nav.active && A.nav.have_state && n > 0) {
        // start at the car
        float x, y;
        em_map_to_screen(cam, A.cfg.width, A.cfg.height, em_merc_x(A.nav.st.snap_lon), em_merc_y(A.nav.st.snap_lat), &x, &y);
        sx[0] = x;
        sy[0] = y;
    }
    // draw in chunks (the rasterizer works on the whole screen)
    em_raster_begin(R, c->w, c->h);
    em_raster_stroke(R, sx, sy, (int)n, w + 3);
    em_raster_fill(R, c, 0, 0, P->route_case, 255);
    em_raster_begin(R, c->w, c->h);
    em_raster_stroke(R, sx, sy, (int)n, w);
    em_raster_fill(R, c, 0, 0, P->route, 255);
    // direction chevrons are left out: Google draws a plain line
    // intermediate stops: white dots with a dark ring
    for (uint32_t v = 0; v < g->route.n_via; v++) {
        uint32_t k = g->route.via_pt[v];
        if (k >= g->route.n_pts) continue;
        float x, y;
        em_map_to_screen(cam, c->w, c->h, em_merc_x(g->route.lon[k] * 1e-7), em_merc_y(g->route.lat[k] * 1e-7), &x, &y);
        em_raster_begin(R, c->w, c->h);
        em_raster_circle(R, x, y, 10);
        em_raster_fill(R, c, 0, 0, em_hex(0x3C4043), 255);
        em_raster_begin(R, c->w, c->h);
        em_raster_circle(R, x, y, 7);
        em_raster_fill(R, c, 0, 0, em_hex(0xFFFFFF), 255);
    }
}

static void draw_pin(em_canvas_t *c, em_raster_t *R, float x, float y, uint16_t color) {
    // Google-style red pin: a teardrop with a dark dot
    float r = 11;
    float cx = x, cy = y - 26;
    em_raster_begin(R, c->w, c->h);
    em_raster_circle(R, cx, cy + 1.5f, r + 1.5f);
    float tx[3] = {cx - r * 0.72f, cx + r * 0.72f, x}, ty[3] = {cy + r * 0.75f, cy + r * 0.75f, y + 1};
    em_raster_poly(R, tx, ty, 3);
    em_raster_fill(R, c, 0, 0, em_hex(0x000000), 50);
    em_raster_begin(R, c->w, c->h);
    em_raster_circle(R, cx, cy, r);
    float ux[3] = {cx - r * 0.72f, cx + r * 0.72f, x}, uy[3] = {cy + r * 0.72f, cy + r * 0.72f, y};
    em_raster_poly(R, ux, uy, 3);
    em_raster_fill(R, c, 0, 0, color, 255);
    em_raster_begin(R, c->w, c->h);
    em_raster_circle(R, cx, cy, 4);
    em_raster_fill(R, c, 0, 0, em_hex(0x8C1E16), 255);
}

static void draw_markers(void *ctx, em_canvas_t *c, const em_camera_t *cam) {
    (void)ctx;
    const em_palette_t *P = em_style_palette(em_map_night(A.map));
    em_raster_t *R = em_map_raster(A.map);
    float x, y;
    // search results as small red dots
    if (A.show_results) {
        for (int i = 0; i < A.nresults; i++) {
            if (A.place_open && i == A.place_index) continue;
            em_map_to_screen(cam, c->w, c->h, em_merc_x(A.results[i].lon), em_merc_y(A.results[i].lat), &x, &y);
            em_raster_begin(R, c->w, c->h);
            em_raster_circle(R, x, y, 7.5f);
            em_raster_fill(R, c, 0, 0, em_hex(0xFFFFFF), 255);
            em_raster_begin(R, c->w, c->h);
            em_raster_circle(R, x, y, 5.5f);
            em_raster_fill(R, c, 0, 0, em_hex(0xEA4335), 255);
        }
    }
    // selected place / destination pin
    if (A.place_open || A.preview || A.nav.active) {
        const em_hit_t *h = A.nav.active ? &A.nav.dest : &A.place;
        em_map_to_screen(cam, c->w, c->h, em_merc_x(h->lon), em_merc_y(h->lat), &x, &y);
        draw_pin(c, R, x, y, em_hex(0xEA4335));
    }
    // my position
    double lat, lon;
    float heading;
    if (app_position(&lat, &lon, &heading)) {
        em_map_to_screen(cam, c->w, c->h, em_merc_x(lon), em_merc_y(lat), &x, &y);
        bool stale = app_now_s() - A.fix_time > 5;
        uint16_t blue = stale ? em_hex(0x9AA0A6) : P->puck;
        if (A.nav.active) {
            // navigation arrow, pointing along the heading on screen
            float a = (float)((heading - cam->bearing) * EM_DEG2RAD);
            float ca = cosf(a), sa = sinf(a);
            float px[4] = {0, 13, 0, -13}, py[4] = {-17, 14, 7, 14};
            float qx[4], qy[4];
            for (int i = 0; i < 4; i++) {
                qx[i] = x + px[i] * ca - py[i] * sa;
                qy[i] = y + px[i] * sa + py[i] * ca;
            }
            em_raster_begin(R, c->w, c->h);
            em_raster_circle(R, x, y, 24);
            em_raster_fill(R, c, 0, 0, em_hex(0xFFFFFF), 230);
            em_raster_begin(R, c->w, c->h);
            em_raster_stroke(R, qx, qy, 4, 4);
            em_raster_poly(R, qx, qy, 4);
            em_raster_fill(R, c, 0, 0, blue, 255);
        } else {
            // accuracy halo, heading beam, dot with a white ring
            float mpp = (float)em_map_meters_per_px(cam);
            float acc = (A.fix.hdop > 0 ? A.fix.hdop : 1) * 5 / mpp;
            if (acc > 14 && acc < 300) {
                em_raster_begin(R, c->w, c->h);
                em_raster_circle(R, x, y, acc);
                em_raster_fill(R, c, 0, 0, blue, 40);
            }
            if (A.fix.speed_mps > 1.5f || A.heading_up) {
                float a = (float)((heading - cam->bearing) * EM_DEG2RAD);
                float bx[3] = {x, x + 34 * sinf(a - 0.45f), x + 34 * sinf(a + 0.45f)};
                float by[3] = {y, y - 34 * cosf(a - 0.45f), y - 34 * cosf(a + 0.45f)};
                em_raster_begin(R, c->w, c->h);
                em_raster_poly(R, bx, by, 3);
                em_raster_fill(R, c, 0, 0, blue, 70);
            }
            em_raster_begin(R, c->w, c->h);
            em_raster_circle(R, x, y, 11);
            em_raster_fill(R, c, 0, 0, em_hex(0xFFFFFF), 255);
            em_raster_begin(R, c->w, c->h);
            em_raster_circle(R, x, y, 8);
            em_raster_fill(R, c, 0, 0, blue, 255);
        }
    }
}

void app_redraw_map(void) {
    em_canvas_t c = {A.mapbuf, A.cfg.width, A.cfg.height, A.cfg.width};
    em_map_draw(A.map, &A.cam, &c, draw_route, draw_markers, NULL);
    A.drawn_cam = A.cam;
    ui_map_updated();
}

// ------------------------------------------------------------------ theme

static void update_theme(bool force) {
    bool night;
    if (A.theme == THEME_DAY) night = false;
    else if (A.theme == THEME_NIGHT) night = true;
    else {
        night = false;
        if (A.utc && A.fix.valid) night = em_sun_altitude(A.utc, A.fix.lat, A.fix.lon) < -3;
    }
    if (night != A.night || force) {
        A.night = night;
        em_map_set_night(A.map, night);
        ui_apply_theme();
        A.overlay_dirty = true;
    }
}

void app_set_theme(int theme) {
    A.theme = theme;
    update_theme(true);
    app_save_settings();
}

// ------------------------------------------------------------------ navigation

void app_routes_set(em_guide_t **gs, int n) {
    for (int i = 0; i < A.nroutes; i++) free_guide(A.routes[i]);
    A.nroutes = 0;
    for (int i = 0; i < n && i < MAX_ROUTES; i++)
        if (gs[i]) A.routes[A.nroutes++] = gs[i];
    A.route_choice = 0;
    A.preview = A.nroutes ? A.routes[0] : NULL;
    A.overlay_dirty = true;
}

void app_preview_set(em_guide_t *g) { app_routes_set(&g, g ? 1 : 0); }

void app_route_choose(int i) {
    if (i < 0 || i >= A.nroutes) return;
    A.route_choice = i;
    A.preview = A.routes[i];
    A.overlay_dirty = true;
}

void app_route_request(double dest_lat, double dest_lon, bool want_alts) {
    double lat, lon;
    float heading = -1;
    if (!app_position(&lat, &lon, &heading)) {
        lat = em_merc_lat(A.cam.y);
        lon = em_merc_lon(A.cam.x);
        heading = -1;
    }
    job_t j = {.type = JOB_ROUTE, .lat = lat, .lon = lon, .heading = A.fix.speed_mps > 2 ? heading : -1,
               .lat2 = dest_lat, .lon2 = dest_lon, .avoid = A.avoid, .want_alts = want_alts};
    for (int i = 0; i < A.nstops; i++) {
        j.stop_lat[i] = A.stops[i].lat;
        j.stop_lon[i] = A.stops[i].lon;
    }
    j.nstops = A.nstops;
    app_submit(&j);
}

// Alternatives after the best route is on screen (plain trips up to ~500 km;
// longer ones take too long on the card to be worth it).
void app_request_alternatives(const job_t *rj) {
    if (!A.preview || rj->nstops > 0 || A.preview->route.total_m > 500000) return;
    job_t j = {.type = JOB_ALTS, .lat = rj->lat, .lon = rj->lon, .lat2 = rj->lat2, .lon2 = rj->lon2,
               .heading = rj->heading, .avoid = rj->avoid};
    j.n_main_edges = A.preview->route.n_edges;
    j.main_edges = malloc(sizeof(em_leg_edge_t) * j.n_main_edges);
    if (!j.main_edges) return;
    memcpy(j.main_edges, A.preview->route.edges, sizeof(em_leg_edge_t) * j.n_main_edges);
    j.main_m = (float)A.preview->route.total_m;
    app_submit(&j);
}

int app_stops_remaining(void) {
    if (!A.nav.active) return A.nstops;
    int r = A.nav.nstops - (A.nav.stops_base + A.nav.st.stops_passed);
    return r > 0 ? r : 0;
}

void app_nav_start(void) {
    if (!A.preview) return;
    A.nav.active = true;
    A.nav.guide = A.preview;
    // the chosen route leaves the options list; the rest are dropped
    for (int i = 0; i < A.nroutes; i++)
        if (A.routes[i] != A.preview) free_guide(A.routes[i]);
    A.nroutes = 0;
    A.preview = NULL;
    A.nav.dest = A.place;
    memcpy(A.nav.stops, A.stops, sizeof A.stops);
    A.nav.nstops = A.nstops;
    A.nav.stops_base = 0;
    A.nav.stops_seen = 0;
    A.nav.stop_msg_until = 0;
    A.nav.arrived = false;
    A.nav.rerouting = false;
    A.nav.have_state = false;
    A.follow = true;
    A.heading_up = !A.nav_north_up;
    A.anim.active = false;
    A.cam.zoom = 16.5;
    if (A.fix.valid) on_fix(&A.fix);
    em_map_set_detail(A.map, 1);
    A.overlay_dirty = true;
}

void app_nav_stop(void) {
    free_guide(A.nav.guide);
    memset(&A.nav, 0, sizeof A.nav);
    A.nstops = 0;
    A.heading_up = false;
    A.cam.anchor_x = 0.5f;
    A.cam.anchor_y = 0.5f;
    A.cam.bearing = 0;
    em_map_set_detail(A.map, 0);
    if (A.trip.dirty) save_trip();
    A.overlay_dirty = true;
}

static void collect_job(void) {
    pthread_mutex_lock(&A.job_lock);
    if (!A.job_has_result) {
        pthread_mutex_unlock(&A.job_lock);
        return;
    }
    job_t j = A.job_result;
    A.job_has_result = false;
    A.job_result.guide = NULL;
    A.job_result.nalts = 0;
    bool stale = A.job_pending;  // a newer request is queued
    pthread_mutex_unlock(&A.job_lock);
    if (j.type == JOB_SEARCH) {
        if (!stale) ui_search_results(&j);
    } else if (j.type == JOB_ROUTE) {
        if (j.reroute) {
            A.nav.rerouting = false;
            if (A.nav.active && j.ok) {
                free_guide(A.nav.guide);
                A.nav.guide = j.guide;
                j.guide = NULL;
                A.nav.have_state = false;
                if (A.fix.valid) on_fix(&A.fix);
            }
            job_drop_guides(&j);
        } else if (stale) {
            job_drop_guides(&j);
        } else {
            ui_route_ready(&j);
            job_drop_guides(&j);  // whatever the UI didn't take
        }
    } else if (j.type == JOB_ALTS) {
        if (!stale) ui_alternatives_ready(&j);
        job_drop_guides(&j);
    } else if (j.type == JOB_WHATSHERE) {
        ui_whatshere(&j);
    }
    A.overlay_dirty = true;
}

bool app_busy(void) {
    if (em_map_pending(A.map) > 0) return true;
    pthread_mutex_lock(&A.job_lock);
    bool b = A.job_pending || A.job_running || A.job_has_result;
    pthread_mutex_unlock(&A.job_lock);
    return b || A.anim.active;
}

// ------------------------------------------------------------------ init and tick

void app_init(const app_config_t *cfg) {
    memset(&A, 0, sizeof A);
    A.cfg = *cfg;
    if (A.cfg.tile_cache < 32) A.cfg.tile_cache = 96;
    em_cache_init(A.cfg.io_cache_bytes ? A.cfg.io_cache_bytes : (8u << 20));
    for (int i = 0; i < 5; i++)
        if (cfg->font_data[i]) em_font_add(i, cfg->font_data[i], cfg->font_size[i]);
    pthread_mutex_init(&A.gps_lock, NULL);
    pthread_mutex_init(&A.job_lock, NULL);
    pthread_cond_init(&A.job_cond, NULL);
    em_nmea_init(&A.nmea);
    load_settings();
    load_history();
    load_saved();
    load_trip();
    double t0 = app_now_s();
    load_data();
    A.load_ms = (app_now_s() - t0) * 1000;
    A.map = em_map_new(cfg->width, cfg->height, A.cfg.tile_cache);
    em_map_set_packs(A.map, A.maps, A.nmaps);
    A.mapbuf = malloc((size_t)cfg->width * cfg->height * 2);
    memset(A.mapbuf, 0xff, (size_t)cfg->width * cfg->height * 2);
    A.threads = cfg->tile_workers > 0;
    if (A.threads) {
        for (int i = 0; i < cfg->tile_workers && i < 4; i++) {
            pthread_t t;
            pthread_create(&t, NULL, tile_worker, NULL);
            pthread_detach(t);
        }
        pthread_t t;
        pthread_create(&t, NULL, job_worker, NULL);
        pthread_detach(t);
    } else {
        A.tile_ctx = em_tile_ctx_new();
    }
    ui_create();
    update_theme(true);
    app_redraw_map();
}

void app_tick(uint32_t now_ms) {
    (void)now_ms;
    // GPS
    pthread_mutex_lock(&A.gps_lock);
    bool newfix = A.gps_has_new;
    em_fix_t f = A.gps_new;
    A.gps_has_new = false;
    pthread_mutex_unlock(&A.gps_lock);
    if (newfix) on_fix(&f);
    if (!A.threads) {
        // render a few tiles per tick when there are no worker threads
        for (int i = 0; i < 64 && em_map_work(A.map, A.tile_ctx); i++) A.tiles_dirty = true;
    }
    collect_job();
    double now = app_now_s();
    if (now - A.theme_check > 30) {
        A.theme_check = now;
        update_theme(false);
    }
    if (A.trip.dirty && now - A.trip.last_save > 60) save_trip();
    update_camera();
    bool moved = memcmp(&A.cam, &A.drawn_cam, sizeof A.cam) != 0;
    bool follow_motion = A.follow && A.fix.valid && A.fix.speed_mps > 1.5f;
    if (moved || A.tiles_dirty || A.overlay_dirty || follow_motion || (A.nav.active && newfix)) {
        A.tiles_dirty = false;
        A.overlay_dirty = false;
        app_redraw_map();
    }
    ui_tick();
}
