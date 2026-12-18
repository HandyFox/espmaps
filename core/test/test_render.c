// Renders map views to PNG files for visual checks.
// usage: test_render OUT.png PACK.pmtiles[,PACK2...] LAT LON ZOOM [BEARING] [night]
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "em_geo.h"
#include "em_io.h"
#include "em_map.h"
#include "em_text.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

static uint8_t *load(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(*n);
    if (fread(b, 1, *n, f) != *n) { free(b); b = NULL; }
    fclose(f);
    return b;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec * 1e-6;
}

int write_png565(const char *path, const uint16_t *px, int w, int h) {
    uint8_t *rgb = malloc((size_t)w * h * 3);
    for (int i = 0; i < w * h; i++) {
        uint16_t c = px[i];
        rgb[3 * i] = (uint8_t)(((c >> 11) & 31) * 255 / 31);
        rgb[3 * i + 1] = (uint8_t)(((c >> 5) & 63) * 255 / 63);
        rgb[3 * i + 2] = (uint8_t)((c & 31) * 255 / 31);
    }
    int ok = stbi_write_png(path, w, h, 3, rgb, w * 3);
    free(rgb);
    return ok;
}

int main(int argc, char **argv) {
    if (argc < 6) { fprintf(stderr, "usage\n"); return 2; }
    em_cache_init(8 << 20);
    const char *fonts[] = {"Roboto-Regular.ttf", "Roboto-Medium.ttf", "Roboto-Bold.ttf", "Roboto-Italic.ttf", "MaterialIcons-Regular.ttf"};
    const char *fdir = getenv("EM_FONTS") ? getenv("EM_FONTS") : "../../espmaps/assets/fonts";
    for (int i = 0; i < 5; i++) {
        char p[512]; snprintf(p, sizeof p, "%s/%s", fdir, fonts[i]);
        size_t n; uint8_t *b = load(p, &n);
        if (!b || !em_font_add(i, b, n)) fprintf(stderr, "font %s missing\n", p);
    }
    em_pmtiles_t *packs[16]; int np = 0;
    char list[1024]; snprintf(list, sizeof list, "%s", argv[2]);
    for (char *s = strtok(list, ","); s && np < 16; s = strtok(NULL, ",")) {
        packs[np] = em_pmtiles_open(s);
        if (packs[np]) np++; else fprintf(stderr, "cannot open %s\n", s);
    }
    int W = 1024, H = 600;
    em_map_t *m = em_map_new(W, H, 256);
    em_map_set_packs(m, packs, np);
    em_map_set_night(m, argc > 7 && strcmp(argv[7], "night") == 0);
    em_camera_t cam = {em_merc_x(atof(argv[4])), em_merc_y(atof(argv[3])), atof(argv[5]), argc > 6 ? atof(argv[6]) : 0, 0.5f, 0.5f};
    uint16_t *px = malloc(W * H * 2);
    em_canvas_t c = {px, W, H, W};
    em_tile_ctx_t *tc = em_tile_ctx_new();
    em_map_draw(m, &cam, &c, NULL, NULL, NULL);
    double t0 = now_ms(); int tiles = 0;
    while (em_map_work(m, tc)) tiles++;
    double t1 = now_ms();
    em_map_draw(m, &cam, &c, NULL, NULL, NULL);
    double t2 = now_ms();
    printf("%d tiles in %.1f ms (%.1f ms/tile), compose+labels %.1f ms\n", tiles, t1 - t0, tiles ? (t1 - t0) / tiles : 0, t2 - t1);
    write_png565(argv[1], px, W, H);
    return 0;
}
