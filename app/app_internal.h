// Shared state between app.c (logic) and ui.c (widgets).
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>

#include "app.h"
#include "em_gps.h"
#include "em_guide.h"
#include "em_map.h"
#include "em_pmtiles.h"
#include "em_route.h"
#include "em_search.h"
#include "em_tile.h"

#define MAX_PACKS 64
#define MAX_RESULTS 20
#define MAX_HISTORY 30
#define MAX_SAVED 40
#define MAX_TRIP_STOPS 3  // stops a driver can add between start and destination
#define MAX_ROUTES 3      // best route + alternatives

enum { SAVED_STAR = 0, SAVED_HOME, SAVED_WORK };
typedef struct {
    em_hit_t h;
    int tag;  // SAVED_*
} saved_t;

enum { THEME_AUTO = 0, THEME_DAY, THEME_NIGHT };
enum { JOB_SEARCH = 1, JOB_ROUTE, JOB_WHATSHERE, JOB_ALTS };

typedef struct {
    int type;
    uint32_t seq;
    char text[128];
    double lat, lon, lat2, lon2;
    float heading;
    bool reroute;
    // results
    em_hit_t results[MAX_RESULTS];
    int nresults;
    bool ok;
    char error[96];
    em_guide_t *guide;
    double elapsed;
    // route requests
    int nstops;  // intermediate stops
    double stop_lat[MAX_TRIP_STOPS], stop_lon[MAX_TRIP_STOPS];
    unsigned avoid;  // EM_AVOID_*
    bool want_alts;
    em_guide_t *alts[MAX_ROUTES - 1];
    int nalts;
    // JOB_ALTS: the best route's edges (malloc'ed copy, freed by the worker)
    em_leg_edge_t *main_edges;
    uint32_t n_main_edges;
    float main_m;
} job_t;

typedef struct {
    app_config_t cfg;
    bool threads;
    double load_ms;
    // data
    em_pmtiles_t *maps[MAX_PACKS];
    int nmaps;
    em_search_pack_t *search[MAX_PACKS];
    bool search_national[MAX_PACKS];
    double search_bbox[MAX_PACKS][4];
    int nsearch;
    bool search_all;
    em_router_t *router;
    // map
    em_map_t *map;
    em_tile_ctx_t *tile_ctx;
    uint16_t *mapbuf;
    em_camera_t cam, drawn_cam;
    volatile bool tiles_dirty;
    bool overlay_dirty;
    bool follow, heading_up;
    bool nav_north_up;  // navigation keeps north up (setting)
    struct {
        bool active;
        double t0, dur;
        em_camera_t from, to;
    } anim;
    struct {
        bool active;
        double vx, vy, t;
    } fling;
    // theme
    int theme;
    bool night;
    double theme_check;
    int64_t utc, debug_time;
    // gps
    pthread_mutex_t gps_lock;
    em_nmea_t nmea;
    em_fix_t gps_new;
    bool gps_has_new;
    uint32_t gps_bytes;
    em_fix_t fix;
    double fix_time;
    float heading;
    // jobs
    pthread_mutex_t job_lock;
    pthread_cond_t job_cond;
    job_t job_next, job_result;
    bool job_pending, job_running, job_has_result;
    // search state
    em_hit_t results[MAX_RESULTS];
    int nresults;
    bool show_results;
    em_hit_t history[MAX_HISTORY];
    int nhistory;
    saved_t saved[MAX_SAVED];
    int nsaved;
    // place / route
    em_hit_t place;
    bool place_open;
    int place_index;
    em_hit_t stops[MAX_TRIP_STOPS];  // stops of the trip being planned
    int nstops;
    unsigned avoid;                  // EM_AVOID_* for new routes
    em_guide_t *routes[MAX_ROUTES];  // route options shown in the preview
    int nroutes, route_choice;
    em_guide_t *preview;             // == routes[route_choice]
    em_road_camera_t *road_cams;
    int nroad_cams;
    struct {
        bool active, arrived, rerouting, have_state;
        em_guide_t *guide;
        em_guide_state_t st;
        em_hit_t dest;
        em_hit_t stops[MAX_TRIP_STOPS];
        int nstops;
        int stops_base;   // stops reached before the current route was computed
        int stops_seen;   // stops announced so far
        double stop_msg_until;
        char stop_msg[96];
    } nav;
    // trip computer
    struct {
        double dist_m, drive_s, max_mps, odo_m;
        double last_save;
        bool dirty;
        em_fix_t last;
        double last_t;  // device clock at `last`
    } trip;
} app_t;

extern app_t A;

// app.c
double app_now_s(void);
void app_path(char *out, size_t len, const char *rel);
void app_submit(const job_t *j);
bool app_position(double *lat, double *lon, float *heading);
void app_camera_fly(double lat, double lon, double zoom);
void app_camera_fit(double lat0, double lon0, double lat1, double lon1, int left_px);
void app_redraw_map(void);
void app_set_theme(int theme);
void app_save_settings(void);
void app_history_add(const em_hit_t *h);
void app_history_clear(void);
void app_preview_set(em_guide_t *g);
void app_routes_set(em_guide_t **gs, int n);
void app_route_choose(int i);
void app_route_request(double dest_lat, double dest_lon, bool want_alts);
void app_request_alternatives(const job_t *route_job);
int app_saved_find(const em_hit_t *h, int tag);  // index or -1 (tag < 0: any)
const saved_t *app_saved_tagged(int tag);       // home / work, or NULL
void app_saved_set(const em_hit_t *h, int tag);  // star toggles; home / work replace
void app_saved_remove(int index);
void app_trip_reset(void);
int app_stops_remaining(void);
void app_nav_start(void);
void app_nav_stop(void);

// ui.c
void ui_create(void);
void ui_tick(void);
void ui_apply_theme(void);
void ui_map_updated(void);
void ui_search_results(const job_t *j);
void ui_route_ready(job_t *j);
void ui_alternatives_ready(job_t *j);
void ui_whatshere(const job_t *j);
void ui_nav_arrived(void);
