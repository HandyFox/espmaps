// espmaps application: the Google Maps-style user interface on top of the
// core map, search and routing modules. Shared by the firmware and the
// desktop simulator.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *data_root;  // folder holding maps/, search/, route/, user/
    int width, height;      // screen size in pixels
    // Fonts: Roboto Regular, Medium, Bold, Italic, Material Icons (TTF data).
    const uint8_t *font_data[5];
    size_t font_size[5];
    int tile_workers;       // background tile renderers (0 = render inside app_tick)
    int tile_cache;         // rendered tiles kept in memory
    size_t io_cache_bytes;  // SD card read cache
    void (*set_brightness)(int percent);  // optional
} app_config_t;

// Call once after LVGL and its display are set up.
void app_init(const app_config_t *cfg);
// Call from the UI loop before lv_timer_handler().
void app_tick(uint32_t now_ms);
// Raw bytes from the GPS receiver (any thread).
void app_gps_feed(const char *data, int len);

// --- simulator and test hooks ---
// Pretend to be at a position (no GPS needed).
void app_debug_fix(double lat, double lon, float heading, float speed_mps);
// True while tiles, searches or routes are still being worked on.
bool app_busy(void);
// Runs a scripted action: "search coffee", "pick 0", "directions", "start",
// "drive 120", "camera LAT LON ZOOM", "night on|off|auto", "back".
void app_debug_command(const char *cmd);

#ifdef __cplusplus
}
#endif
