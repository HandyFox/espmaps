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
} em_mtype_t;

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
} em_maneuver_t;

typedef struct {
    em_route_t route;
    em_maneuver_t *m;
    int nm;
    char via[72];      // the road covering most of the route ("I-80", "Main Street")
    float *cum_s;      // travel time at each shape point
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
} em_guide_state_t;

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
