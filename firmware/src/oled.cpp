#include "oled.h"
#include <cstdio>
#include <cstring>
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "link_task.h"
#include "scope_view.h"

namespace {
constexpr int kSda = 18, kScl = 17;
constexpr uint8_t kAddr = 0x3C;
constexpr int kW = 128, kPages = 8;

i2c_master_dev_handle_t s_dev;
uint8_t s_fb[1 + kW * kPages];          // 0x40 data prefix + frame

bool send_cmds(const uint8_t* c, size_t n) {
    uint8_t buf[1 + 32];
    buf[0] = 0x00;                       // command stream
    memcpy(buf + 1, c, n);
    return i2c_master_transmit(s_dev, buf, n + 1, 50) == ESP_OK;
}

bool flush() {
    static const uint8_t win[] = {0x21, 0x00, 0x7F, 0x22, 0x00, 0x07};
    if (!send_cmds(win, sizeof win)) return false;
    s_fb[0] = 0x40;
    return i2c_master_transmit(s_dev, s_fb, sizeof s_fb, 100) == ESP_OK;
}

// Display only: reads the link's status snapshot and draws. Never calls the link or radio.
void oled_task(void*) {
    static LinkStatus st;
    static ScopeModel m;
    link_get_status(st);
    uint64_t prev = st.delivered_bytes;
    int64_t prev_us = st.snap_us;
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&last, pdMS_TO_TICKS(500));
        link_get_status(st);
        const uint64_t d = st.delivered_bytes >= prev ? st.delivered_bytes - prev : 0;
        const int64_t dt = st.snap_us - prev_us;
        prev = st.delivered_bytes;
        prev_us = st.snap_us;
        m.up = st.up;
        m.master = st.master;
        m.pa = st.pa;
        m.chan_mhz = st.chan_mhz;
        m.rssi = st.rssi;
        m.step = st.step;
        m.margin_db = st.margin_db;
        m.loss_pm = st.loss_pm;
        if (dt > 0) m.rx_kbps = scope_kbps(d, dt);  // over the snapshots' real interval
        if (m.trace_len == kScopeTrace) {
            memmove(m.trace, m.trace + 1, sizeof m.trace - sizeof m.trace[0]);
            m.trace_len--;
        }
        m.trace[m.trace_len++] = m.rx_kbps;
        m.blink_on = !m.blink_on;
        memcpy(m.chan_noise, st.chan_noise, sizeof m.chan_noise);
        scope_render(m, s_fb + 1);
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
    // Priority 1 on core 0: below every host task; the link task owns core 1.
    xTaskCreatePinnedToCore(oled_task, "oled", 3072, nullptr, 1, nullptr, 0);
}
