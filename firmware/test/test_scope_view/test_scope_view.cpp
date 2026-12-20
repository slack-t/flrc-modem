#include <unity.h>
#include <cstring>
#include "font5x7.h"
#include "scope_view.h"

void setUp() {}
void tearDown() {}

namespace {
uint8_t fb[1024];

bool px(int x, int y) { return fb[(y / 8) * 128 + x] >> (y % 8) & 1; }

// Every glyph pixel of `s` (5 columns x 7 rows, 6 px pitch) matches the font at (x, y).
bool text_at(int x, int y, const char* s) {
    for (int c = 0; s[c]; c++) {
        const uint8_t* g = kFont5x7[s[c] - 0x20];
        for (int col = 0; col < 5; col++)
            for (int row = 0; row < 7; row++)
                if (px(x + c * 6 + col, y + row) != (bool)(g[col] >> row & 1)) return false;
    }
    return true;
}

bool any_lit(int x0, int x1, int y0, int y1) {
    for (int x = x0; x <= x1; x++)
        for (int y = y0; y <= y1; y++)
            if (px(x, y)) return true;
    return false;
}

ScopeModel model() {
    ScopeModel m;
    m.up = true;
    m.master = true;
    m.chan_mhz = 2460;
    m.rssi = -69;
    m.step = 0;
    m.margin_db = 31;
    m.loss_pm = 0;
    m.rx_kbps = 812;
    return m;
}

void render(const ScopeModel& m) {
    memset(fb, 0xA5, sizeof fb);   // the renderer must clear
    scope_render(m, fb);
}
}  // namespace

static void test_corner_brackets() {
    render(model());
    TEST_ASSERT_TRUE(px(0, 0) && px(3, 0) && px(0, 3));
    TEST_ASSERT_TRUE(px(127, 0) && px(124, 0));
    TEST_ASSERT_TRUE(px(0, 63));
    TEST_ASSERT_TRUE(px(127, 60) && px(124, 63));
}

static void test_top_line_master() {
    render(model());
    TEST_ASSERT_TRUE(text_at(2, 1, "MASTER CH2460"));
    TEST_ASSERT_TRUE(text_at(84, 1, "RSSI-69") && !any_lit(79, 83, 1, 7));
}

static void test_top_line_slave() {
    ScopeModel m = model();
    m.master = false;
    render(m);
    TEST_ASSERT_TRUE(text_at(2, 1, "SLAVE CH2460"));
}

static void test_rdv_blinks() {
    ScopeModel m = model();
    m.up = false;
    m.blink_on = true;
    render(m);
    TEST_ASSERT_TRUE(text_at(2, 1, "RDV CH2460"));
    TEST_ASSERT_TRUE(text_at(84, 1, "RSSI --"));
    m.blink_on = false;
    render(m);
    TEST_ASSERT_FALSE(any_lit(1, 78, 1, 7));
    TEST_ASSERT_TRUE(text_at(84, 1, "RSSI --"));
}

static void test_rssi_minus_100_fits() {
    ScopeModel m = model();
    m.rssi = -100;
    render(m);
    TEST_ASSERT_TRUE(text_at(80, 1, "RSSI-100") && !any_lit(79, 79, 1, 7));
    TEST_ASSERT_TRUE(text_at(2, 1, "MASTER CH2460"));
}

static void test_ladder_step2() {
    ScopeModel m = model();
    m.step = 2;
    render(m);
    TEST_ASSERT_TRUE(px(33, 16));
    TEST_ASSERT_TRUE(px(43, 16));
    TEST_ASSERT_FALSE(px(53, 16));
    TEST_ASSERT_FALSE(px(63, 16));
    TEST_ASSERT_TRUE(px(60, 13));
}

static void test_kbps_text() {
    ScopeModel m = model();
    render(m);
    TEST_ASSERT_TRUE(text_at(80, 14, "975 KBPS"));
    m.step = 3;
    render(m);
    TEST_ASSERT_TRUE(text_at(80, 14, "244 KBPS"));
}

// PA board: "PA" in the gap between the ladder and the kbps text, which drops its space.
static void test_pa_marker() {
    ScopeModel m = model();
    m.pa = true;
    render(m);
    TEST_ASSERT_TRUE(text_at(71, 14, "PA"));
    TEST_ASSERT_TRUE(text_at(86, 14, "975KBPS"));
    TEST_ASSERT_FALSE(any_lit(67, 70, 13, 20) || any_lit(82, 85, 13, 20));
    m.up = false;
    render(m);
    TEST_ASSERT_TRUE(text_at(71, 14, "PA"));         // shown while searching too
    TEST_ASSERT_TRUE(text_at(86, 14, "-- KBPS"));
}

static void test_no_pa_marker() {
    render(model());
    TEST_ASSERT_FALSE(any_lit(67, 79, 13, 20));
}

static void test_margin_needle() {
    ScopeModel m = model();
    m.margin_db = 20;
    render(m);
    TEST_ASSERT_TRUE(px(68, 27));
    TEST_ASSERT_FALSE(px(67, 27));
    TEST_ASSERT_FALSE(px(69, 27));
    TEST_ASSERT_TRUE(text_at(104, 27, "20DB"));
}

static void test_margin_clamps() {
    ScopeModel m = model();
    m.margin_db = -5;
    render(m);
    TEST_ASSERT_TRUE(px(38, 27));
    TEST_ASSERT_TRUE(text_at(104, 27, "-5DB"));
    m.margin_db = 150;
    render(m);
    TEST_ASSERT_TRUE(px(98, 27));
    TEST_ASSERT_TRUE(text_at(104, 27, "99DB"));
}

static void test_down_shows_dashes() {
    ScopeModel m = model();
    m.up = false;
    render(m);
    TEST_ASSERT_TRUE(text_at(86, 14, "-- KBPS"));
    TEST_ASSERT_TRUE(text_at(116, 27, "--"));
    TEST_ASSERT_FALSE(any_lit(39, 97, 27, 29));
}

static void test_trace_scales_to_peak() {
    ScopeModel m = model();
    m.trace_len = kScopeTrace;
    m.trace[39] = 500;
    m.trace[20] = 250;
    render(m);
    TEST_ASSERT_TRUE(px(78, 37) && px(79, 37));
    TEST_ASSERT_TRUE(px(40, 44) && px(41, 44));
    TEST_ASSERT_FALSE(px(40, 43));
    // Below the trace line the area is dotted, not solid.
    TEST_ASSERT_TRUE(px(40, 46) != px(40, 47));
    TEST_ASSERT_TRUE(px(40, 46) != px(41, 46));
}

static void test_trace_short_is_right_aligned() {
    ScopeModel m = model();
    m.trace_len = 1;
    m.trace[0] = 100;
    render(m);
    TEST_ASSERT_TRUE(px(78, 37));
    TEST_ASSERT_FALSE(any_lit(0, 77, 37, 51));
}

static void test_trace_idle_is_flat() {
    ScopeModel m = model();
    m.trace_len = kScopeTrace;
    render(m);
    TEST_ASSERT_FALSE(any_lit(0, 79, 37, 51));
    TEST_ASSERT_TRUE(px(0, 52) && px(2, 52));
    TEST_ASSERT_FALSE(px(1, 52));
}

static void test_rx_loss_column() {
    ScopeModel m = model();
    m.loss_pm = 30;
    render(m);
    TEST_ASSERT_TRUE(text_at(86, 37, "RX 812"));
    TEST_ASSERT_TRUE(text_at(86, 45, "LOSS 3%"));
    m.loss_pm = 125;
    render(m);
    TEST_ASSERT_TRUE(text_at(86, 45, "LOSS13%"));
    m.loss_pm = 1000;
    render(m);
    TEST_ASSERT_TRUE(text_at(86, 45, "LOSS99%"));
}

static void test_spectrum_heights() {
    ScopeModel m = model();
    m.chan_noise[30] = -75;
    m.chan_noise[10] = -105;
    render(m);
    TEST_ASSERT_TRUE(any_lit(94, 94, 55, 56));
    TEST_ASSERT_FALSE(any_lit(34, 35, 55, 59));
    TEST_ASSERT_TRUE(any_lit(34, 35, 60, 60));
    TEST_ASSERT_FALSE(any_lit(19, 20, 55, 60));
}

static void test_channel_marker() {
    render(model());
    TEST_ASSERT_TRUE(px(91, 63) && px(92, 63) && px(93, 63) && px(92, 62));
}

static void test_marker_off_table() {
    ScopeModel m = model();
    m.chan_mhz = 2401;
    render(m);
    TEST_ASSERT_FALSE(any_lit(4, 123, 62, 63));
}

static void test_kbps_uses_real_interval() {
    TEST_ASSERT_EQUAL_UINT16(80, scope_kbps(1000, 100000));     // 8000 bits in 100 ms
    TEST_ASSERT_EQUAL_UINT16(800, scope_kbps(40000, 400000));   // a 4-snapshot window is not a dip
    TEST_ASSERT_EQUAL_UINT16(0, scope_kbps(1000, 0));
    TEST_ASSERT_EQUAL_UINT16(65535, scope_kbps(100000000ull, 1000000));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_corner_brackets);
    RUN_TEST(test_top_line_master);
    RUN_TEST(test_top_line_slave);
    RUN_TEST(test_rdv_blinks);
    RUN_TEST(test_rssi_minus_100_fits);
    RUN_TEST(test_ladder_step2);
    RUN_TEST(test_kbps_text);
    RUN_TEST(test_pa_marker);
    RUN_TEST(test_no_pa_marker);
    RUN_TEST(test_margin_needle);
    RUN_TEST(test_margin_clamps);
    RUN_TEST(test_down_shows_dashes);
    RUN_TEST(test_trace_scales_to_peak);
    RUN_TEST(test_trace_short_is_right_aligned);
    RUN_TEST(test_trace_idle_is_flat);
    RUN_TEST(test_rx_loss_column);
    RUN_TEST(test_spectrum_heights);
    RUN_TEST(test_channel_marker);
    RUN_TEST(test_marker_off_table);
    RUN_TEST(test_kbps_uses_real_interval);
    return UNITY_END();
}
