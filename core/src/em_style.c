#include "em_style.h"

#include "em_raster.h"

static em_palette_t day, night;
static bool built;

static void build(void) {
    // Day: Google Maps' familiar light palette.
    day.land = em_hex(0xF6F5F4);  // neutral after RGB565 rounding
    day.water = em_hex(0xAADAFF);
    day.park = em_hex(0xC3ECB2);
    day.wood = em_hex(0xD3EBC5);
    day.grass = em_hex(0xD8EFCF);
    day.sand = em_hex(0xFAF2C7);
    day.hospital = em_hex(0xFCE7E4);
    day.school = em_hex(0xF2EEE8);
    day.industrial = em_hex(0xEDEAE6);
    day.commercial = em_hex(0xFAF5EE);
    day.airport = em_hex(0xE8EAED);
    day.runway = em_hex(0xD9DCE1);
    day.cemetery = em_hex(0xD9ECD0);
    day.glacier = em_hex(0xFFFFFF);
    day.building = em_hex(0xE8E8E8);
    day.building_line = em_hex(0xDADADA);
    day.motorway = em_hex(0xFDE293);
    day.motorway_case = em_hex(0xF2C25B);
    day.trunk = em_hex(0xFFF2B6);
    day.trunk_case = em_hex(0xEFD28A);
    day.primary = em_hex(0xFFFFFF);
    day.primary_case = em_hex(0xD9D7D2);
    day.road = em_hex(0xFFFFFF);
    day.road_case = em_hex(0xDEDCD7);
    day.service_case = em_hex(0xE4E2DE);
    day.path = em_hex(0xC9C5BD);
    day.rail = em_hex(0xBDBDBD);
    day.ferry = em_hex(0x6FA8DC);
    day.boundary = em_hex(0xBDBDBD);
    day.boundary_state = em_hex(0x9AA0A6);
    day.label_city = em_hex(0x3C4043);
    day.label_town = em_hex(0x4D5156);
    day.label_hood = em_hex(0x80868B);
    day.label_road = em_hex(0x5F6368);
    day.label_motorway = em_hex(0x5F6368);
    day.label_water = em_hex(0x3C7BD6);
    day.label_park = em_hex(0x2E7D32);
    day.halo = em_hex(0xFFFFFF);
    day.route = em_hex(0x1A73E8);
    day.route_case = em_hex(0x1557B0);
    day.route_alt = em_hex(0xA6C8FF);
    day.puck = em_hex(0x1A73E8);
    day.puck_ring = em_hex(0xFFFFFF);
    day.poi_food = em_hex(0xE8710A);
    day.poi_shop = em_hex(0x1A73E8);
    day.poi_health = em_hex(0xD93025);
    day.poi_lodging = em_hex(0xE8467C);
    day.poi_transit = em_hex(0x1A73E8);
    day.poi_park = em_hex(0x188038);
    day.poi_civic = em_hex(0x6F6F6F);
    day.poi_attraction = em_hex(0x12A4AF);
    day.poi_auto = em_hex(0x4285F4);

    // Night: Google's dark map.
    night = day;
    night.land = em_hex(0x242F3E);
    night.water = em_hex(0x17263C);
    night.park = em_hex(0x263C3F);
    night.wood = em_hex(0x25363A);
    night.grass = em_hex(0x27383C);
    night.sand = em_hex(0x2F3540);
    night.hospital = em_hex(0x33303C);
    night.school = em_hex(0x2C3442);
    night.industrial = em_hex(0x283240);
    night.commercial = em_hex(0x2A3343);
    night.airport = em_hex(0x2A3443);
    night.runway = em_hex(0x3A4352);
    night.cemetery = em_hex(0x27393B);
    night.glacier = em_hex(0x3A4656);
    night.building = em_hex(0x2C3747);
    night.building_line = em_hex(0x323E4F);
    night.motorway = em_hex(0x746855);
    night.motorway_case = em_hex(0x1F2835);
    night.trunk = em_hex(0x5E5A50);
    night.trunk_case = em_hex(0x1F2835);
    night.primary = em_hex(0x4A5260);
    night.primary_case = em_hex(0x212A37);
    night.road = em_hex(0x38414E);
    night.road_case = em_hex(0x212A37);
    night.service_case = em_hex(0x212A37);
    night.path = em_hex(0x4A5160);
    night.rail = em_hex(0x4A5363);
    night.ferry = em_hex(0x3A5A80);
    night.boundary = em_hex(0x4B5565);
    night.boundary_state = em_hex(0x6B7585);
    night.label_city = em_hex(0xD59563);
    night.label_town = em_hex(0xC9925F);
    night.label_hood = em_hex(0x9A8A78);
    night.label_road = em_hex(0x9CA5B3);
    night.label_motorway = em_hex(0xF3D19C);
    night.label_water = em_hex(0x6F82A0);
    night.label_park = em_hex(0x6B9A76);
    night.halo = em_hex(0x1D2633);
    night.route = em_hex(0x669DF6);
    night.route_case = em_hex(0x1A4B8F);
    night.route_alt = em_hex(0x40577A);
    night.puck = em_hex(0x669DF6);
    night.puck_ring = em_hex(0xFFFFFF);
    night.poi_food = em_hex(0xD9875A);
    night.poi_shop = em_hex(0x6E9BE0);
    night.poi_health = em_hex(0xD9726A);
    night.poi_lodging = em_hex(0xD9739A);
    night.poi_transit = em_hex(0x6E9BE0);
    night.poi_park = em_hex(0x6B9A76);
    night.poi_civic = em_hex(0x9A9A9A);
    night.poi_attraction = em_hex(0x4FB8BF);
    night.poi_auto = em_hex(0x6E9BE0);
    built = true;
}

const em_palette_t *em_style_palette(bool n) {
    if (!built) build();
    return n ? &night : &day;
}

typedef struct {
    float z, w;
} stop_t;

static const stop_t W_MOTORWAY[] = {{5, 0.6f}, {7, 0.9f}, {9, 1.6f}, {11, 2.6f}, {13, 4.2f}, {15, 7.5f}, {16, 11}, {17, 17}, {18, 25}, {19, 36}, {0, 0}};
static const stop_t W_TRUNK[] = {{6, 0.5f}, {8, 0.9f}, {10, 1.6f}, {12, 2.8f}, {14, 4.8f}, {15, 6.8f}, {16, 10}, {17, 15}, {18, 22}, {19, 31}, {0, 0}};
static const stop_t W_PRIMARY[] = {{8, 0.5f}, {10, 1.0f}, {12, 2.2f}, {14, 4.2f}, {15, 6}, {16, 9}, {17, 14}, {18, 20}, {19, 28}, {0, 0}};
static const stop_t W_SECONDARY[] = {{10, 0.6f}, {12, 1.6f}, {14, 3.6f}, {15, 5.2f}, {16, 8}, {17, 12}, {18, 18}, {19, 25}, {0, 0}};
static const stop_t W_TERTIARY[] = {{11, 0.6f}, {12, 1.2f}, {14, 3.0f}, {15, 4.6f}, {16, 7}, {17, 11}, {18, 16}, {19, 23}, {0, 0}};
static const stop_t W_MINOR[] = {{12, 0.5f}, {13, 0.9f}, {14, 1.8f}, {15, 3.2f}, {16, 5.5f}, {17, 9}, {18, 14}, {19, 20}, {0, 0}};
static const stop_t W_SERVICE[] = {{14, 0.6f}, {15, 1.2f}, {16, 2.6f}, {17, 4.5f}, {18, 7.5f}, {19, 11}, {0, 0}};
static const stop_t W_PATH[] = {{15, 0.6f}, {16, 1.0f}, {17, 1.4f}, {18, 2.0f}, {19, 2.6f}, {0, 0}};

static const stop_t *TABLE[EM_RD_COUNT] = {W_MOTORWAY, W_TRUNK, W_PRIMARY, W_SECONDARY, W_TERTIARY, W_MINOR, W_SERVICE, W_PATH};

float em_style_road_width(int cat, float z) {
    if (cat < 0 || cat >= EM_RD_COUNT) return 0;
    const stop_t *s = TABLE[cat];
    if (z < s[0].z) return 0;
    int i = 0;
    while (s[i + 1].z > 0 && s[i + 1].z <= z) i++;
    if (s[i + 1].z == 0) return s[i].w;
    float t = (z - s[i].z) / (s[i + 1].z - s[i].z);
    return s[i].w + (s[i + 1].w - s[i].w) * t;
}

int em_style_road_minzoom(int cat) {
    if (cat < 0 || cat >= EM_RD_COUNT) return 99;
    return (int)TABLE[cat][0].z;
}
