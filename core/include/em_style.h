// Map style: colors (day and night) and sizes chosen to look like Google Maps.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t land, water, park, wood, grass, sand, hospital, school, industrial, commercial, airport, runway, cemetery,
        glacier;
    uint16_t building, building_line;
    uint16_t motorway, motorway_case, trunk, trunk_case, primary, primary_case, road, road_case, service_case, path,
        rail, ferry, boundary, boundary_state;
    uint16_t label_city, label_town, label_hood, label_road, label_motorway, label_water, label_park, halo;
    uint16_t route, route_case, route_alt, puck, puck_ring;
    // POI category colors
    uint16_t poi_food, poi_shop, poi_health, poi_lodging, poi_transit, poi_park, poi_civic, poi_attraction, poi_auto;
} em_palette_t;

const em_palette_t *em_style_palette(bool night);

// Road categories used for drawing.
enum {
    EM_RD_MOTORWAY = 0,
    EM_RD_TRUNK,
    EM_RD_PRIMARY,
    EM_RD_SECONDARY,
    EM_RD_TERTIARY,
    EM_RD_MINOR,
    EM_RD_SERVICE,
    EM_RD_PATH,
    EM_RD_COUNT
};

// Line width in pixels for a road category at a (fractional) zoom; 0 = hidden.
float em_style_road_width(int cat, float zoom);
// Minimum zoom at which a road category is drawn.
int em_style_road_minzoom(int cat);

#ifdef __cplusplus
}
#endif
