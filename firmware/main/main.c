// espmaps firmware entry point: SD card, display, GPS, then the app.
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "app.h"
#include "bsp/esp-bsp.h"
#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_pthread.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "gps.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdmmc_cmd.h"

static const char *TAG = "espmaps";
#define DATA_ROOT "/sdcard/espmaps"

extern const uint8_t roboto_regular_start[] asm("_binary_Roboto_Regular_ttf_start");
extern const uint8_t roboto_regular_end[] asm("_binary_Roboto_Regular_ttf_end");
extern const uint8_t roboto_medium_start[] asm("_binary_Roboto_Medium_ttf_start");
extern const uint8_t roboto_medium_end[] asm("_binary_Roboto_Medium_ttf_end");
extern const uint8_t roboto_bold_start[] asm("_binary_Roboto_Bold_ttf_start");
extern const uint8_t roboto_bold_end[] asm("_binary_Roboto_Bold_ttf_end");
extern const uint8_t roboto_italic_start[] asm("_binary_Roboto_Italic_ttf_start");
extern const uint8_t roboto_italic_end[] asm("_binary_Roboto_Italic_ttf_end");
extern const uint8_t icons_start[] asm("_binary_MaterialIcons_Regular_ttf_start");
extern const uint8_t icons_end[] asm("_binary_MaterialIcons_Regular_ttf_end");

// The board package mounts the card with room for only 5 open files; the
// maps need one per state pack, so mount it here instead.
static bool mount_sd(void) {
    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 200,
        .allocation_unit_size = 64 * 1024,
    };
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_0;
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
    sd_pwr_ctrl_ldo_config_t ldo_config = {.ldo_chan_id = 4};
    sd_pwr_ctrl_handle_t pwr = NULL;
    if (sd_pwr_ctrl_new_on_chip_ldo(&ldo_config, &pwr) != ESP_OK) {
        ESP_LOGE(TAG, "SD power control failed");
        return false;
    }
    host.pwr_ctrl_handle = pwr;
    // slot 0 uses the IO MUX pins (no pin numbers needed), like the board package
    const sdmmc_slot_config_t slot = {
        .cd = SDMMC_SLOT_NO_CD,
        .wp = SDMMC_SLOT_NO_WP,
        .width = 4,
        .flags = 0,
    };
    sdmmc_card_t *card = NULL;
    esp_err_t err = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot, &mount_config, &card);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD card mount failed: %s", esp_err_to_name(err));
        return false;
    }
    sdmmc_card_print_info(stdout, card);
    return true;
}

static void set_brightness(int pct) { bsp_display_brightness_set(pct); }

// Runs the app logic and map drawing; LVGL itself runs in the board package's task.
static void ui_task(void *arg) {
    (void)arg;
    for (;;) {
        if (bsp_display_lock(100)) {
            app_tick((uint32_t)(esp_timer_get_time() / 1000));
            bsp_display_unlock();
        }
        vTaskDelay(pdMS_TO_TICKS(12));
    }
}

void app_main(void) {
    int64_t t0 = esp_timer_get_time();
    bool sd = mount_sd();
    if (sd) {
        struct stat st;
        if (stat(DATA_ROOT, &st) != 0) ESP_LOGW(TAG, "%s not found: copy the map data to the SD card", DATA_ROOT);
    }
    lv_display_t *disp = bsp_display_start();
    if (!disp) {
        ESP_LOGE(TAG, "display init failed");
        return;
    }
    bsp_display_backlight_on();

    // worker threads (tiles, search, routing) get large stacks
    esp_pthread_cfg_t pcfg = esp_pthread_get_default_config();
    pcfg.stack_size = 32 * 1024;
    pcfg.prio = 4;
    pcfg.thread_name = "emwork";
    esp_pthread_set_cfg(&pcfg);

    app_config_t cfg = {0};
    cfg.data_root = DATA_ROOT;
    cfg.width = BSP_LCD_H_RES;
    cfg.height = BSP_LCD_V_RES;
    cfg.font_data[0] = roboto_regular_start;
    cfg.font_size[0] = roboto_regular_end - roboto_regular_start;
    cfg.font_data[1] = roboto_medium_start;
    cfg.font_size[1] = roboto_medium_end - roboto_medium_start;
    cfg.font_data[2] = roboto_bold_start;
    cfg.font_size[2] = roboto_bold_end - roboto_bold_start;
    cfg.font_data[3] = roboto_italic_start;
    cfg.font_size[3] = roboto_italic_end - roboto_italic_start;
    cfg.font_data[4] = icons_start;
    cfg.font_size[4] = icons_end - icons_start;
    cfg.tile_workers = 2;
    cfg.tile_cache = 72;
    cfg.io_cache_bytes = 4u << 20;
    cfg.set_brightness = set_brightness;

    bsp_display_lock(0);
    app_init(&cfg);
    bsp_display_unlock();

    xTaskCreatePinnedToCore(ui_task, "ui", 32 * 1024, NULL, 5, NULL, 1);
    gps_start(DATA_ROOT, app_gps_feed);
    ESP_LOGI(TAG, "started in %lld ms (SD %s)", (esp_timer_get_time() - t0) / 1000, sd ? "ok" : "missing");
}
