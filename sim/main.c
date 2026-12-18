// espmaps desktop simulator: runs the real app on a 1024x600 virtual screen,
// driven by a script, and saves screenshots. Used for testing in CI.
//
// usage: espmaps-sim DATA_DIR SCRIPT.txt [OUT_DIR]
//
// Script lines:
//   fix LAT LON [HEADING SPEED]   GPS position
//   wait                          until tiles, searches and routes are done
//   shot NAME                     save OUT_DIR/NAME.png
//   tap X Y                       touch the screen
//   drag X1 Y1 X2 Y2              swipe
//   drive SECONDS [MPH]           drive the active navigation route
//   anything else                 passed to app_debug_command()
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "app_internal.h"
#include "em_geo.h"
#include "lvgl.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#define W 1024
#define H 600

static uint16_t *fb;
static uint32_t ms_now;  // simulated clock
static int touch_x, touch_y, touch_down;

static uint32_t tick_cb(void) { return ms_now; }

static void flush_cb(lv_display_t *d, const lv_area_t *area, uint8_t *px) {
    int w = area->x2 - area->x1 + 1;
    for (int y = area->y1; y <= area->y2; y++)
        memcpy(fb + y * W + area->x1, px + (size_t)(y - area->y1) * w * 2, (size_t)w * 2);
    lv_display_flush_ready(d);
}

static void touch_cb(lv_indev_t *indev, lv_indev_data_t *data) {
    (void)indev;
    data->point.x = touch_x;
    data->point.y = touch_y;
    data->state = touch_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static uint8_t *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(*n);
    if (fread(b, 1, *n, f) != *n) {
        free(b);
        b = NULL;
    }
    fclose(f);
    return b;
}

// One frame: app logic, LVGL, simulated time.
static void frame(int ms) {
    ms_now += ms;
    app_tick(ms_now);
    lv_timer_handler();
    usleep(1000);
}

static void run_ms(int ms) {
    for (int t = 0; t < ms; t += 16) frame(16);
}

static void wait_idle(void) {
    for (int i = 0; i < 3000; i++) {
        frame(16);
        if (!app_busy() && i > 20) break;
    }
    run_ms(200);
}

static void shot(const char *dir, const char *name) {
    lv_refr_now(NULL);
    char path[512];
    snprintf(path, sizeof path, "%s/%s.png", dir, name);
    uint8_t *rgb = malloc(W * H * 3);
    for (int i = 0; i < W * H; i++) {
        uint16_t c = fb[i];
        rgb[3 * i] = (uint8_t)(((c >> 11) & 31) * 255 / 31);
        rgb[3 * i + 1] = (uint8_t)(((c >> 5) & 63) * 255 / 63);
        rgb[3 * i + 2] = (uint8_t)((c & 31) * 255 / 31);
    }
    stbi_write_png(path, W, H, 3, rgb, W * 3);
    free(rgb);
    printf("[sim] wrote %s\n", path);
}

static void tap(int x, int y) {
    touch_x = x;
    touch_y = y;
    touch_down = 1;
    run_ms(80);
    touch_down = 0;
    run_ms(100);
}

static void drag(int x1, int y1, int x2, int y2) {
    touch_x = x1;
    touch_y = y1;
    touch_down = 1;
    run_ms(50);
    for (int i = 1; i <= 20; i++) {
        touch_x = x1 + (x2 - x1) * i / 20;
        touch_y = y1 + (y2 - y1) * i / 20;
        run_ms(16);
    }
    run_ms(200);
    touch_down = 0;
    run_ms(50);
}

// Drives along the active route, one fix per second.
static void drive(double seconds, double mph) {
    em_guide_t *g = A.nav.guide;
    if (!g) {
        printf("[sim] drive: no active route\n");
        return;
    }
    double speed = mph * 0.44704;
    static double done_m = 0;
    for (double t = 0; t < seconds; t += 1) {
        em_route_t *R = &g->route;
        if (g != A.nav.guide) {  // rerouted
            g = A.nav.guide;
            R = &g->route;
            done_m = 0;
        }
        done_m += speed;
        if (done_m > R->dist[R->n_pts - 1]) done_m = R->dist[R->n_pts - 1];
        uint32_t k = 0;
        while (k + 2 < R->n_pts && R->dist[k + 1] < done_m) k++;
        double seg = R->dist[k + 1] - R->dist[k];
        double f = seg > 0 ? (done_m - R->dist[k]) / seg : 0;
        double la0 = R->lat[k] * 1e-7, lo0 = R->lon[k] * 1e-7, la1 = R->lat[k + 1] * 1e-7, lo1 = R->lon[k + 1] * 1e-7;
        double la = la0 + (la1 - la0) * f, lo = lo0 + (lo1 - lo0) * f;
        app_debug_fix(la, lo, (float)em_bearing(la0, lo0, la1, lo1), (float)speed);
        run_ms(1000);
    }
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s DATA_DIR SCRIPT [OUT_DIR]\n", argv[0]);
        return 2;
    }
    const char *outdir = argc > 3 ? argv[3] : ".";
    lv_init();
    lv_tick_set_cb(tick_cb);
    fb = calloc(W * H, 2);
    lv_display_t *disp = lv_display_create(W, H);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    static uint16_t *drawbuf;
    drawbuf = malloc(W * H * 2);
    lv_display_set_buffers(disp, drawbuf, NULL, W * H * 2, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(disp, flush_cb);
    lv_indev_t *ind = lv_indev_create();
    lv_indev_set_type(ind, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(ind, touch_cb);

    app_config_t cfg = {0};
    cfg.data_root = argv[1];
    cfg.width = W;
    cfg.height = H;
    const char *fonts[5] = {"Roboto-Regular.ttf", "Roboto-Medium.ttf", "Roboto-Bold.ttf", "Roboto-Italic.ttf",
                            "MaterialIcons-Regular.ttf"};
    const char *fdir = getenv("EM_FONTS") ? getenv("EM_FONTS") : "assets/fonts";
    for (int i = 0; i < 5; i++) {
        char p[512];
        snprintf(p, sizeof p, "%s/%s", fdir, fonts[i]);
        cfg.font_data[i] = load(p, &cfg.font_size[i]);
        if (!cfg.font_data[i]) fprintf(stderr, "[sim] missing font %s\n", p);
    }
    cfg.tile_workers = getenv("EM_SIM_THREADS") ? atoi(getenv("EM_SIM_THREADS")) : 2;
    cfg.tile_cache = 160;
    cfg.io_cache_bytes = 16 << 20;
    app_init(&cfg);
    run_ms(100);

    FILE *sf = fopen(argv[2], "r");
    if (!sf) {
        fprintf(stderr, "cannot open script %s\n", argv[2]);
        return 1;
    }
    char line[256];
    while (fgets(line, sizeof line, sf)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        printf("[sim] %s\n", line);
        double a, b, c, d;
        char name[200];
        if (sscanf(line, "fix %lf %lf %lf %lf", &a, &b, &c, &d) == 4) app_debug_fix(a, b, (float)c, (float)d);
        else if (sscanf(line, "fix %lf %lf", &a, &b) == 2) app_debug_fix(a, b, -1, 0);
        else if (strcmp(line, "wait") == 0) wait_idle();
        else if (sscanf(line, "sleep %lf", &a) == 1) run_ms((int)a);
        else if (sscanf(line, "shot %199s", name) == 1) shot(outdir, name);
        else if (sscanf(line, "tap %lf %lf", &a, &b) == 2) tap((int)a, (int)b);
        else if (sscanf(line, "drag %lf %lf %lf %lf", &a, &b, &c, &d) == 4) drag((int)a, (int)b, (int)c, (int)d);
        else if (sscanf(line, "drive %lf %lf", &a, &b) == 2) drive(a, b);
        else if (sscanf(line, "drive %lf", &a) == 1) drive(a, 30);
        else {
            app_debug_command(line);
            run_ms(50);
        }
    }
    fclose(sf);
    return 0;
}
