// GPS receiver on a UART: baud rate detection and u-blox setup (5 Hz updates).
#include "gps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "gps";

// Defaults: the board's 12-pin GPIO header. GPS TX -> GPIO4, GPS RX <- GPIO5.
static int pin_rx = 4, pin_tx = 5, baud = 0;
static const uart_port_t PORT = UART_NUM_1;
static void (*g_feed)(const char *, int);

static void read_config(const char *root) {
    char path[160], line[96];
    snprintf(path, sizeof path, "%s/config.txt", root);
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        int v;
        if (sscanf(line, "gps_rx=%d", &v) == 1) pin_rx = v;
        else if (sscanf(line, "gps_tx=%d", &v) == 1) pin_tx = v;
        else if (sscanf(line, "gps_baud=%d", &v) == 1) baud = v;
    }
    fclose(f);
}

static void ubx_send(uint8_t cls, uint8_t id, const uint8_t *payload, uint16_t len) {
    uint8_t buf[64];
    if (len + 8 > sizeof buf) return;
    buf[0] = 0xB5;
    buf[1] = 0x62;
    buf[2] = cls;
    buf[3] = id;
    buf[4] = len & 0xff;
    buf[5] = len >> 8;
    memcpy(buf + 6, payload, len);
    uint8_t a = 0, b = 0;
    for (int i = 2; i < 6 + len; i++) {
        a += buf[i];
        b += a;
    }
    buf[6 + len] = a;
    buf[7 + len] = b;
    uart_write_bytes(PORT, buf, 8 + len);
}

// u-blox M10 (configuration keys) and older u-blox (CFG-RATE): 5 fixes a second.
static void ublox_fast_updates(void) {
    // UBX-CFG-VALSET, RAM layer: CFG-RATE-MEAS (0x30210001) = 200 ms
    uint8_t valset[] = {0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x21, 0x30, 0xC8, 0x00};
    ubx_send(0x06, 0x8A, valset, sizeof valset);
    // UBX-CFG-RATE (u-blox 6/7/8): measRate 200 ms, navRate 1, timeRef GPS
    uint8_t rate[] = {0xC8, 0x00, 0x01, 0x00, 0x01, 0x00};
    ubx_send(0x06, 0x08, rate, sizeof rate);
}

// u-blox M10: CFG-UART1-BAUDRATE (0x40520001) in RAM.
static void ublox_set_baud(uint32_t b) {
    uint8_t valset[] = {0x00, 0x01, 0x00, 0x00, 0x01, 0x00, 0x52, 0x40,
                        (uint8_t)b, (uint8_t)(b >> 8), (uint8_t)(b >> 16), (uint8_t)(b >> 24)};
    ubx_send(0x06, 0x8A, valset, sizeof valset);
}

// Counts NMEA sentence starts seen within `ms` milliseconds.
static int gps_listen(int ms, bool forward) {
    uint8_t buf[256];
    int sentences = 0;
    int64_t end = xTaskGetTickCount() + pdMS_TO_TICKS(ms);
    while ((int64_t)xTaskGetTickCount() < end) {
        int n = uart_read_bytes(PORT, buf, sizeof buf, pdMS_TO_TICKS(50));
        for (int i = 0; i + 2 < n; i++)
            if (buf[i] == '$' && buf[i + 1] == 'G') sentences++;
        if (n > 0 && forward) g_feed((const char *)buf, n);
    }
    return sentences;
}

static void gps_task(void *arg) {
    (void)arg;
    static const int bauds[] = {9600, 38400, 115200, 57600, 4800};
    int current = baud ? baud : 9600;
    for (;;) {
        // find the baud rate
        if (!baud) {
            bool found = false;
            for (int round = 0; !found; round++) {
                for (unsigned i = 0; i < sizeof bauds / sizeof bauds[0]; i++) {
                    uart_set_baudrate(PORT, bauds[i]);
                    uart_flush_input(PORT);
                    if (gps_listen(1300, false) >= 2) {
                        current = bauds[i];
                        found = true;
                        break;
                    }
                }
                if (!found && round % 10 == 0) ESP_LOGW(TAG, "no GPS data on GPIO%d (check wiring and config.txt)", pin_rx);
            }
            ESP_LOGI(TAG, "GPS found at %d baud", current);
            if (current == 9600) {
                // ask a u-blox receiver to talk faster, then follow it
                ublox_set_baud(115200);
                vTaskDelay(pdMS_TO_TICKS(150));
                uart_set_baudrate(PORT, 115200);
                uart_flush_input(PORT);
                if (gps_listen(1500, false) >= 2) current = 115200;
                else uart_set_baudrate(PORT, current);
            }
        } else {
            uart_set_baudrate(PORT, current);
        }
        ublox_fast_updates();
        // read until the receiver goes quiet
        int quiet = 0;
        while (quiet < 5) {
            int s = gps_listen(1000, true);
            quiet = s == 0 ? quiet + 1 : 0;
        }
        ESP_LOGW(TAG, "GPS went quiet, searching again");
    }
}

void gps_start(const char *data_root, void (*feed)(const char *data, int len)) {
    g_feed = feed;
    read_config(data_root);
    uart_config_t c = {
        .baud_rate = baud ? baud : 9600,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(PORT, 8192, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(PORT, &c));
    ESP_ERROR_CHECK(uart_set_pin(PORT, pin_tx, pin_rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_LOGI(TAG, "GPS on UART1: RX GPIO%d, TX GPIO%d", pin_rx, pin_tx);
    xTaskCreatePinnedToCore(gps_task, "gps", 4096, NULL, 6, NULL, 0);
}
