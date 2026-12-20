// Turn-by-turn guidance: maneuvers from a route, progress along it from GPS
// fixes, off-route detection, and US-style distance text.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "em_route.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    EM_M_DEPART = 0,
    EM_M_STRAIGHT,
    EM_M_SLIGHT_LEFT,
    EM_M_SLIGHT_RIGHT,
    EM_M_LEFT,
    EM_M_RIGHT,
    EM_M_SHARP_LEFT,
    EM_M_SHARP_RIGHT,
    EM_M_UTURN,
    EM_M_KEEP_LEFT,
    EM_M_KEEP_RIGHT,
    EM_M_RAMP_LEFT,
    EM_M_RAMP_RIGHT,
    EM_M_MERGE,
    EM_M_ROUNDABOUT,
    EM_M_FERRY,
    EM_M_ARRIVE,
    EM_M_WAYPOINT,  // reach an intermediate stop
} em_mtype_t;

// Lane arrows (bits of em_lane_t.dirs).
enum {
    EM_LANE_THROUGH = 1,
    EM_LANE_LEFT = 2,
    EM_LANE_SLIGHT_LEFT = 4,
    EM_LANE_SHARP_LEFT = 8,
    EM_LANE_RIGHT = 16,
    EM_LANE_SLIGHT_RIGHT = 32,
    EM_LANE_SHARP_RIGHT = 64,
    EM_LANE_UTURN = 128,
    EM_LANE_MERGE = 256,
};
#define EM_MAX_LANES 10

typedef struct {
    uint16_t dirs;  // EM_LANE_* bits painted on the lane (0 = unmarked)
    uint16_t use;   // the arrow to highlight when the lane is right for the maneuver, else 0
} em_lane_t;

typedef struct {
    em_mtype_t type;
    float at_m;         // distance from route start where it happens
    float at_s;         // travel time from route start (s)
    uint32_t pt;        // shape point index
    int8_t exit_no;     // roundabout exit number
    bool left_side;     // arrival: destination on the left
    char road[72];      // road taken ("Main Street", "I-95 N")
    char text[128];     // full instruction ("Turn left onto Main Street")
    char toward[72];    // signs ("toward Baltimore")
    uint8_t n_lanes;    // lane guidance (0 = none), left to right
    em_lane_t lanes[EM_MAX_LANES];
    bool lanes_done;    // looked up yet (done near the car, as the route is driven)
    uint32_t approach;  // route edge index just before the junction
    int8_t stop;        // EM_M_WAYPOINT: stop number (1 = first)
} em_maneuver_t;

// A speed or red-light camera on the route.
typedef struct {
    float at_m;
    uint8_t kind;  // EM_CAM_*
    uint8_t limit_mph;
} em_route_camera_t;

typedef struct {
    em_route_t route;
    em_maneuver_t *m;
    int nm;
    char via[72];      // the road covering most of the route ("I-80", "Main Street")
    float *cum_s;      // travel time at each shape point
    em_router_t *router;  // for lane lookups ahead of the car
    uint8_t *limits;   // posted speed limit (mph) per route edge, 0 unknown
    em_route_camera_t *cams;
    int ncams;
    // progress
    uint32_t seg;       // current shape segment
    float progress_m;   // along the route
    float off_m;        // distance from the route at the last fix
    int off_count;      // consecutive fixes away from the route
    int next;           // index of the next maneuver
    bool arrived;
} em_guide_t;

// Builds maneuvers for a route (takes ownership of `rt`).
bool em_guide_init(em_guide_t *g, em_router_t *r, em_route_t *rt);
void em_guide_free(em_guide_t *g);

typedef struct {
    float progress_m, remaining_m, remaining_s;
    float to_next_m;       // distance to the next maneuver
    int next;              // maneuver index (-1 none)
    bool off_route;        // the driver left the route: reroute
    bool arrived;
    double snap_lat, snap_lon;  // the fix snapped onto the route
    float route_bearing;        // route direction at the snap point
    int limit_mph;              // posted limit where the car is (0 unknown)
    int cam_kind;               // next camera within 500 m (0 none)
    int cam_limit_mph;
    float cam_dist_m;
    int stops_passed;           // intermediate stops already reached
    float to_stop_m, to_stop_s; // to the next intermediate stop (if any left)
} em_guide_state_t;

// Cameras to look for along routes (kept by the caller, sorted by latitude
// as the routing file stores them).
void em_guide_set_cameras(const em_road_camera_t *cams, int n);

// Parses a turn:lanes value; `want` is the maneuver; returns the lane count.
int em_parse_lanes(const char *s, em_mtype_t want, em_lane_t *out, int max);

// Feeds a GPS fix. speed in m/s, heading in degrees (< 0 unknown).
void em_guide_update(em_guide_t *g, double lat, double lon, float heading, float speed, em_guide_state_t *st);

// "500 ft", "0.3 mi", "12 mi".
void em_format_distance(float meters, char *out, int len);
// "12 min", "1 hr 5 min".
void em_format_duration(float seconds, char *out, int len);
// Material icon (UTF-8) for a maneuver.
const char *em_maneuver_icon(em_mtype_t t);

#ifdef __cplusplus
}
#endif
