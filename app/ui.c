// espmaps widgets: a Google Maps-style interface built with LVGL 9.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_internal.h"
#include "em_geo.h"
#include "em_icons.h"
#include "lvgl.h"

// Not exported by lvgl.h in every 9.x release.
void lv_image_cache_drop(const void *src);

#ifndef LV_LABEL_LONG_MODE_DOTS
#define LV_LABEL_LONG_MODE_DOTS LV_LABEL_LONG_DOT
#define LV_LABEL_LONG_MODE_WRAP LV_LABEL_LONG_WRAP
#endif

enum { M_BROWSE = 0, M_SEARCH, M_PLACE, M_ROUTE, M_NAV };

#define PANEL_W 420
#define PAD 12

typedef struct {
    lv_font_t *r14, *r16, *r18, *m16, *m18, *m20, *m24, *b28, *b40, *i20, *i24, *i32, *i48;
} fonts_t;

static fonts_t F;
static int mode = M_BROWSE;

// colors that follow the theme
static uint32_t C_BG, C_SURF, C_TEXT, C_TEXT2, C_DIV, C_BLUE, C_GREEN, C_CHIP;
static const uint32_t C_NAV = 0x0F7B3E, C_NAV2 = 0x0B5F30;

static lv_style_t st_card, st_text, st_text2, st_div, st_round_btn, st_chip, st_blue_btn, st_outline_btn, st_row;

static lv_image_dsc_t map_dsc;
static lv_obj_t *map_img;
static lv_obj_t *search_bar, *search_bar_label;
static lv_obj_t *btn_layers, *btn_compass, *compass_icon, *btn_zoom, *btn_loc, *loc_icon, *btn_dir;
static lv_obj_t *gps_chip, *gps_chip_label;
static lv_obj_t *search_panel, *search_ta, *chip_row, *results_list, *search_status;
static lv_obj_t *kb;
static lv_obj_t *place_panel, *place_title, *place_sub, *place_addr, *place_dist, *place_phone, *place_web, *place_coord,
    *place_error;
static lv_obj_t *route_panel, *route_stops, *route_opts, *avoid_chip[3], *route_opts_note, *route_list, *route_steps,
    *route_status, *route_start;
static lv_obj_t *place_save_ic, *place_save_lbl, *place_home_btn, *place_work_btn;
static lv_obj_t *nav_lanes, *nav_stack, *nav_cam, *nav_cam_icon, *nav_cam_lbl, *nav_toast, *nav_toast_lbl, *nav_limit,
    *nav_limit_num;
static lv_obj_t *trip_label;
static bool adding_stop;
static lv_obj_t *nav_banner, *nav_icon, *nav_dist, *nav_road, *nav_then, *nav_then_icon;
static lv_obj_t *nav_bottom, *nav_eta, *nav_eta_sub, *nav_recenter, *nav_speed, *nav_speed_lbl;
static lv_obj_t *arrive_card, *arrive_name;
static lv_obj_t *settings_panel, *settings_info, *theme_chip[3], *scope_label;

static double search_due;
static bool start_after_route;
static bool route_from_map;

// ------------------------------------------------------------------ helpers

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, const char *text, lv_style_t *style) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    if (style) lv_obj_add_style(l, style, 0);
    lv_label_set_text(l, text);
    return l;
}

static lv_obj_t *icon(lv_obj_t *parent, const lv_font_t *font, const char *ic, uint32_t color) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, ic);
    return l;
}

static void plain(lv_obj_t *o) {
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

static lv_obj_t *box(lv_obj_t *parent) {
    lv_obj_t *o = lv_obj_create(parent);
    plain(o);
    return o;
}

static void show(lv_obj_t *o, bool v) {
    if (!o) return;
    if (v) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *round_button(lv_obj_t *parent, const char *ic, int size, lv_event_cb_t cb, lv_obj_t **icon_out) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, size, size);
    lv_obj_add_style(b, &st_round_btn, 0);
    lv_obj_t *i = icon(b, F.i24, ic, C_TEXT2);
    lv_obj_center(i);
    if (icon_out) *icon_out = i;
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static lv_obj_t *pill_button(lv_obj_t *parent, const char *ic, const char *text, bool filled, lv_event_cb_t cb) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_add_style(b, filled ? &st_blue_btn : &st_outline_btn, 0);
    lv_obj_set_height(b, 44);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(b, 6, 0);
    lv_obj_t *i = icon(b, F.i20, ic, filled ? 0xFFFFFF : C_BLUE);
    lv_obj_set_style_text_color(i, filled ? lv_color_hex(0xFFFFFF) : lv_color_hex(C_BLUE), 0);
    lv_obj_t *l = label(b, F.m16, text, NULL);
    lv_obj_set_style_text_color(l, filled ? lv_color_hex(0xFFFFFF) : lv_color_hex(C_BLUE), 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static void set_colors(bool night) {
    C_BG = night ? 0x202124 : 0xFFFFFF;
    C_SURF = night ? 0x303134 : 0xF1F3F4;
    C_TEXT = night ? 0xE8EAED : 0x202124;
    C_TEXT2 = night ? 0x9AA0A6 : 0x5F6368;
    C_DIV = night ? 0x3C4043 : 0xDADCE0;
    C_BLUE = night ? 0x8AB4F8 : 0x1A73E8;
    C_GREEN = night ? 0x81C995 : 0x188038;
    C_CHIP = night ? 0x303134 : 0xFFFFFF;
}

static void init_styles(void) {
    lv_style_init(&st_card);
    lv_style_set_radius(&st_card, 16);
    lv_style_set_shadow_width(&st_card, 18);
    lv_style_set_shadow_offset_y(&st_card, 3);
    lv_style_set_shadow_opa(&st_card, LV_OPA_30);
    lv_style_set_border_width(&st_card, 0);
    lv_style_set_pad_all(&st_card, 0);
    lv_style_init(&st_text);
    lv_style_init(&st_text2);
    lv_style_init(&st_div);
    lv_style_init(&st_round_btn);
    lv_style_set_radius(&st_round_btn, LV_RADIUS_CIRCLE);
    lv_style_set_shadow_width(&st_round_btn, 12);
    lv_style_set_shadow_offset_y(&st_round_btn, 2);
    lv_style_set_shadow_opa(&st_round_btn, LV_OPA_30);
    lv_style_set_border_width(&st_round_btn, 0);
    lv_style_set_pad_all(&st_round_btn, 0);
    lv_style_init(&st_chip);
    lv_style_set_radius(&st_chip, 18);
    lv_style_set_border_width(&st_chip, 1);
    lv_style_set_pad_hor(&st_chip, 14);
    lv_style_set_pad_ver(&st_chip, 8);
    lv_style_set_shadow_width(&st_chip, 0);
    lv_style_init(&st_blue_btn);
    lv_style_set_radius(&st_blue_btn, 22);
    lv_style_set_pad_hor(&st_blue_btn, 20);
    lv_style_set_shadow_width(&st_blue_btn, 0);
    lv_style_set_border_width(&st_blue_btn, 0);
    lv_style_init(&st_outline_btn);
    lv_style_set_radius(&st_outline_btn, 22);
    lv_style_set_pad_hor(&st_outline_btn, 18);
    lv_style_set_shadow_width(&st_outline_btn, 0);
    lv_style_set_border_width(&st_outline_btn, 1);
    lv_style_set_bg_opa(&st_outline_btn, LV_OPA_TRANSP);
    lv_style_init(&st_row);
    lv_style_set_bg_opa(&st_row, LV_OPA_TRANSP);
    lv_style_set_border_width(&st_row, 0);
    lv_style_set_border_side(&st_row, LV_BORDER_SIDE_BOTTOM);
    lv_style_set_radius(&st_row, 0);
    lv_style_set_pad_hor(&st_row, 16);
    lv_style_set_pad_ver(&st_row, 10);
    lv_style_set_shadow_width(&st_row, 0);
}

static void apply_style_colors(void) {
    lv_style_set_bg_color(&st_card, lv_color_hex(C_BG));
    lv_style_set_bg_opa(&st_card, LV_OPA_COVER);
    lv_style_set_text_color(&st_text, lv_color_hex(C_TEXT));
    lv_style_set_text_color(&st_text2, lv_color_hex(C_TEXT2));
    lv_style_set_bg_color(&st_div, lv_color_hex(C_DIV));
    lv_style_set_bg_opa(&st_div, LV_OPA_COVER);
    lv_style_set_bg_color(&st_round_btn, lv_color_hex(C_BG));
    lv_style_set_bg_opa(&st_round_btn, LV_OPA_COVER);
    lv_style_set_bg_color(&st_chip, lv_color_hex(C_CHIP));
    lv_style_set_bg_opa(&st_chip, LV_OPA_COVER);
    lv_style_set_border_color(&st_chip, lv_color_hex(C_DIV));
    lv_style_set_text_color(&st_chip, lv_color_hex(C_TEXT));
    lv_style_set_bg_color(&st_blue_btn, lv_color_hex(A.night ? 0x8AB4F8 : 0x1A73E8));
    lv_style_set_bg_opa(&st_blue_btn, LV_OPA_COVER);
    lv_style_set_border_color(&st_outline_btn, lv_color_hex(C_DIV));
    lv_style_set_border_color(&st_row, lv_color_hex(C_DIV));
    lv_obj_report_style_change(NULL);
}

static void card(lv_obj_t *o) {
    lv_obj_add_style(o, &st_card, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

static lv_obj_t *divider(lv_obj_t *parent) {
    lv_obj_t *d = box(parent);
    lv_obj_add_style(d, &st_div, 0);
    lv_obj_set_size(d, LV_PCT(100), 1);
    return d;
}

static uint32_t kind_color(const em_hit_t *h) {
    const char *c = h->category;
    if (h->kind != EM_K_PLACE) return 0x5F6368;
    if (strstr(c, "restaurant") || strstr(c, "cafe") || strstr(c, "coffee") || strstr(c, "food") || strstr(c, "bar") ||
        strstr(c, "bakery") || strstr(c, "pizza"))
        return 0xE8710A;
    if (strstr(c, "hotel") || strstr(c, "motel") || strstr(c, "lodging")) return 0xE8467C;
    if (strstr(c, "hospital") || strstr(c, "pharmacy") || strstr(c, "doctor") || strstr(c, "clinic") ||
        strstr(c, "dentist"))
        return 0xD93025;
    if (strstr(c, "park") && !strstr(c, "parking")) return 0x188038;
    if (strstr(c, "museum") || strstr(c, "monument") || strstr(c, "landmark") || strstr(c, "historic")) return 0x12A4AF;
    return 0x1A73E8;
}

static const char *kind_icon(const em_hit_t *h) {
    const char *c = h->category;
    switch (h->kind) {
        case EM_K_STREET: return ICON_DIRECTIONS_CAR;
        case EM_K_ADDRESS: return ICON_HOME;
        case EM_K_CITY: case EM_K_TOWN: case EM_K_VILLAGE: case EM_K_COUNTY: case EM_K_STATE: case EM_K_NEIGHBORHOOD:
        case EM_K_ZIP: return ICON_LOCATION_ON;
        case EM_K_COORDS: return ICON_MY_LOCATION;
    }
    if (strstr(c, "gas") || strstr(c, "fuel")) return ICON_LOCAL_GAS_STATION;
    if (strstr(c, "coffee") || strstr(c, "cafe")) return ICON_LOCAL_CAFE;
    if (strstr(c, "restaurant") || strstr(c, "food") || strstr(c, "pizza")) return ICON_RESTAURANT;
    if (strstr(c, "bar") || strstr(c, "pub")) return ICON_LOCAL_BAR;
    if (strstr(c, "hotel") || strstr(c, "motel")) return ICON_HOTEL;
    if (strstr(c, "grocery") || strstr(c, "supermarket")) return ICON_LOCAL_GROCERY_STORE;
    if (strstr(c, "pharmacy") || strstr(c, "drugstore")) return ICON_LOCAL_PHARMACY;
    if (strstr(c, "hospital") || strstr(c, "clinic") || strstr(c, "doctor")) return ICON_LOCAL_HOSPITAL;
    if (strstr(c, "park") && !strstr(c, "parking")) return ICON_PARK;
    if (strstr(c, "parking")) return ICON_LOCAL_PARKING;
    if (strstr(c, "school") || strstr(c, "college") || strstr(c, "university")) return ICON_SCHOOL;
    if (strstr(c, "bank") || strstr(c, "atm")) return ICON_LOCAL_ATM;
    if (strstr(c, "museum")) return ICON_MUSEUM;
    if (strstr(c, "store") || strstr(c, "shop") || strstr(c, "retail")) return ICON_STOREFRONT;
    if (strstr(c, "station") || strstr(c, "transit") || strstr(c, "airport")) return ICON_TRAIN;
    return ICON_PLACE;
}

static void ref_point(double *lat, double *lon) {
    if (!app_position(lat, lon, NULL)) {
        *lat = em_merc_lat(A.cam.y);
        *lon = em_merc_lon(A.cam.x);
    }
}

// ------------------------------------------------------------------ modes

static void set_mode(int m) {
    mode = m;
    show(search_bar, m == M_BROWSE);
    show(btn_dir, m == M_BROWSE);
    show(btn_layers, m == M_BROWSE || m == M_PLACE);
    show(search_panel, m == M_SEARCH);
    show(place_panel, m == M_PLACE);
    show(route_panel, m == M_ROUTE);
    show(nav_banner, m == M_NAV);
    show(nav_bottom, m == M_NAV);
    show(nav_speed, m == M_NAV);
    show(nav_stack, m == M_NAV);
    if (m != M_NAV) show(nav_limit, false);
    show(arrive_card, false);
    show(settings_panel, false);
    if (m != M_SEARCH) show(kb, false);
    if (m != M_NAV) show(nav_recenter, false);
    A.show_results = (m == M_SEARCH || m == M_PLACE) && A.nresults > 0;
    A.place_open = m == M_PLACE || m == M_ROUTE;
    A.overlay_dirty = true;
}

// ------------------------------------------------------------------ map gestures

static lv_point_t last_pt;
static double last_move_t, press_t, last_click_t;
static bool dragging;

static void map_event(lv_event_t *e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    double now = app_now_s();
    if (code == LV_EVENT_PRESSED) {
        last_pt = p;
        press_t = now;
        last_move_t = now;
        dragging = false;
        A.fling.active = false;
        A.anim.active = false;
    } else if (code == LV_EVENT_PRESSING) {
        int dx = p.x - last_pt.x, dy = p.y - last_pt.y;
        if (!dragging && abs(dx) + abs(dy) < 6) return;
        dragging = true;
        double W = 256 * pow(2, A.cam.zoom);
        double b = A.cam.bearing * EM_DEG2RAD;
        double wx = dx * cos(b) - dy * sin(b), wy = dx * sin(b) + dy * cos(b);
        A.cam.x -= wx / W;
        A.cam.y -= wy / W;
        double dt = now - last_move_t;
        if (dt > 0.001) {
            A.fling.vx = A.fling.vx * 0.5 + 0.5 * dx / dt;
            A.fling.vy = A.fling.vy * 0.5 + 0.5 * dy / dt;
        }
        last_move_t = now;
        last_pt = p;
        if (A.follow) {
            A.follow = false;
            if (mode == M_NAV) show(nav_recenter, true);
        }
    } else if (code == LV_EVENT_RELEASED) {
        if (dragging && now - last_move_t < 0.08 && hypot(A.fling.vx, A.fling.vy) > 300) {
            A.fling.active = true;
            A.fling.t = now;
        } else {
            A.fling.vx = A.fling.vy = 0;
        }
    } else if (code == LV_EVENT_SHORT_CLICKED && !dragging) {
        if (now - last_click_t < 0.35) {
            // double tap: zoom in on that point
            double wx, wy;
            em_map_from_screen(&A.cam, A.cfg.width, A.cfg.height, p.x, p.y, &wx, &wy);
            em_camera_t to = A.cam;
            to.zoom = fmin(A.cam.zoom + 1, 19.5);
            to.x = A.cam.x + (wx - A.cam.x) * 0.5;
            to.y = A.cam.y + (wy - A.cam.y) * 0.5;
            A.anim.from = A.cam;
            A.anim.to = to;
            A.anim.t0 = now;
            A.anim.dur = 0.3;
            A.anim.active = true;
            A.follow = false;
            last_click_t = 0;
        } else {
            last_click_t = now;
            // tap on a result dot opens it
            if (A.show_results) {
                for (int i = 0; i < A.nresults; i++) {
                    float sx, sy;
                    em_map_to_screen(&A.cam, A.cfg.width, A.cfg.height, em_merc_x(A.results[i].lon),
                                     em_merc_y(A.results[i].lat), &sx, &sy);
                    if (hypotf(sx - p.x, sy - p.y) < 22) {
                        extern void ui_open_place(const em_hit_t *h, int index);
                        ui_open_place(&A.results[i], i);
                        break;
                    }
                }
            }
        }
    } else if (code == LV_EVENT_LONG_PRESSED && !dragging && mode != M_NAV) {
        double wx, wy;
        em_map_from_screen(&A.cam, A.cfg.width, A.cfg.height, p.x, p.y, &wx, &wy);
        em_hit_t h = {0};
        h.kind = EM_K_COORDS;
        h.lat = em_merc_lat(wy);
        h.lon = em_merc_lon(wx);
        h.pack = -1;
        snprintf(h.name, sizeof h.name, "Dropped pin");
        snprintf(h.label, sizeof h.label, "%.5f, %.5f", h.lat, h.lon);
        extern void ui_open_place(const em_hit_t *h, int index);
        ui_open_place(&h, -1);
        job_t j = {.type = JOB_WHATSHERE, .lat = h.lat, .lon = h.lon};
        app_submit(&j);
    }
}

// ------------------------------------------------------------------ browse controls

static void on_zoom_in(lv_event_t *e) {
    (void)e;
    A.anim.from = A.cam;
    A.anim.to = A.cam;
    A.anim.to.zoom = fmin(floor(A.cam.zoom + 0.5) + 1, 19.5);
    A.anim.t0 = app_now_s();
    A.anim.dur = 0.25;
    A.anim.active = true;
}

static void on_zoom_out(lv_event_t *e) {
    (void)e;
    A.anim.from = A.cam;
    A.anim.to = A.cam;
    A.anim.to.zoom = fmax(floor(A.cam.zoom + 0.5) - 1, 3);
    A.anim.t0 = app_now_s();
    A.anim.dur = 0.25;
    A.anim.active = true;
}

static void on_locate(lv_event_t *e) {
    (void)e;
    if (!A.fix.valid) return;
    if (A.follow && !A.heading_up) A.heading_up = true;  // second tap: compass mode
    else if (A.follow && A.heading_up) A.heading_up = false;
    A.follow = true;
    if (A.cam.zoom < 14) A.cam.zoom = 16;
}

static void on_compass(lv_event_t *e) {
    (void)e;
    if (mode == M_NAV) {
        // navigation: switch between heading-up and north-up (remembered)
        A.nav_north_up = !A.nav_north_up;
        A.heading_up = !A.nav_north_up;
        app_save_settings();
        return;
    }
    A.heading_up = false;
    A.anim.from = A.cam;
    A.anim.to = A.cam;
    A.anim.to.bearing = 0;
    A.anim.t0 = app_now_s();
    A.anim.dur = 0.3;
    A.anim.active = true;
}

static void open_search(lv_event_t *e);

static void on_directions_fab(lv_event_t *e) { open_search(e); }

static void on_settings(lv_event_t *e) {
    (void)e;
    bool vis = !lv_obj_has_flag(settings_panel, LV_OBJ_FLAG_HIDDEN);
    show(settings_panel, !vis);
}

// ------------------------------------------------------------------ search

static void run_search(const char *q) {
    double lat, lon;
    ref_point(&lat, &lon);
    job_t j = {.type = JOB_SEARCH, .lat = lat, .lon = lon};
    snprintf(j.text, sizeof j.text, "%s", q);
    app_submit(&j);
    lv_label_set_text(search_status, "Searching...");
    show(search_status, true);
}

static void fill_list_history(void);

static void open_search(lv_event_t *e) {
    (void)e;
    if (e) adding_stop = false;  // opened by the user from the map
    lv_textarea_set_placeholder_text(search_ta, adding_stop ? "Add a stop" : "Search here");
    set_mode(M_SEARCH);
    lv_textarea_set_text(search_ta, "");
    A.nresults = 0;
    fill_list_history();
    show(kb, true);
    lv_obj_add_state(search_ta, LV_STATE_FOCUSED);
}

static void request_route(void);

static void close_search(lv_event_t *e) {
    (void)e;
    A.nresults = 0;
    if (adding_stop) {
        adding_stop = false;
        set_mode(M_ROUTE);
        return;
    }
    set_mode(M_BROWSE);
}

static void on_ta_changed(lv_event_t *e) {
    (void)e;
    search_due = app_now_s() + 0.3;
}

static void on_kb(lv_event_t *e) {
    lv_event_code_t c = lv_event_get_code(e);
    if (c == LV_EVENT_READY) {
        show(kb, false);
        const char *q = lv_textarea_get_text(search_ta);
        if (q[0]) run_search(q);
        search_due = 0;
        A.overlay_dirty = true;
    } else if (c == LV_EVENT_CANCEL) {
        show(kb, false);
    }
}

static void on_ta_click(lv_event_t *e) {
    (void)e;
    show(kb, true);
}

static void on_chip(lv_event_t *e) {
    const char *q = lv_event_get_user_data(e);
    lv_textarea_set_text(search_ta, q);
    show(kb, false);
    run_search(q);
    search_due = 0;
}

void ui_open_place(const em_hit_t *h, int index);

// A result was chosen: open it, or add it as a stop when adding one.
static void choose_hit(const em_hit_t *h, int index) {
    if (adding_stop) {
        adding_stop = false;
        if (A.nstops < MAX_TRIP_STOPS) A.stops[A.nstops++] = *h;
        app_history_add(h);
        A.nresults = 0;
        request_route();
        return;
    }
    ui_open_place(h, index);
}

static void on_result(lv_event_t *e) {
    intptr_t i = (intptr_t)lv_event_get_user_data(e);
    if (i >= 2000) {
        if (i - 2000 < A.nsaved) choose_hit(&A.saved[i - 2000].h, -1);
    } else if (i >= 1000) {
        choose_hit(&A.history[i - 1000], -1);
    } else if (i >= 0 && i < A.nresults) {
        choose_hit(&A.results[i], (int)i);
    }
}

static void on_unset_shortcut(lv_event_t *e) {
    intptr_t tag = (intptr_t)lv_event_get_user_data(e);
    lv_label_set_text(search_status, tag == SAVED_HOME ? "Search for your home address, open it, then tap Set as home"
                                                       : "Search for your work address, open it, then tap Set as work");
    lv_label_set_long_mode(search_status, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(search_status, PANEL_W - 40);
    show(search_status, true);
    lv_obj_move_foreground(search_status);
}

static lv_obj_t *result_row_ex(lv_obj_t *list, const em_hit_t *h, intptr_t idx, bool recent, const char *ic_override,
                               uint32_t circle_color, const char *title);

static lv_obj_t *result_row(lv_obj_t *list, const em_hit_t *h, intptr_t idx, bool recent) {
    return result_row_ex(list, h, idx, recent, NULL, 0, NULL);
}

static lv_obj_t *result_row_ex(lv_obj_t *list, const em_hit_t *h, intptr_t idx, bool recent, const char *ic_override,
                               uint32_t circle_color, const char *title) {
    lv_obj_t *row = lv_obj_create(list);
    lv_obj_add_style(row, &st_row, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(row, LV_OPA_20, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(row, lv_color_hex(0x9AA0A6), LV_STATE_PRESSED);
    lv_obj_add_event_cb(row, on_result, LV_EVENT_CLICKED, (void *)idx);
    lv_obj_t *circle = box(row);
    lv_obj_set_size(circle, 36, 36);
    lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(circle, LV_OPA_COVER, 0);
    uint32_t cc = ic_override ? circle_color : recent ? (A.night ? 0x3C4043 : 0xE8EAED) : kind_color(h);
    lv_obj_set_style_bg_color(circle, lv_color_hex(cc), 0);
    lv_obj_align(circle, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *ic = icon(circle, F.i20, ic_override ? ic_override : recent ? ICON_HISTORY : kind_icon(h),
                        (recent && !ic_override) ? C_TEXT2 : 0xFFFFFF);
    lv_obj_center(ic);
    lv_obj_t *t = label(row, F.m16, title ? title : h->name, &st_text);
    lv_label_set_long_mode(t, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(t, PANEL_W - 140, lv_font_get_line_height(F.m16));  // one line, "..." when longer
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 50, 0);
    char sub[200];
    char cat[48];
    em_category_title(h->category, cat, sizeof cat);
    if (h->kind == EM_K_PLACE && cat[0]) snprintf(sub, sizeof sub, "%s \xc2\xb7 %s", cat, h->label);
    else if (h->kind != EM_K_PLACE && h->kind != EM_K_COORDS && !h->label[0])
        snprintf(sub, sizeof sub, "%s", em_kind_label(h->kind));
    else snprintf(sub, sizeof sub, "%s%s", h->label, h->approximate ? " (approximate)" : "");
    lv_obj_t *s = label(row, F.r14, sub, &st_text2);
    lv_label_set_long_mode(s, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(s, PANEL_W - 140);
    lv_point_t sz;
    lv_text_get_size(&sz, sub, F.r14, 0, 0, PANEL_W - 140, LV_TEXT_FLAG_NONE);
    if (sz.y > 2 * lv_font_get_line_height(F.r14))
        lv_obj_set_height(s, 2 * lv_font_get_line_height(F.r14));  // at most two lines
    lv_obj_align(s, LV_ALIGN_TOP_LEFT, 50, 22);
    if (!recent) {
        double lat, lon;
        ref_point(&lat, &lon);
        char d[24];
        em_format_distance((float)em_haversine_m(lat, lon, h->lat, h->lon), d, sizeof d);
        lv_obj_t *dl = label(row, F.r14, d, &st_text2);
        lv_obj_align(dl, LV_ALIGN_RIGHT_MID, 0, 0);
    }
    return row;
}

static void shortcut_row(int tag) {
    const saved_t *sv = app_saved_tagged(tag);
    const char *title = tag == SAVED_HOME ? "Home" : "Work";
    const char *ic = tag == SAVED_HOME ? ICON_HOME : ICON_WORK;
    if (sv) {
        for (int i = 0; i < A.nsaved; i++)
            if (&A.saved[i] == sv) result_row_ex(results_list, &sv->h, 2000 + i, true, ic, C_BLUE, title);
        return;
    }
    em_hit_t blank = {0};
    snprintf(blank.label, sizeof blank.label, "Set once and go there in one tap");
    lv_obj_t *row = result_row_ex(results_list, &blank, -1, true, ic, 0x9AA0A6, title);
    lv_obj_remove_event_cb(row, on_result);
    lv_obj_add_event_cb(row, on_unset_shortcut, LV_EVENT_CLICKED, (void *)(intptr_t)tag);
}

static void fill_list_history(void) {
    lv_obj_clean(results_list);
    show(search_status, false);
    if (!adding_stop) {
        shortcut_row(SAVED_HOME);
        shortcut_row(SAVED_WORK);
    }
    bool any_star = false;
    for (int i = 0; i < A.nsaved; i++) {
        if (A.saved[i].tag != SAVED_STAR) continue;
        if (!any_star) {
            lv_obj_t *sh = label(results_list, F.m16, "Saved", &st_text);
            lv_obj_set_style_pad_all(sh, 16, 0);
            lv_obj_set_style_pad_bottom(sh, 4, 0);
            any_star = true;
        }
        result_row_ex(results_list, &A.saved[i].h, 2000 + i, true, ICON_STAR, 0xF9AB00, NULL);
    }
    if (A.nhistory == 0) {
        if (!any_star) {
            lv_obj_t *l = label(results_list, F.r16, "Search for a place or address", &st_text2);
            lv_obj_set_style_pad_all(l, 16, 0);
        }
        return;
    }
    lv_obj_t *hdr = label(results_list, F.m16, "Recent", &st_text);
    lv_obj_set_style_pad_all(hdr, 16, 0);
    lv_obj_set_style_pad_bottom(hdr, 4, 0);
    for (int i = 0; i < A.nhistory && i < 12; i++) result_row(results_list, &A.history[i], 1000 + i, true);
}

void ui_search_results(const job_t *j) {
    if (mode != M_SEARCH) return;
    A.nresults = j->nresults;
    memcpy(A.results, j->results, sizeof(em_hit_t) * j->nresults);
    lv_obj_clean(results_list);
    if (j->nresults == 0) {
        lv_label_set_text(search_status, A.nsearch ? "No results" : "No search data on the SD card");
        show(search_status, true);
    } else {
        show(search_status, false);
    }
    for (int i = 0; i < j->nresults; i++) result_row(results_list, &j->results[i], i, false);
    A.show_results = j->nresults > 0;
    // fit the map to the results when the keyboard is down
    if (j->nresults > 0 && lv_obj_has_flag(kb, LV_OBJ_FLAG_HIDDEN)) {
        double la0 = 90, la1 = -90, lo0 = 180, lo1 = -180;
        int n = j->nresults < 10 ? j->nresults : 10;
        for (int i = 0; i < n; i++) {
            la0 = fmin(la0, j->results[i].lat);
            la1 = fmax(la1, j->results[i].lat);
            lo0 = fmin(lo0, j->results[i].lon);
            lo1 = fmax(lo1, j->results[i].lon);
        }
        if (n == 1) {
            la0 -= 0.005;
            la1 += 0.005;
            lo0 -= 0.005;
            lo1 += 0.005;
        }
        app_camera_fit(la0, lo0, la1, lo1, PANEL_W + PAD * 2);
    }
    A.overlay_dirty = true;
}

// ------------------------------------------------------------------ place

static void ui_place_saved_refresh(void) {
    bool starred = app_saved_find(&A.place, SAVED_STAR) >= 0;
    lv_label_set_text(place_save_ic, starred ? ICON_STAR : ICON_STAR_BORDER);
    lv_label_set_text(place_save_lbl, starred ? "Saved" : "Save");
    bool home = app_saved_find(&A.place, SAVED_HOME) >= 0, work = app_saved_find(&A.place, SAVED_WORK) >= 0;
    lv_label_set_text(lv_obj_get_child(place_home_btn, 0), home ? ICON_HOME "  Your home" : ICON_HOME "  Set as home");
    lv_label_set_text(lv_obj_get_child(place_work_btn, 0), work ? ICON_WORK "  Your work" : ICON_WORK "  Set as work");
}

static void on_save(lv_event_t *e) {
    (void)e;
    app_saved_set(&A.place, SAVED_STAR);
    ui_place_saved_refresh();
}

static void on_set_tag(lv_event_t *e) {
    int tag = (int)(intptr_t)lv_event_get_user_data(e);
    int i = app_saved_find(&A.place, tag);
    if (i >= 0) app_saved_remove(i);  // tap again to unset
    else app_saved_set(&A.place, tag);
    ui_place_saved_refresh();
}

void ui_open_place(const em_hit_t *h, int index) {
    A.place = *h;
    A.place_index = index;
    set_mode(M_PLACE);
    lv_label_set_text(place_title, h->name);
    char cat[64], sub[160];
    em_category_title(h->category, cat, sizeof cat);
    if (h->kind == EM_K_PLACE) snprintf(sub, sizeof sub, "%s", cat[0] ? cat : "Place");
    else snprintf(sub, sizeof sub, "%s%s", em_kind_label(h->kind), h->approximate ? " (approximate location)" : "");
    lv_label_set_text(place_sub, sub);
    lv_label_set_text(place_addr, h->label);
    double lat, lon;
    char d[32] = "", line[64] = "";
    if (app_position(&lat, &lon, NULL)) {
        em_format_distance((float)em_haversine_m(lat, lon, h->lat, h->lon), d, sizeof d);
        snprintf(line, sizeof line, "%s away", d);
    }
    lv_label_set_text(place_dist, line);
    char info[160];
    snprintf(info, sizeof info, ICON_PHONE "  %s", h->phone);
    lv_label_set_text(place_phone, info);
    show(place_phone, h->phone[0]);
    snprintf(info, sizeof info, ICON_PUBLIC "  %s", h->website);
    lv_label_set_text(place_web, info);
    show(place_web, h->website[0]);
    snprintf(info, sizeof info, ICON_MY_LOCATION "  %.5f, %.5f", h->lat, h->lon);
    lv_label_set_text(place_coord, info);
    show(place_error, false);
    ui_place_saved_refresh();
    // fly there, leaving room for the panel
    double z = h->kind == EM_K_PLACE || h->kind == EM_K_ADDRESS ? 16 : h->kind == EM_K_STREET ? 15
               : h->kind == EM_K_STATE ? 7 : h->kind == EM_K_COUNTY ? 10 : 13;
    if (h->kind == EM_K_COORDS && A.cam.zoom > z) z = A.cam.zoom;
    double W = 256 * pow(2, z);
    em_camera_t to = A.cam;
    to.zoom = z;
    to.bearing = 0;
    to.x = em_merc_x(h->lon) - (PANEL_W + PAD * 2) / 2.0 / W;
    to.y = em_merc_y(h->lat);
    to.anchor_x = to.anchor_y = 0.5f;
    A.anim.from = A.cam;
    A.anim.to = to;
    A.anim.t0 = app_now_s();
    A.anim.dur = 0.6;
    A.anim.active = true;
    A.follow = false;
    A.heading_up = false;
    if (h->kind != EM_K_COORDS) app_history_add(h);
}

void ui_whatshere(const job_t *j) {
    if (mode != M_PLACE || A.place.kind != EM_K_COORDS) return;
    if (j->text[0]) {
        char t[160];
        snprintf(t, sizeof t, "Near %s", j->text);
        lv_label_set_text(place_sub, t);
    }
}

static void close_place(lv_event_t *e) {
    (void)e;
    if (A.nresults > 0) {
        set_mode(M_SEARCH);
        show(kb, false);
    } else {
        set_mode(M_BROWSE);
    }
}

static void refresh_route_panel(void);

static void request_route(void) {
    route_from_map = !A.fix.valid;
    app_route_request(A.place.lat, A.place.lon, A.nstops == 0);
    set_mode(M_ROUTE);
    app_preview_set(NULL);
    refresh_route_panel();
    lv_label_set_text(route_status, "Finding the best route...");
    show(route_status, true);
    lv_obj_add_state(route_start, LV_STATE_DISABLED);
}

static void on_directions(lv_event_t *e) {
    (void)e;
    start_after_route = false;
    A.nstops = 0;
    request_route();
}

static void on_start_now(lv_event_t *e) {
    (void)e;
    start_after_route = true;
    A.nstops = 0;
    request_route();
}

// ------------------------------------------------------------------ route preview

static void on_add_stop(lv_event_t *e) {
    (void)e;
    if (A.nstops >= MAX_TRIP_STOPS) return;
    adding_stop = true;
    open_search(NULL);
}

static void on_remove_stop(lv_event_t *e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= A.nstops) return;
    memmove(&A.stops[i], &A.stops[i + 1], sizeof(em_hit_t) * (A.nstops - i - 1));
    A.nstops--;
    request_route();
}

static void on_route_options(lv_event_t *e) {
    (void)e;
    show(route_opts, lv_obj_has_flag(route_opts, LV_OBJ_FLAG_HIDDEN));
}

static void on_avoid(lv_event_t *e) {
    unsigned bit = (unsigned)(intptr_t)lv_event_get_user_data(e);
    if (!A.router || em_router_version(A.router) < 2) return;
    A.avoid ^= bit;
    app_save_settings();
    request_route();
    show(route_opts, true);
}

static void on_pick_route(lv_event_t *e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    app_route_choose(i);
    refresh_route_panel();
}

static void stop_row(lv_obj_t *parent, const char *ic, uint32_t color, const char *text, int remove_index) {
    lv_obj_t *row = box(parent);
    lv_obj_set_size(row, LV_PCT(100), 32);
    lv_obj_t *i = icon(row, F.i20, ic, color);
    lv_obj_align(i, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *l = label(row, F.r16, text, remove_index >= 0 || color != C_TEXT2 ? &st_text : &st_text2);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(l, PANEL_W - 64 - 30 - 40);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 30, 0);
    if (remove_index >= 0) {
        lv_obj_t *b = lv_button_create(row);
        plain(b);
        lv_obj_set_size(b, 36, 32);
        lv_obj_align(b, LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *x = label(b, F.i20, ICON_CLOSE, &st_text2);
        lv_obj_center(x);
        lv_obj_add_event_cb(b, on_remove_stop, LV_EVENT_CLICKED, (void *)(intptr_t)remove_index);
    }
}

static void refresh_route_panel(void) {
    // stops: your location, added stops, destination
    lv_obj_clean(route_stops);
    stop_row(route_stops, ICON_TRIP_ORIGIN, C_BLUE, route_from_map ? "Middle of the map" : "Your location", -1);
    for (int i = 0; i < A.nstops; i++) stop_row(route_stops, ICON_PLACE, C_TEXT2, A.stops[i].name, i);
    stop_row(route_stops, ICON_PLACE, 0xEA4335, A.place.name, -1);
    // avoid options
    bool v2 = A.router && em_router_version(A.router) >= 2;
    static const unsigned bits[3] = {EM_AVOID_TOLLS, EM_AVOID_HIGHWAYS, EM_AVOID_FERRIES};
    for (int i = 0; i < 3; i++) {
        bool on = v2 && (A.avoid & bits[i]);
        lv_obj_set_style_border_color(avoid_chip[i], lv_color_hex(on ? C_BLUE : C_DIV), 0);
        lv_obj_set_style_border_width(avoid_chip[i], on ? 2 : 1, 0);
        lv_obj_set_style_bg_color(avoid_chip[i], lv_color_hex(on ? (A.night ? 0x394457 : 0xE8F0FE) : C_CHIP), 0);
        if (v2) lv_obj_remove_state(avoid_chip[i], LV_STATE_DISABLED);
        else lv_obj_add_state(avoid_chip[i], LV_STATE_DISABLED);
    }
    show(route_opts_note, !v2);
    // route options
    lv_obj_clean(route_list);
    for (int i = 0; i < A.nroutes; i++) {
        em_guide_t *g = A.routes[i];
        bool sel = i == A.route_choice;
        lv_obj_t *row = lv_obj_create(route_list);
        lv_obj_add_style(row, &st_row, 0);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_border_side(row, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_width(row, sel && A.nroutes > 1 ? 4 : 0, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(C_BLUE), 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, on_pick_route, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        char t[48], d[32], sub[160];
        em_format_duration(g->route.total_s, t, sizeof t);
        em_format_distance(g->route.total_m, d, sizeof d);
        lv_obj_t *tl = label(row, F.m24, t, NULL);
        lv_obj_set_style_text_color(tl, lv_color_hex(sel ? C_GREEN : C_TEXT), 0);
        lv_obj_set_pos(tl, 8, 0);
        if (g->via[0]) snprintf(sub, sizeof sub, "%s \xc2\xb7 via %s", d, g->via);
        else snprintf(sub, sizeof sub, "%s", d);
        if (i == 0 && A.nroutes > 1) snprintf(sub + strlen(sub), sizeof sub - strlen(sub), "  \xc2\xb7  Fastest");
        else if (i > 0) {
            char extra[32];
            em_format_duration(g->route.total_s - A.routes[0]->route.total_s, extra, sizeof extra);
            snprintf(sub + strlen(sub), sizeof sub - strlen(sub), "  \xc2\xb7  %s slower", extra);
        }
        lv_obj_t *sl = label(row, F.r16, sub, &st_text2);
        lv_label_set_long_mode(sl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_size(sl, PANEL_W - 76, lv_font_get_line_height(F.r16));
        lv_obj_set_pos(sl, 8, 32);
    }
    // steps of the chosen route
    lv_obj_clean(route_steps);
    em_guide_t *g = A.preview;
    if (!g) return;
    for (int i = 0; i < g->nm; i++) {
        lv_obj_t *row = lv_obj_create(route_steps);
        lv_obj_add_style(row, &st_row, 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *ic = icon(row, F.i24, em_maneuver_icon(g->m[i].type), C_TEXT2);
        lv_obj_align(ic, LV_ALIGN_LEFT_MID, 0, 0);
        char text[160];
        if (g->m[i].type == EM_M_WAYPOINT && g->m[i].stop >= 1 && g->m[i].stop <= A.nstops)
            snprintf(text, sizeof text, "Arrive at %s", A.stops[g->m[i].stop - 1].name);
        else
            snprintf(text, sizeof text, "%s", g->m[i].text);
        lv_obj_t *tx = label(row, F.r16, text, &st_text);
        lv_label_set_long_mode(tx, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_width(tx, PANEL_W - 150);
        lv_obj_align(tx, LV_ALIGN_LEFT_MID, 40, 0);
        if (i + 1 < g->nm) {
            char seg[24];
            em_format_distance(g->m[i + 1].at_m - g->m[i].at_m, seg, sizeof seg);
            lv_obj_t *dl = label(row, F.r14, seg, &st_text2);
            lv_obj_align(dl, LV_ALIGN_RIGHT_MID, 0, 0);
        }
    }
}

void ui_route_ready(job_t *j) {
    if (mode != M_ROUTE) return;  // the caller frees the routes
    if (!j->ok) {
        lv_label_set_text(route_status, j->error[0] ? j->error : "No route found");
        show(route_status, true);
        return;
    }
    em_guide_t *gs[MAX_ROUTES] = {j->guide};
    int n = 1;
    for (int i = 0; i < j->nalts && n < MAX_ROUTES; i++) gs[n++] = j->alts[i];
    j->guide = NULL;
    j->nalts = 0;
    app_routes_set(gs, n);
    lv_label_set_text(route_status, "No GPS fix: the route starts from the middle of the map");
    show(route_status, route_from_map);
    lv_obj_remove_state(route_start, LV_STATE_DISABLED);
    refresh_route_panel();
    if (j->want_alts && !start_after_route) app_request_alternatives(j);
    // show every route option
    double la0 = 90, la1 = -90, lo0 = 180, lo1 = -180;
    for (int r = 0; r < A.nroutes; r++) {
        em_guide_t *g = A.routes[r];
        for (uint32_t k = 0; k < g->route.n_pts; k++) {
            double la = g->route.lat[k] * 1e-7, lo = g->route.lon[k] * 1e-7;
            la0 = fmin(la0, la);
            la1 = fmax(la1, la);
            lo0 = fmin(lo0, lo);
            lo1 = fmax(lo1, lo);
        }
    }
    app_camera_fit(la0, lo0, la1, lo1, PANEL_W + PAD * 2);
    if (start_after_route) {
        start_after_route = false;
        app_nav_start();
        set_mode(M_NAV);
    }
}

void ui_alternatives_ready(job_t *j) {
    if (mode != M_ROUTE || A.nroutes != 1 || !j->ok || j->nalts == 0) return;
    em_guide_t *gs[MAX_ROUTES] = {A.routes[0]};
    int n = 1;
    for (int i = 0; i < j->nalts && n < MAX_ROUTES; i++) gs[n++] = j->alts[i];
    A.routes[0] = NULL;  // keep the best route: it moves into the new list
    A.nroutes = 0;
    app_routes_set(gs, n);
    j->nalts = 0;
    refresh_route_panel();
}

static void close_route(lv_event_t *e) {
    (void)e;
    app_preview_set(NULL);
    A.nstops = 0;
    set_mode(M_PLACE);
}

static void on_start(lv_event_t *e) {
    (void)e;
    if (!A.preview) return;
    app_nav_start();
    set_mode(M_NAV);
}

// ------------------------------------------------------------------ navigation

static void on_exit_nav(lv_event_t *e) {
    (void)e;
    app_nav_stop();
    A.nresults = 0;
    set_mode(M_BROWSE);
    A.follow = A.fix.valid;
}

static void on_recenter(lv_event_t *e) {
    (void)e;
    A.follow = true;
    A.heading_up = !A.nav_north_up;
    show(nav_recenter, false);
}

void ui_nav_arrived(void) {
    show(arrive_card, true);
    lv_label_set_text(arrive_name, A.nav.dest.name);
}

static void on_arrive_done(lv_event_t *e) { on_exit_nav(e); }

// Lane arrows under the instruction (NULL hides them); the banner grows to fit.
static void nav_set_lanes(const em_maneuver_t *m) {
    static int shown = -1;
    static const em_maneuver_t *last;
    int want = m ? 1 : 0;
    if (want == shown && m == last) return;
    shown = want;
    last = m;
    lv_obj_clean(nav_lanes);
    show(nav_lanes, want);
    lv_obj_set_height(nav_banner, want ? 170 : 118);
    lv_obj_set_y(nav_stack, PAD + (want ? 170 : 118) + 6);
    if (!m) return;
    for (int i = 0; i < m->n_lanes; i++) {
        const em_lane_t *ln = &m->lanes[i];
        uint16_t d = ln->use ? ln->use : ln->dirs;
        const char *ic = ICON_STRAIGHT;
        if (d & EM_LANE_LEFT) ic = ICON_TURN_LEFT;
        else if (d & EM_LANE_SLIGHT_LEFT) ic = ICON_TURN_SLIGHT_LEFT;
        else if (d & EM_LANE_SHARP_LEFT) ic = ICON_TURN_SHARP_LEFT;
        else if (d & EM_LANE_UTURN) ic = ICON_U_TURN_LEFT;
        else if (d & EM_LANE_THROUGH) ic = ICON_STRAIGHT;
        else if (d & EM_LANE_RIGHT) ic = ICON_TURN_RIGHT;
        else if (d & EM_LANE_SLIGHT_RIGHT) ic = ICON_TURN_SLIGHT_RIGHT;
        else if (d & EM_LANE_SHARP_RIGHT) ic = ICON_TURN_SHARP_RIGHT;
        else if (d & EM_LANE_MERGE) ic = ICON_MERGE;
        lv_obj_t *l = icon(nav_lanes, F.i32, ic, 0xFFFFFF);
        lv_obj_set_style_text_opa(l, ln->use ? LV_OPA_COVER : LV_OPA_40, 0);
    }
}

static void update_nav(void) {
    if (mode != M_NAV || !A.nav.guide) return;
    em_guide_t *g = A.nav.guide;
    char d[32];
    if (A.nav.rerouting) {
        lv_label_set_text(nav_icon, ICON_ALT_ROUTE);
        lv_label_set_text(nav_dist, "Rerouting...");
        lv_label_set_text(nav_road, "");
        show(nav_then, false);
    } else if (!A.nav.have_state) {
        lv_label_set_text(nav_icon, em_maneuver_icon(g->m[0].type));
        lv_label_set_text(nav_dist, g->m[0].road[0] ? g->m[0].road : "Head to the route");
        lv_label_set_text(nav_road, A.fix.valid ? "" : "Waiting for GPS...");
        show(nav_then, false);
    } else {
        const em_guide_state_t *st = &A.nav.st;
        const em_maneuver_t *m = &g->m[st->next];
        lv_label_set_text(nav_icon, em_maneuver_icon(m->type));
        em_format_distance(st->to_next_m, d, sizeof d);
        lv_label_set_text(nav_dist, d);
        int si = A.nav.stops_base + m->stop - 1;
        if (m->type == EM_M_ARRIVE) lv_label_set_text(nav_road, A.nav.dest.name);
        else if (m->type == EM_M_WAYPOINT && si >= 0 && si < A.nav.nstops) lv_label_set_text(nav_road, A.nav.stops[si].name);
        else if (m->road[0]) lv_label_set_text(nav_road, m->road);
        else lv_label_set_text(nav_road, m->text);
        // lane arrows for the next maneuver, once it's within a mile
        bool lanes = m->n_lanes > 0 && st->to_next_m < 1600;
        nav_set_lanes(lanes ? m : NULL);
        // camera ahead
        if (st->cam_kind) {
            char cd[24], ct[64];
            em_format_distance(st->cam_dist_m, cd, sizeof cd);
            if (st->cam_kind == EM_CAM_RED_LIGHT) snprintf(ct, sizeof ct, "Red-light camera \xc2\xb7 %s", cd);
            else if (st->cam_limit_mph) snprintf(ct, sizeof ct, "Speed camera (%d) \xc2\xb7 %s", st->cam_limit_mph, cd);
            else snprintf(ct, sizeof ct, "Speed camera \xc2\xb7 %s", cd);
            lv_label_set_text(nav_cam_lbl, ct);
        }
        show(nav_cam, st->cam_kind != 0);
        // "Then": the following maneuver comes soon after
        bool then = st->next + 1 < g->nm && g->m[st->next + 1].at_m - m->at_m < 300 && m->type != EM_M_ARRIVE;
        show(nav_then, then);
        if (then) lv_label_set_text(nav_then_icon, em_maneuver_icon(g->m[st->next + 1].type));
        char t[32], dd[32], sub[96];
        em_format_duration(st->remaining_s, t, sizeof t);
        em_format_distance(st->remaining_m, dd, sizeof dd);
        lv_label_set_text(nav_eta, t);
        int left = app_stops_remaining();
        if (left > 0) snprintf(sub, sizeof sub, "%s \xc2\xb7 %d stop%s", dd, left, left == 1 ? "" : "s");
        else snprintf(sub, sizeof sub, "%s", dd);
        lv_label_set_text(nav_eta_sub, sub);
    }
    // "Arrived at <stop>" for a few seconds
    bool toast = app_now_s() < A.nav.stop_msg_until;
    if (toast) lv_label_set_text(nav_toast_lbl, A.nav.stop_msg);
    show(nav_toast, toast);
    // speed, speed limit, speeding
    int mph = A.fix.valid ? (int)lroundf(A.fix.speed_mps * 2.23694f) : 0;
    int limit = A.nav.have_state ? A.nav.st.limit_mph : 0;
    char sp[16];
    snprintf(sp, sizeof sp, "%d", mph);
    lv_label_set_text(nav_speed_lbl, sp);
    bool speeding = limit > 0 && mph > limit + 2;
    lv_obj_set_style_text_color(nav_speed_lbl, lv_color_hex(speeding ? 0xD93025 : C_TEXT), 0);
    lv_obj_set_style_border_color(nav_speed, lv_color_hex(0xD93025), 0);
    lv_obj_set_style_border_width(nav_speed, speeding ? 3 : 0, 0);
    show(nav_limit, limit > 0);
    if (limit > 0) {
        char ls[8];
        snprintf(ls, sizeof ls, "%d", limit);
        lv_label_set_text(nav_limit_num, ls);
    }
}

// ------------------------------------------------------------------ settings

static void on_theme(lv_event_t *e) {
    intptr_t t = (intptr_t)lv_event_get_user_data(e);
    app_set_theme((int)t);
}

static void on_search_scope(lv_event_t *e) {
    (void)e;
    A.search_all = !A.search_all;
    app_save_settings();
}

static void on_trip_reset(lv_event_t *e) {
    (void)e;
    app_trip_reset();
}

static void on_clear_history(lv_event_t *e) {
    (void)e;
    app_history_clear();
}

// ------------------------------------------------------------------ build

static lv_obj_t *side_panel(void) {
    lv_obj_t *p = lv_obj_create(lv_screen_active());
    card(p);
    lv_obj_set_size(p, PANEL_W, A.cfg.height - PAD * 2);
    lv_obj_set_pos(p, PAD, PAD);
    return p;
}

static lv_obj_t *header(lv_obj_t *panel, lv_event_cb_t back_cb, const char *back_icon) {
    lv_obj_t *h = box(panel);
    lv_obj_set_size(h, LV_PCT(100), 60);
    lv_obj_t *b = lv_button_create(h);
    plain(b);
    lv_obj_set_size(b, 48, 48);
    lv_obj_align(b, LV_ALIGN_LEFT_MID, 6, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *ic = label(b, F.i24, back_icon, &st_text2);
    lv_obj_center(ic);
    lv_obj_add_event_cb(b, back_cb, LV_EVENT_CLICKED, NULL);
    return h;
}

static void build_browse(lv_obj_t *scr) {
    int W = A.cfg.width, H = A.cfg.height;
    search_bar = lv_obj_create(scr);
    card(search_bar);
    lv_obj_set_style_radius(search_bar, 26, 0);
    lv_obj_set_size(search_bar, PANEL_W, 52);
    lv_obj_set_pos(search_bar, PAD + 4, PAD + 4);
    lv_obj_add_flag(search_bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(search_bar, open_search, LV_EVENT_CLICKED, NULL);
    lv_obj_t *si = label(search_bar, F.i24, ICON_SEARCH, &st_text2);
    lv_obj_align(si, LV_ALIGN_LEFT_MID, 16, 0);
    search_bar_label = label(search_bar, F.r18, "Search here", &st_text2);
    lv_obj_align(search_bar_label, LV_ALIGN_LEFT_MID, 52, 0);

    btn_layers = round_button(scr, ICON_LAYERS, 48, on_settings, NULL);
    lv_obj_set_pos(btn_layers, W - 48 - PAD - 4, PAD + 6);
    btn_compass = round_button(scr, ICON_NAVIGATION, 48, on_compass, &compass_icon);
    lv_obj_set_pos(btn_compass, W - 48 - PAD - 4, PAD + 66);
    lv_obj_set_style_text_color(compass_icon, lv_color_hex(0xEA4335), 0);
    lv_obj_set_style_transform_pivot_x(compass_icon, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(compass_icon, LV_PCT(50), 0);

    btn_zoom = lv_obj_create(scr);
    lv_obj_add_style(btn_zoom, &st_round_btn, 0);
    lv_obj_set_style_radius(btn_zoom, 24, 0);
    lv_obj_remove_flag(btn_zoom, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(btn_zoom, 48, 100);
    lv_obj_set_pos(btn_zoom, W - 48 - PAD - 4, H - 64 - 64 - 112 - PAD);
    for (int i = 0; i < 2; i++) {
        lv_obj_t *b = lv_button_create(btn_zoom);
        plain(b);
        lv_obj_set_size(b, 48, 50);
        lv_obj_set_pos(b, 0, i * 50);
        lv_obj_t *ic = label(b, F.i24, i == 0 ? ICON_ADD : ICON_REMOVE, &st_text2);
        lv_obj_center(ic);
        lv_obj_add_event_cb(b, i == 0 ? on_zoom_in : on_zoom_out, LV_EVENT_CLICKED, NULL);
    }
    btn_loc = round_button(scr, ICON_GPS_NOT_FIXED, 56, on_locate, &loc_icon);
    lv_obj_set_pos(btn_loc, W - 56 - PAD, H - 56 - 64 - PAD - 12);
    btn_dir = lv_button_create(scr);
    lv_obj_set_size(btn_dir, 56, 56);
    lv_obj_set_style_radius(btn_dir, 16, 0);
    lv_obj_set_style_bg_color(btn_dir, lv_color_hex(0x1A73E8), 0);
    lv_obj_set_style_shadow_width(btn_dir, 12, 0);
    lv_obj_set_style_shadow_opa(btn_dir, LV_OPA_30, 0);
    lv_obj_set_pos(btn_dir, W - 56 - PAD, H - 56 - PAD);
    lv_obj_t *di = icon(btn_dir, F.i24, ICON_DIRECTIONS, 0xFFFFFF);
    lv_obj_center(di);
    lv_obj_add_event_cb(btn_dir, on_directions_fab, LV_EVENT_CLICKED, NULL);

    gps_chip = lv_obj_create(scr);
    card(gps_chip);
    lv_obj_set_style_radius(gps_chip, 18, 0);
    lv_obj_set_size(gps_chip, LV_SIZE_CONTENT, 36);
    lv_obj_set_style_pad_hor(gps_chip, 14, 0);
    lv_obj_align(gps_chip, LV_ALIGN_BOTTOM_LEFT, PAD + 4, -PAD - 4);
    gps_chip_label = label(gps_chip, F.r14, ICON_GPS_NOT_FIXED "  Looking for GPS...", &st_text2);
    lv_obj_center(gps_chip_label);
}

static void build_search(lv_obj_t *scr) {
    search_panel = side_panel();
    lv_obj_t *h = header(search_panel, close_search, ICON_ARROW_BACK);
    search_ta = lv_textarea_create(h);
    lv_textarea_set_one_line(search_ta, true);
    lv_textarea_set_placeholder_text(search_ta, "Search here");
    lv_obj_set_style_text_font(search_ta, F.r18, 0);
    lv_obj_add_style(search_ta, &st_text, 0);
    lv_obj_set_style_bg_opa(search_ta, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(search_ta, 0, 0);
    lv_obj_set_style_border_width(search_ta, 0, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_width(search_ta, 0, LV_STATE_FOCUSED);
    lv_obj_set_size(search_ta, PANEL_W - 70, 48);
    lv_obj_align(search_ta, LV_ALIGN_LEFT_MID, 56, 2);
    lv_obj_add_event_cb(search_ta, on_ta_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(search_ta, on_ta_click, LV_EVENT_CLICKED, NULL);
    divider(search_panel);
    chip_row = box(search_panel);
    lv_obj_set_size(chip_row, PANEL_W, 52);
    lv_obj_set_pos(chip_row, 0, 61);
    lv_obj_add_flag(chip_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(chip_row, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(chip_row, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_flex_flow(chip_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chip_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(chip_row, 8, 0);
    lv_obj_set_style_pad_left(chip_row, 12, 0);
    static const struct {
        const char *ic, *text, *query;
    } chips[] = {
        {ICON_LOCAL_GAS_STATION, "Gas", "gas station"},      {ICON_RESTAURANT, "Restaurants", "restaurant"},
        {ICON_LOCAL_CAFE, "Coffee", "coffee"},               {ICON_LOCAL_GROCERY_STORE, "Groceries", "grocery"},
        {ICON_HOTEL, "Hotels", "hotel"},                     {ICON_LOCAL_PARKING, "Parking", "parking"},
        {ICON_LOCAL_PHARMACY, "Pharmacies", "pharmacy"},     {ICON_EV_STATION, "EV charging", "ev charging station"},
        {ICON_LOCAL_ATM, "ATMs", "atm"},                     {ICON_LOCAL_HOSPITAL, "Hospitals", "hospital"},
    };
    for (unsigned i = 0; i < sizeof chips / sizeof chips[0]; i++) {
        lv_obj_t *c = lv_button_create(chip_row);
        lv_obj_add_style(c, &st_chip, 0);
        lv_obj_set_height(c, 36);
        lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(c, 6, 0);
        lv_obj_set_style_pad_ver(c, 0, 0);
        label(c, F.i20, chips[i].ic, &st_text2);
        label(c, F.m16, chips[i].text, &st_text);
        lv_obj_add_event_cb(c, on_chip, LV_EVENT_CLICKED, (void *)chips[i].query);
    }
    lv_obj_t *d2 = divider(search_panel);
    lv_obj_set_pos(d2, 0, 113);
    search_status = label(search_panel, F.r16, "", &st_text2);
    lv_obj_set_pos(search_status, 20, 124);
    results_list = box(search_panel);
    lv_obj_set_pos(results_list, 0, 114);
    lv_obj_set_size(results_list, PANEL_W, A.cfg.height - PAD * 2 - 114);
    lv_obj_add_flag(results_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(results_list, LV_DIR_VER);
    lv_obj_set_flex_flow(results_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_radius(results_list, 16, 0);
    lv_obj_set_style_clip_corner(results_list, true, 0);

    kb = lv_keyboard_create(scr);
    lv_obj_set_size(kb, A.cfg.width, 250);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, search_ta);
    // Roboto for letters, LVGL's built-in font for the key symbols (backspace, enter...)
    static lv_font_t *kbfont;
    kbfont = lv_tiny_ttf_create_data(A.cfg.font_data[1], A.cfg.font_size[1], 20);
    if (kbfont) kbfont->fallback = &lv_font_montserrat_20;
    else kbfont = (lv_font_t *)&lv_font_montserrat_20;
    lv_obj_set_style_text_font(kb, kbfont, 0);
    lv_obj_set_style_text_font(kb, kbfont, LV_PART_ITEMS);
    lv_obj_add_event_cb(kb, on_kb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(kb, on_kb, LV_EVENT_CANCEL, NULL);
    show(kb, false);
}

static void build_place(void) {
    place_panel = side_panel();
    lv_obj_t *h = header(place_panel, close_place, ICON_CLOSE);
    (void)h;
    lv_obj_t *col = box(place_panel);
    lv_obj_set_pos(col, 20, 52);
    lv_obj_set_size(col, PANEL_W - 40, A.cfg.height - PAD * 2 - 60);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 6, 0);
    place_title = label(col, F.m24, "", &st_text);
    lv_label_set_long_mode(place_title, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(place_title, LV_PCT(100));
    place_sub = label(col, F.r16, "", &st_text2);
    place_dist = label(col, F.r16, "", &st_text2);
    lv_obj_t *btns = box(col);
    lv_obj_set_size(btns, LV_PCT(100), 60);
    lv_obj_set_flex_flow(btns, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btns, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btns, 10, 0);
    pill_button(btns, ICON_DIRECTIONS, "Directions", true, on_directions);
    pill_button(btns, ICON_NAVIGATION, "Start", false, on_start_now);
    lv_obj_t *sv = pill_button(btns, ICON_STAR_BORDER, "Save", false, on_save);
    place_save_ic = lv_obj_get_child(sv, 0);
    place_save_lbl = lv_obj_get_child(sv, 1);
    lv_obj_t *tags = box(col);
    lv_obj_set_size(tags, LV_PCT(100), 40);
    lv_obj_set_flex_flow(tags, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(tags, 8, 0);
    for (int i = 0; i < 2; i++) {
        lv_obj_t *c = lv_button_create(tags);
        lv_obj_add_style(c, &st_chip, 0);
        lv_obj_set_height(c, 36);
        lv_obj_set_style_pad_ver(c, 0, 0);
        lv_obj_t *l = label(c, F.r16, "", &st_text);
        lv_obj_center(l);
        lv_obj_add_event_cb(c, on_set_tag, LV_EVENT_CLICKED, (void *)(intptr_t)(i == 0 ? SAVED_HOME : SAVED_WORK));
        if (i == 0) place_home_btn = c;
        else place_work_btn = c;
    }
    divider(col);
    place_addr = label(col, F.r16, "", &st_text);
    lv_label_set_long_mode(place_addr, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(place_addr, LV_PCT(100));
    lv_obj_t **rows[3] = {&place_phone, &place_web, &place_coord};
    for (int i = 0; i < 3; i++) {
        *rows[i] = label(col, F.r16, "", &st_text2);
        lv_label_set_long_mode(*rows[i], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(*rows[i], LV_PCT(100));
    }
    place_error = label(col, F.r16, "", &st_text2);
}

static void build_route(void) {
    route_panel = side_panel();
    lv_obj_set_flex_flow(route_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(route_panel, 0, 0);
    // top: back button + stops list
    lv_obj_t *top = box(route_panel);
    lv_obj_set_size(top, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_top(top, 8, 0);
    lv_obj_set_style_pad_bottom(top, 4, 0);
    lv_obj_t *b = lv_button_create(top);
    plain(b);
    lv_obj_set_size(b, 48, 48);
    lv_obj_set_pos(b, 6, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *bi = label(b, F.i24, ICON_ARROW_BACK, &st_text2);
    lv_obj_center(bi);
    lv_obj_add_event_cb(b, close_route, LV_EVENT_CLICKED, NULL);
    route_stops = box(top);
    lv_obj_set_size(route_stops, PANEL_W - 76, LV_SIZE_CONTENT);
    lv_obj_set_pos(route_stops, 64, 4);
    lv_obj_set_flex_flow(route_stops, LV_FLEX_FLOW_COLUMN);
    // actions: add stop, options
    lv_obj_t *acts = box(route_panel);
    lv_obj_set_size(acts, LV_PCT(100), 46);
    lv_obj_set_flex_flow(acts, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(acts, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_left(acts, 64, 0);
    lv_obj_set_style_pad_column(acts, 8, 0);
    static const struct {
        const char *ic, *text;
        lv_event_cb_t cb;
    } a[] = {{ICON_ADD_LOCATION_ALT, "Add stop", on_add_stop}, {ICON_TUNE, "Options", on_route_options}};
    for (int i = 0; i < 2; i++) {
        lv_obj_t *c = lv_button_create(acts);
        lv_obj_add_style(c, &st_chip, 0);
        lv_obj_set_height(c, 36);
        lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(c, 6, 0);
        lv_obj_set_style_pad_ver(c, 0, 0);
        label(c, F.i20, a[i].ic, &st_text2);
        label(c, F.m16, a[i].text, &st_text);
        lv_obj_add_event_cb(c, a[i].cb, LV_EVENT_CLICKED, NULL);
    }
    // avoid options (hidden until "Options")
    route_opts = box(route_panel);
    lv_obj_set_size(route_opts, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(route_opts, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_left(route_opts, 64, 0);
    lv_obj_set_style_pad_right(route_opts, 12, 0);
    lv_obj_set_style_pad_column(route_opts, 8, 0);
    lv_obj_set_style_pad_row(route_opts, 6, 0);
    lv_obj_set_style_pad_bottom(route_opts, 6, 0);
    static const char *names[3] = {"Avoid tolls", "Avoid highways", "Avoid ferries"};
    static const unsigned bits[3] = {EM_AVOID_TOLLS, EM_AVOID_HIGHWAYS, EM_AVOID_FERRIES};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *c = lv_button_create(route_opts);
        lv_obj_add_style(c, &st_chip, 0);
        lv_obj_set_height(c, 36);
        lv_obj_set_style_pad_ver(c, 0, 0);
        lv_obj_t *l = label(c, F.m16, names[i], &st_text);
        lv_obj_center(l);
        lv_obj_add_event_cb(c, on_avoid, LV_EVENT_CLICKED, (void *)(intptr_t)bits[i]);
        avoid_chip[i] = c;
    }
    route_opts_note = label(route_opts, F.r14, "These need the newer map data on the SD card.", &st_text2);
    show(route_opts, false);
    divider(route_panel);
    // route options, status, start
    route_list = box(route_panel);
    lv_obj_set_size(route_list, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(route_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_left(route_list, 48, 0);
    lv_obj_set_style_pad_top(route_list, 4, 0);
    route_status = label(route_panel, F.r16, "", &st_text2);
    lv_label_set_long_mode(route_status, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(route_status, PANEL_W - 76);
    lv_obj_set_style_pad_left(route_status, 56, 0);
    lv_obj_t *sr = box(route_panel);
    lv_obj_set_size(sr, LV_PCT(100), 58);
    route_start = pill_button(sr, ICON_NAVIGATION, "Start", true, on_start);
    lv_obj_set_pos(route_start, 56, 6);
    divider(route_panel);
    route_steps = box(route_panel);
    lv_obj_set_width(route_steps, PANEL_W);
    lv_obj_set_flex_grow(route_steps, 1);
    lv_obj_add_flag(route_steps, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(route_steps, LV_DIR_VER);
    lv_obj_set_flex_flow(route_steps, LV_FLEX_FLOW_COLUMN);
}

static void build_nav(lv_obj_t *scr) {
    nav_banner = lv_obj_create(scr);
    plain(nav_banner);
    lv_obj_set_style_bg_opa(nav_banner, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(nav_banner, lv_color_hex(C_NAV), 0);
    lv_obj_set_style_radius(nav_banner, 14, 0);
    lv_obj_set_style_shadow_width(nav_banner, 16, 0);
    lv_obj_set_style_shadow_opa(nav_banner, LV_OPA_30, 0);
    lv_obj_set_size(nav_banner, PANEL_W + 40, 118);
    lv_obj_set_pos(nav_banner, PAD, PAD);
    nav_icon = icon(nav_banner, F.i48, ICON_STRAIGHT, 0xFFFFFF);
    lv_obj_align(nav_icon, LV_ALIGN_LEFT_MID, 18, 0);
    nav_dist = label(nav_banner, F.b40, "", NULL);
    lv_obj_set_style_text_color(nav_dist, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_pos(nav_dist, 92, 12);
    nav_road = label(nav_banner, F.m24, "", NULL);
    lv_obj_set_style_text_color(nav_road, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_long_mode(nav_road, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(nav_road, PANEL_W - 70);
    lv_obj_set_pos(nav_road, 92, 70);
    nav_lanes = box(nav_banner);
    lv_obj_set_size(nav_lanes, PANEL_W, 44);
    lv_obj_set_pos(nav_lanes, 92, 116);
    lv_obj_set_flex_flow(nav_lanes, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(nav_lanes, 10, 0);
    show(nav_lanes, false);
    // stack under the banner: "Then", camera warning, stop arrival
    nav_stack = box(scr);
    lv_obj_set_size(nav_stack, PANEL_W + 40, LV_SIZE_CONTENT);
    lv_obj_set_pos(nav_stack, PAD, PAD + 118 + 6);
    lv_obj_set_flex_flow(nav_stack, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(nav_stack, 6, 0);
    lv_obj_remove_flag(nav_stack, LV_OBJ_FLAG_CLICKABLE);
    nav_then = lv_obj_create(nav_stack);
    plain(nav_then);
    lv_obj_set_style_bg_opa(nav_then, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(nav_then, lv_color_hex(C_NAV2), 0);
    lv_obj_set_style_radius(nav_then, 12, 0);
    lv_obj_set_size(nav_then, 140, 44);
    lv_obj_t *tl = label(nav_then, F.m18, "Then", NULL);
    lv_obj_set_style_text_color(tl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_align(tl, LV_ALIGN_LEFT_MID, 16, 0);
    nav_then_icon = icon(nav_then, F.i32, ICON_TURN_LEFT, 0xFFFFFF);
    lv_obj_align(nav_then_icon, LV_ALIGN_LEFT_MID, 78, 0);
    show(nav_then, false);
    for (int k = 0; k < 2; k++) {
        lv_obj_t *c = lv_obj_create(nav_stack);
        card(c);
        lv_obj_set_style_radius(c, 12, 0);
        lv_obj_set_size(c, LV_SIZE_CONTENT, 44);
        lv_obj_set_style_pad_hor(c, 14, 0);
        lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(c, 10, 0);
        lv_obj_t *ic = icon(c, F.i24, k == 0 ? ICON_PHOTO_CAMERA : ICON_FLAG, k == 0 ? 0xE37400 : 0x188038);
        lv_obj_t *l = label(c, F.m18, "", &st_text);
        show(c, false);
        if (k == 0) {
            nav_cam = c;
            nav_cam_icon = ic;
            nav_cam_lbl = l;
        } else {
            nav_toast = c;
            nav_toast_lbl = l;
        }
    }

    nav_bottom = lv_obj_create(scr);
    card(nav_bottom);
    lv_obj_set_size(nav_bottom, PANEL_W + 40, 92);
    lv_obj_set_pos(nav_bottom, PAD, A.cfg.height - 92 - PAD);
    lv_obj_t *x = lv_button_create(nav_bottom);
    lv_obj_set_size(x, 56, 56);
    lv_obj_set_style_radius(x, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(x, lv_color_hex(0xEA4335), 0);
    lv_obj_set_style_shadow_width(x, 0, 0);
    lv_obj_align(x, LV_ALIGN_LEFT_MID, 18, 0);
    lv_obj_t *xi = icon(x, F.i24, ICON_CLOSE, 0xFFFFFF);
    lv_obj_center(xi);
    lv_obj_add_event_cb(x, on_exit_nav, LV_EVENT_CLICKED, NULL);
    nav_eta = label(nav_bottom, F.b28, "", NULL);
    lv_obj_set_pos(nav_eta, 96, 14);
    nav_eta_sub = label(nav_bottom, F.r16, "", &st_text2);
    lv_obj_set_pos(nav_eta_sub, 96, 54);
    nav_recenter = pill_button(scr, ICON_NAVIGATION, "Re-center", false, on_recenter);
    lv_obj_add_style(nav_recenter, &st_card, 0);
    lv_obj_set_style_radius(nav_recenter, 22, 0);
    lv_obj_set_pos(nav_recenter, PAD + 4, A.cfg.height - 92 - PAD - 60);
    show(nav_recenter, false);
    nav_speed = lv_obj_create(scr);
    card(nav_speed);
    lv_obj_set_style_radius(nav_speed, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(nav_speed, 64, 64);
    lv_obj_set_pos(nav_speed, PANEL_W + 40 + PAD * 2, A.cfg.height - 64 - PAD - 14);
    nav_speed_lbl = label(nav_speed, F.m24, "0", &st_text);
    lv_obj_align(nav_speed_lbl, LV_ALIGN_CENTER, 0, -6);
    lv_obj_t *mph = label(nav_speed, F.r14, "mph", &st_text2);
    lv_obj_align(mph, LV_ALIGN_CENTER, 0, 16);
    // US speed limit sign
    nav_limit = lv_obj_create(scr);
    plain(nav_limit);
    lv_obj_set_style_bg_opa(nav_limit, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(nav_limit, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_color(nav_limit, lv_color_hex(0x000000), 0);
    lv_obj_set_style_border_width(nav_limit, 2, 0);
    lv_obj_set_style_radius(nav_limit, 8, 0);
    lv_obj_set_style_shadow_width(nav_limit, 10, 0);
    lv_obj_set_style_shadow_opa(nav_limit, LV_OPA_30, 0);
    lv_obj_set_size(nav_limit, 58, 74);
    lv_obj_set_pos(nav_limit, PANEL_W + 40 + PAD * 2 + 64 + 8, A.cfg.height - 74 - PAD - 9);
    lv_obj_t *sl = label(nav_limit, F.m16, "SPEED\nLIMIT", NULL);
    lv_obj_set_style_text_font(sl, F.r14, 0);
    lv_obj_set_style_text_color(sl, lv_color_hex(0x000000), 0);
    lv_obj_set_style_text_align(sl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_line_space(sl, -3, 0);
    lv_obj_align(sl, LV_ALIGN_TOP_MID, 0, 3);
    nav_limit_num = label(nav_limit, F.b28, "", NULL);
    lv_obj_set_style_text_color(nav_limit_num, lv_color_hex(0x000000), 0);
    lv_obj_align(nav_limit_num, LV_ALIGN_BOTTOM_MID, 0, -1);
    show(nav_limit, false);

    arrive_card = lv_obj_create(scr);
    card(arrive_card);
    lv_obj_set_size(arrive_card, PANEL_W + 40, 150);
    lv_obj_set_pos(arrive_card, PAD, PAD);
    lv_obj_t *fl = icon(arrive_card, F.i32, ICON_FLAG, 0xEA4335);
    lv_obj_set_pos(fl, 20, 22);
    lv_obj_t *al = label(arrive_card, F.m24, "You have arrived", &st_text);
    lv_obj_set_pos(al, 64, 20);
    arrive_name = label(arrive_card, F.r16, "", &st_text2);
    lv_label_set_long_mode(arrive_name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(arrive_name, PANEL_W - 40);
    lv_obj_set_pos(arrive_name, 64, 56);
    lv_obj_t *done = pill_button(arrive_card, ICON_CHECK, "Done", true, on_arrive_done);
    lv_obj_set_pos(done, 64, 90);
    show(arrive_card, false);
}

static void build_settings(lv_obj_t *scr) {
    settings_panel = lv_obj_create(scr);
    card(settings_panel);
    lv_obj_set_size(settings_panel, 340, A.cfg.height - PAD * 2 - 12);
    lv_obj_add_flag(settings_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(settings_panel, LV_DIR_VER);
    lv_obj_align(settings_panel, LV_ALIGN_TOP_RIGHT, -PAD - 60, PAD + 6);
    lv_obj_set_flex_flow(settings_panel, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(settings_panel, 18, 0);
    lv_obj_set_style_pad_row(settings_panel, 10, 0);
    label(settings_panel, F.m18, "Map theme", &st_text);
    lv_obj_t *row = box(settings_panel);
    lv_obj_set_size(row, LV_PCT(100), 44);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, 8, 0);
    static const char *names[] = {"Auto", "Light", "Dark"};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *c = lv_button_create(row);
        lv_obj_add_style(c, &st_chip, 0);
        lv_obj_set_height(c, 40);
        label(c, F.m16, names[i], &st_text);
        lv_obj_add_event_cb(c, on_theme, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        theme_chip[i] = c;
    }
    label(settings_panel, F.m18, "Search", &st_text);
    lv_obj_t *sc = lv_button_create(settings_panel);
    lv_obj_add_style(sc, &st_chip, 0);
    lv_obj_set_height(sc, 40);
    scope_label = label(sc, F.m16, "", &st_text);
    lv_obj_add_event_cb(sc, on_search_scope, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ch = lv_button_create(settings_panel);
    lv_obj_add_style(ch, &st_chip, 0);
    lv_obj_set_height(ch, 40);
    label(ch, F.m16, "Clear recent searches", &st_text);
    lv_obj_add_event_cb(ch, on_clear_history, LV_EVENT_CLICKED, NULL);
    label(settings_panel, F.m18, "Trip", &st_text);
    trip_label = label(settings_panel, F.r16, "", &st_text);
    lv_obj_t *tr = lv_button_create(settings_panel);
    lv_obj_add_style(tr, &st_chip, 0);
    lv_obj_set_height(tr, 40);
    label(tr, F.m16, "Reset trip", &st_text);
    lv_obj_add_event_cb(tr, on_trip_reset, LV_EVENT_CLICKED, NULL);
    settings_info = label(settings_panel, F.r14, "", &st_text2);
    lv_label_set_long_mode(settings_info, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(settings_info, LV_PCT(100));
    show(settings_panel, false);
}

static lv_font_t *ttf(int slot, int px) {
    if (!A.cfg.font_data[slot]) return (lv_font_t *)LV_FONT_DEFAULT;
    lv_font_t *f = lv_tiny_ttf_create_data(A.cfg.font_data[slot], A.cfg.font_size[slot], px);
    return f ? f : (lv_font_t *)LV_FONT_DEFAULT;
}

void ui_create(void) {
    set_colors(false);
    // Roboto with Material Icons as fallback, so text can include icons
    F.i20 = ttf(4, 20);
    F.i24 = ttf(4, 24);
    F.i32 = ttf(4, 32);
    F.i48 = ttf(4, 56);
    F.r14 = ttf(0, 14);
    F.r16 = ttf(0, 16);
    F.r18 = ttf(0, 18);
    F.m16 = ttf(1, 16);
    F.m18 = ttf(1, 18);
    F.m20 = ttf(1, 20);
    F.m24 = ttf(1, 24);
    F.b28 = ttf(2, 28);
    F.b40 = ttf(2, 40);
    F.r14->fallback = F.i20;
    F.r16->fallback = F.i20;
    F.r18->fallback = F.i20;
    F.m16->fallback = F.i20;
    F.m18->fallback = F.i20;
    init_styles();
    apply_style_colors();

    lv_obj_t *scr = lv_screen_active();
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0xF6F5F4), 0);
    map_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    map_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    map_dsc.header.w = A.cfg.width;
    map_dsc.header.h = A.cfg.height;
    map_dsc.header.stride = A.cfg.width * 2;
    map_dsc.data_size = A.cfg.width * A.cfg.height * 2;
    map_dsc.data = (const uint8_t *)A.mapbuf;
    map_img = lv_image_create(scr);
    lv_image_set_src(map_img, &map_dsc);
    lv_obj_set_pos(map_img, 0, 0);
    lv_obj_add_flag(map_img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(map_img, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(map_img, map_event, LV_EVENT_ALL, NULL);

    build_browse(scr);
    build_search(scr);
    build_place();
    build_route();
    build_nav(scr);
    build_settings(scr);
    set_mode(M_BROWSE);
    if (A.nmaps == 0 && A.nsearch == 0 && !A.router) {
        // nothing on the card: say what to do
        lv_obj_t *c = lv_obj_create(scr);
        card(c);
        lv_obj_set_size(c, 520, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_all(c, 24, 0);
        lv_obj_center(c);
        lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(c, 10, 0);
        label(c, F.m20, "No map data found", &st_text);
        char msg[300];
        snprintf(msg, sizeof msg,
                 "Put the espmaps folder on the microSD card (%s). The download scripts are in the newest "
                 "Map data release of the espmaps GitHub repository.",
                 A.cfg.data_root);
        lv_obj_t *l = label(c, F.r16, msg, &st_text2);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
        lv_obj_set_width(l, LV_PCT(100));
    }
}

void ui_apply_theme(void) {
    set_colors(A.night);
    apply_style_colors();
    if (route_list && mode == M_ROUTE) refresh_route_panel();
    if (nav_eta) lv_obj_set_style_text_color(nav_eta, lv_color_hex(C_GREEN), 0);
    if (kb) {
        lv_obj_set_style_bg_color(kb, lv_color_hex(A.night ? 0x202124 : 0xE8EAED), 0);
        lv_obj_set_style_bg_color(kb, lv_color_hex(A.night ? 0x3C4043 : 0xFFFFFF), LV_PART_ITEMS);
        lv_obj_set_style_text_color(kb, lv_color_hex(C_TEXT), LV_PART_ITEMS);
    }
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(A.night ? 0x242F3E : 0xF6F5F4), 0);
}

void ui_map_updated(void) {
    if (!map_img) return;
    lv_image_cache_drop(&map_dsc);
    lv_obj_invalidate(map_img);
}

void ui_tick(void) {
    // debounced type-ahead search
    if (search_due > 0 && app_now_s() >= search_due) {
        search_due = 0;
        const char *q = lv_textarea_get_text(search_ta);
        if (q[0]) run_search(q);
        else {
            A.nresults = 0;
            fill_list_history();
        }
    }
    // compass shows when the map is rotated
    bool rotated = fabs(em_angle_diff(A.cam.bearing, 0)) > 1;
    // in navigation the compass is always there: tap for north-up / heading-up
    show(btn_compass, (rotated && (mode == M_BROWSE || mode == M_PLACE)) || mode == M_NAV);
    lv_obj_set_y(btn_compass, mode == M_NAV ? PAD + 6 : PAD + 66);
    lv_obj_set_style_transform_rotation(compass_icon, (int32_t)(-A.cam.bearing * 10), 0);
    show(btn_zoom, mode != M_NAV);
    show(btn_loc, mode == M_BROWSE || mode == M_PLACE || mode == M_SEARCH);
    // GPS status
    static int last_state = -1;
    int state = A.fix.valid ? (app_now_s() - A.fix_time < 5 ? 2 : 1) : 0;
    if (state != last_state) {
        last_state = state;
        lv_label_set_text(loc_icon, state == 2 ? ICON_GPS_FIXED : ICON_GPS_NOT_FIXED);
        if (state == 0) lv_label_set_text(gps_chip_label, ICON_GPS_NOT_FIXED "  Looking for GPS...");
        else if (state == 1) lv_label_set_text(gps_chip_label, ICON_GPS_NOT_FIXED "  GPS signal lost");
    }
    lv_obj_set_style_text_color(loc_icon, lv_color_hex(A.follow ? C_BLUE : C_TEXT2), 0);
    show(gps_chip, state != 2 && mode == M_BROWSE);
    if (settings_panel && !lv_obj_has_flag(settings_panel, LV_OBJ_FLAG_HIDDEN)) {
        char info[256];
        snprintf(info, sizeof info,
                 "Map packs: %d  Search packs: %d\nRouting: %s\nGPS: %s, %d satellites\nStarted in %.0f ms",
                 A.nmaps, A.nsearch, A.router ? "ready" : "missing", A.fix.valid ? "fix" : "no fix", A.fix.sats,
                 A.load_ms);
        lv_label_set_text(settings_info, info);
        for (int i = 0; i < 3; i++) {
            bool on = A.theme == i;
            lv_obj_set_style_border_color(theme_chip[i], lv_color_hex(on ? C_BLUE : C_DIV), 0);
            lv_obj_set_style_border_width(theme_chip[i], on ? 2 : 1, 0);
        }
        lv_label_set_text(scope_label, A.search_all ? "Search: all states" : "Search: near me");
        char trip[200], dist[24], odo[24], dur[24];
        em_format_distance((float)A.trip.dist_m, dist, sizeof dist);
        if (A.trip.dist_m < 10) snprintf(dist, sizeof dist, "0 mi");
        snprintf(odo, sizeof odo, "%.0f mi", A.trip.odo_m / 1609.344);
        if (A.trip.drive_s >= 60) em_format_duration((float)A.trip.drive_s, dur, sizeof dur);
        else snprintf(dur, sizeof dur, "0 min");
        double avg = A.trip.drive_s > 0 ? A.trip.dist_m / A.trip.drive_s * 2.23694 : 0;
        snprintf(trip, sizeof trip, "%s \xc2\xb7 %s driving\nAverage %.0f mph \xc2\xb7 Top %.0f mph\nOdometer %s", dist, dur, avg,
                 A.trip.max_mps * 2.23694, odo);
        lv_label_set_text(trip_label, trip);
    }
    update_nav();
}

// ------------------------------------------------------------------ scripted actions (simulator)

void app_debug_command(const char *cmd) {
    char a[128];
    double x, y, z;
    if (strcmp(cmd, "searchbox") == 0) {
        open_search(NULL);
    } else if (sscanf(cmd, "search %127[^\n]", a) == 1) {
        open_search(NULL);
        lv_textarea_set_text(search_ta, a);
        show(kb, false);
        run_search(a);
        search_due = 0;
    } else if (sscanf(cmd, "type %127[^\n]", a) == 1) {
        open_search(NULL);
        lv_textarea_set_text(search_ta, a);
        run_search(a);
        search_due = 0;
    } else if (strncmp(cmd, "searchbox", 9) == 0) {
        open_search(NULL);
    } else if (sscanf(cmd, "pick %lf", &x) == 1) {
        int i = (int)x;
        if (i >= 0 && i < A.nresults) choose_hit(&A.results[i], i);
    } else if (strcmp(cmd, "addstop") == 0) {
        on_add_stop(NULL);
    } else if (sscanf(cmd, "removestop %lf", &x) == 1) {
        if ((int)x >= 0 && (int)x < A.nstops) {
            memmove(&A.stops[(int)x], &A.stops[(int)x + 1], sizeof(em_hit_t) * (A.nstops - (int)x - 1));
            A.nstops--;
            request_route();
        }
    } else if (sscanf(cmd, "avoid %lf", &x) == 1) {
        A.avoid = (unsigned)x & 7u;
        app_save_settings();
        if (mode == M_ROUTE) request_route();
    } else if (strcmp(cmd, "options") == 0) {
        on_route_options(NULL);
    } else if (sscanf(cmd, "route %lf", &x) == 1) {
        app_route_choose((int)x);
        refresh_route_panel();
    } else if (strcmp(cmd, "compass") == 0) {
        on_compass(NULL);
    } else if (strcmp(cmd, "pan") == 0) {
        A.follow = false;
        A.cam.x += 200.0 / (256 * pow(2, A.cam.zoom));
        if (mode == M_NAV) show(nav_recenter, true);
    } else if (strcmp(cmd, "recenter") == 0) {
        on_recenter(NULL);
    } else if (strcmp(cmd, "save") == 0) {
        on_save(NULL);
    } else if (strcmp(cmd, "sethome") == 0 || strcmp(cmd, "setwork") == 0) {
        app_saved_set(&A.place, cmd[3] == 'h' ? SAVED_HOME : SAVED_WORK);
        ui_place_saved_refresh();
    } else if (strcmp(cmd, "trip reset") == 0) {
        app_trip_reset();
    } else if (strcmp(cmd, "directions") == 0) {
        on_directions(NULL);
    } else if (strcmp(cmd, "start") == 0) {
        on_start(NULL);
    } else if (sscanf(cmd, "camera %lf %lf %lf", &x, &y, &z) == 3) {
        A.cam.x = em_merc_x(y);
        A.cam.y = em_merc_y(x);
        A.cam.zoom = z;
        A.follow = false;
    } else if (sscanf(cmd, "bearing %lf", &x) == 1) {
        A.cam.bearing = x;
    } else if (strcmp(cmd, "follow") == 0) {
        A.follow = true;
    } else if (strcmp(cmd, "night on") == 0) {
        app_set_theme(THEME_NIGHT);
    } else if (strcmp(cmd, "night off") == 0) {
        app_set_theme(THEME_DAY);
    } else if (strcmp(cmd, "settings") == 0) {
        on_settings(NULL);
    } else if (strcmp(cmd, "back") == 0) {
        if (mode == M_ROUTE) close_route(NULL);
        else if (mode == M_PLACE) close_place(NULL);
        else if (mode == M_SEARCH) close_search(NULL);
        else if (mode == M_NAV) on_exit_nav(NULL);
    } else if (sscanf(cmd, "pin %lf %lf", &x, &y) == 2) {
        em_hit_t h = {0};
        h.kind = EM_K_COORDS;
        h.lat = x;
        h.lon = y;
        snprintf(h.name, sizeof h.name, "Dropped pin");
        snprintf(h.label, sizeof h.label, "%.5f, %.5f", x, y);
        ui_open_place(&h, -1);
        job_t j = {.type = JOB_WHATSHERE, .lat = x, .lon = y};
        app_submit(&j);
    }
}
