// Car routing on the device: reads the routing file built by em-route-build
// (a contraction hierarchy) and answers route queries.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Road classes and edge flags (same values as the builder).
enum {
    EM_CLASS_MOTORWAY = 0,
    EM_CLASS_TRUNK,
    EM_CLASS_PRIMARY,
    EM_CLASS_SECONDARY,
    EM_CLASS_TERTIARY,
    EM_CLASS_UNCLASSIFIED,
    EM_CLASS_RESIDENTIAL,
    EM_CLASS_LIVING,
    EM_CLASS_SERVICE,
    EM_CLASS_OTHER,
    EM_CLASS_FERRY,
};
enum {
    EM_F_FWD = 1,
    EM_F_BWD = 2,
    EM_F_TOLL = 4,
    EM_F_FERRY = 8,
    EM_F_ROUNDABOUT = 16,
    EM_F_LINK = 32,
    EM_F_TUNNEL = 64,
    EM_F_BRIDGE = 128,
};

// Avoid options (em_router_set_avoid). Need a version 2 routing file.
enum {
    EM_AVOID_TOLLS = 1,
    EM_AVOID_FERRIES = 2,
    EM_AVOID_HIGHWAYS = 4,
};

// Cameras (version 2 files).
enum { EM_CAM_SPEED = 1, EM_CAM_RED_LIGHT = 2 };
typedef struct {
    int32_t lat, lon;  // 1e-7 degrees
    uint8_t kind;      // EM_CAM_*
    uint8_t limit_mph; // 0 if not tagged
} em_road_camera_t;

#define EM_MAX_STOPS 8

typedef struct em_router em_router_t;

typedef struct {
    uint32_t from, to;
    uint32_t len_dm;   // decimeters
    uint32_t time_ds;  // deciseconds
    uint32_t name;
    uint32_t geom_off;
    uint16_t n_geom;
    uint8_t cls, flags;
} em_edge_t;

typedef struct {
    int32_t lat, lon;  // 1e-7 degrees
    uint32_t first_arc, first_adj;
    uint16_t n_fwd, n_bwd, n_adj;
} em_node_t;

// A position on the road network.
typedef struct {
    uint32_t edge;
    float t;          // 0 = edge start ("from" node), 1 = edge end
    double lat, lon;  // the point on the road
    float dist_m;     // from the requested point
    float bearing;    // edge direction at the point (degrees, from -> to)
} em_snap_t;

typedef struct {
    float heading;     // < 0: unknown. Prefers roads (and directions) matching it.
    bool destination;  // snapping a destination: prefer ordinary streets to freeways
    float max_m;       // search radius
} em_snap_opts_t;

// One traversed edge of a route.
typedef struct {
    uint32_t edge;
    uint8_t reverse;  // traversed to -> from
} em_leg_edge_t;

typedef struct {
    uint32_t n_edges;
    em_leg_edge_t *edges;
    float start_t, end_t;   // position on the first / last edge (edge orientation)
    uint32_t n_pts;
    int32_t *lat, *lon;     // shape, 1e-7 degrees
    float *dist;            // meters from start at each shape point
    uint32_t *pt_edge;      // index into `edges` of the segment starting at each point
    double total_m, total_s;
    // Intermediate stops (multi-stop routes): shape point and edge index
    // where each stop is reached, in order.
    uint32_t n_via;
    uint32_t via_pt[EM_MAX_STOPS];
    uint32_t via_edge[EM_MAX_STOPS];
} em_route_t;

em_router_t *em_router_open(const char *path);
void em_router_close(em_router_t *r);
uint32_t em_router_node_count(const em_router_t *r);
uint32_t em_router_edge_count(const em_router_t *r);

bool em_router_node(em_router_t *r, uint32_t id, em_node_t *out);
bool em_router_edge(em_router_t *r, uint32_t id, em_edge_t *out);
// Edges touching a node (either direction). Returns the count written.
int em_router_node_edges(em_router_t *r, uint32_t node, uint32_t *out, int max);
// Shape of an edge including both ends, in edge direction. Returns point count.
int em_router_edge_shape(em_router_t *r, uint32_t edge, int32_t *lat, int32_t *lon, int max);
// Name parts of an edge name id ("" when absent). Buffers are NUL-terminated.
void em_router_name(em_router_t *r, uint32_t name, char *street, int street_len, char *ref, int ref_len,
                    char *dest, int dest_len);
// Exit number at a node ("" if none).
void em_router_exit(em_router_t *r, uint32_t node, char *out, int len);

bool em_router_snap(em_router_t *r, double lat, double lon, const em_snap_opts_t *opts, em_snap_t *out);

// File format version (1 or 2).
int em_router_version(const em_router_t *r);
// Roads to avoid in later queries (EM_AVOID_* bits; 0 = none).
void em_router_set_avoid(em_router_t *r, unsigned mask);

// Fastest route. Returns false if no route exists. Free with em_route_free.
bool em_router_route(em_router_t *r, const em_snap_t *from, const em_snap_t *to, em_route_t *out);
// Fastest route through stops[0] -> stops[1] -> ... -> stops[n-1] (n >= 2,
// at most EM_MAX_STOPS + 2). Fills n_via / via_pt for the middle stops.
bool em_router_route_via(em_router_t *r, const em_snap_t *stops, int n, em_route_t *out);
// Up to `max` alternative routes that differ enough from `main` (same
// start and end). Returns how many were found; free each with em_route_free.
int em_router_alternatives(em_router_t *r, const em_snap_t *from, const em_snap_t *to, const em_route_t *main,
                           em_route_t *out, int max);

// Posted speed limit in mph for driving an edge (reverse = to -> from); 0 if unknown.
int em_router_speed_limit(em_router_t *r, uint32_t edge, bool reverse);
// turn:lanes for driving an edge, e.g. "left|through|through;right" ("" if none).
void em_router_lanes(em_router_t *r, uint32_t edge, bool reverse, char *out, int len);
// All cameras (malloc'ed array, caller frees). Returns the count.
int em_router_cameras(em_router_t *r, em_road_camera_t **out);
void em_route_free(em_route_t *rt);

// Travel time in deciseconds between two nodes (tests). UINT32_MAX if unreachable.
uint32_t em_router_node_time(em_router_t *r, uint32_t s, uint32_t t);

// Number of hierarchy nodes settled by the last query (diagnostics).
uint32_t em_router_last_settled(const em_router_t *r);

#ifdef __cplusplus
}
#endif
