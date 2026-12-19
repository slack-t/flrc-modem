#include "oled.h"
#include <cstdio>
#include <cstring>
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link_task.h"
#include "host_task.h"
#include "font5x7.h"

namespace {
constexpr int kSda = 18, kScl = 17;
constexpr uint8_t kAddr = 0x3C;
constexpr int kW = 128, kPages = 8, kCols = 21;

i2c_master_dev_handle_t s_dev;
uint8_t s_fb[1 + kW * kPages];          // 0x40 data prefix + frame

bool send_cmds(const uint8_t* c, size_t n) {
    uint8_t buf[1 + 32];
    buf[0] = 0x00;                       // command stream
    memcpy(buf + 1, c, n);
    return i2c_master_transmit(s_dev, buf, n + 1, 50) == ESP_OK;
}

void text(int row, const char* s) {
    uint8_t* p = s_fb + 1 + row * kW;
    memset(p, 0, kW);
    for (int i = 0; i < kCols && s[i]; i++) {
        char ch = s[i];
        if (ch < 0x20 || ch > 0x7E) ch = '?';
        memcpy(p + i * 6, kFont5x7[ch - 0x20], 5);
    }
}

bool flush() {
    static const uint8_t win[] = {0x21, 0x00, 0x7F, 0x22, 0x00, 0x07};
    if (!send_cmds(win, sizeof win)) return false;
    s_fb[0] = 0x40;
    return i2c_master_transmit(s_dev, s_fb, sizeof s_fb, 100) == ESP_OK;
}

void oled_task(void*) {
    uint32_t prev_in = g_stats.data_rx, prev_out = g_stats.tx_new + g_stats.tx_retx;
    TickType_t last = xTaskGetTickCount();
    char line[kCols + 8];
    for (;;) {
        vTaskDelayUntil(&last, pdMS_TO_TICKS(500));
        LinkStatus st;
        link_get_status(st);
        uint32_t in = g_stats.data_rx, out = g_stats.tx_new + g_stats.tx_retx;
        // Link payload rate: 123 bytes per data packet, over 0.5 s.
        float kin = (in - prev_in) * 123 * 8 / 500.0f, kout = (out - prev_out) * 123 * 8 / 500.0f;
        prev_in = in;
        prev_out = out;
        snprintf(line, sizeof line, "FLRC %-8s %s", FW_VERSION, st.up ? "UP" : "DOWN");
        text(0, line);
        snprintf(line, sizeof line, "role %s", st.master ? "master" : "slave");
        text(2, line);
        snprintf(line, sizeof line, "chan %u MHz", st.chan_mhz);
        text(3, line);
        snprintf(line, sizeof line, "in  %6.1f kbps", kin);
        text(5, line);
        snprintf(line, sizeof line, "out %6.1f kbps", kout);
        text(6, line);
        snprintf(line, sizeof line, "rssi %d  crc %lu", st.rssi, (unsigned long)g_stats.radio_crc);
        text(7, line);
        flush();
    }
}
}  // namespace

void oled_start() {
    i2c_master_bus_config_t bc = {};
    bc.i2c_port = I2C_NUM_0;
    bc.sda_io_num = (gpio_num_t)kSda;
    bc.scl_io_num = (gpio_num_t)kScl;
    bc.clk_source = I2C_CLK_SRC_DEFAULT;
    bc.glitch_ignore_cnt = 7;
    bc.flags.enable_internal_pullup = true;
    i2c_master_bus_handle_t bus;
    if (i2c_new_master_bus(&bc, &bus) != ESP_OK) return;
    if (i2c_master_probe(bus, kAddr, 50) != ESP_OK) return;     // no display fitted
    i2c_device_config_t dc = {};
    dc.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dc.device_address = kAddr;
    dc.scl_speed_hz = 400000;
    if (i2c_master_bus_add_device(bus, &dc, &s_dev) != ESP_OK) return;
    static const uint8_t init[] = {0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00, 0x40, 0x8D, 0x14,
                                   0x20, 0x00, 0xA1, 0xC8, 0xDA, 0x12, 0x81, 0xCF, 0xD9, 0xF1,
                                   0xDB, 0x40, 0xA4, 0xA6, 0xAF};
    if (!send_cmds(init, sizeof init)) return;
    xTaskCreatePinnedToCore(oled_task, "oled", 3072, nullptr, 2, nullptr, 0);
}
