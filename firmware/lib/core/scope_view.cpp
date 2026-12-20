#include "scope_view.h"
#include <cstdio>
#include <cstring>
#include "font5x7.h"

ScopeModel::ScopeModel() {
    for (int8_t& n : chan_noise) n = kNoiseNone;
}

namespace {
constexpr int kW = 128, kH = 64;

struct Canvas {
    uint8_t* fb;
    void set(int x, int y) const {
        if (x < 0 || x >= kW || y < 0 || y >= kH) return;
        fb[(y / 8) * kW + x] |= (uint8_t)(1u << (y % 8));
    }
    void hline(int x0, int x1, int y) const { for (int x = x0; x <= x1; x++) set(x, y); }
    void vline(int x, int y0, int y1) const { for (int y = y0; y <= y1; y++) set(x, y); }
    void glyph(int x, int y, char ch, int scale = 1) const {
        if (ch < 0x20 || ch > 0x7E) ch = '?';
        const uint8_t* g = kFont5x7[ch - 0x20];
        for (int c = 0; c < 5; c++)
            for (int r = 0; r < 7; r++)
                if (g[c] >> r & 1)
                    for (int dx = 0; dx < scale; dx++)
                        for (int dy = 0; dy < scale; dy++) set(x + c * scale + dx, y + r * scale + dy);
    }
    void text(int x, int y, const char* s, int scale = 1) const {
        for (int i = 0; s[i]; i++) glyph(x + i * 6 * scale, y, s[i], scale);
    }
    // Last lit column at `x_end` (a glyph's blank sixth column is not counted).
    void text_right(int x_end, int y, const char* s) const {
        const int n = (int)strlen(s);
        text(x_end - (n * 6 - 1) + 1, y, s);
    }
    void rect(int x, int y, int w, int h, bool fill) const {
        for (int i = 0; i < w; i++)
            for (int j = 0; j < h; j++)
                if (fill || i == 0 || j == 0 || i == w - 1 || j == h - 1) set(x + i, y + j);
    }
};

int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void corners(const Canvas& c) {
    c.hline(0, 3, 0);            c.vline(0, 0, 3);
    c.hline(124, 127, 0);        c.vline(127, 0, 3);
    c.hline(0, 3, 63);           c.vline(0, 60, 63);
    c.hline(124, 127, 63);       c.vline(127, 60, 63);
}

void top_line(const Canvas& c, const ScopeModel& m) {
    char s[24];
    if (m.up || m.blink_on) {
        snprintf(s, sizeof s, "%s CH%u", !m.up ? "RDV" : m.master ? "MASTER" : "SLAVE",
                 (unsigned)m.chan_mhz);
        c.text(2, 1, s);
    }
    // No space after RSSI: keeps a visible gap to the channel and to the corner bracket.
    if (!m.up) snprintf(s, sizeof s, "RSSI --");
    else snprintf(s, sizeof s, "RSSI%d", m.rssi);
    c.text_right(strlen(s) > 7 ? 126 : 124, 1, s);
}

void rate_row(const Canvas& c, const ScopeModel& m) {
    char s[16];
    if (m.up) snprintf(s, sizeof s, "S%d", clampi(m.step, 0, kSlowestStep));
    else snprintf(s, sizeof s, "--");
    c.text(2, 10, s, 2);
    for (int k = 0; k < kStepCount; k++)
        c.rect(30 + 10 * k, 13, 7, 7, m.up && k <= kSlowestStep - m.step);
    // A PA board shows "PA" between the ladder and the kbps text, which then drops its space.
    if (m.pa) c.text(71, 14, "PA");
    if (m.up) snprintf(s, sizeof s, m.pa ? "%uKBPS" : "%u KBPS", (unsigned)phy_step(m.step).coded_kbps);
    else snprintf(s, sizeof s, "-- KBPS");
    c.text_right(126, 14, s);
}

void margin_row(const Canvas& c, const ScopeModel& m) {
    c.text(0, 27, "MARGIN");
    c.hline(38, 98, 33);
    for (int db = 0; db <= 40; db += 10) c.vline(38 + db * 60 / 40, 31, 32);
    char s[8];
    if (m.up) {
        c.vline(38 + clampi(m.margin_db, 0, 40) * 60 / 40, 27, 33);
        snprintf(s, sizeof s, "%dDB", clampi(m.margin_db, -9, 99));
    } else {
        snprintf(s, sizeof s, "--");
    }
    c.text_right(126, 27, s);
}

void trace(const Canvas& c, const ScopeModel& m) {
    const int len = clampi(m.trace_len, 0, kScopeTrace);
    unsigned peak = 100;
    for (int i = 0; i < len; i++)
        if (m.trace[i] > peak) peak = m.trace[i];
    for (int i = 0; i < len; i++) {
        const unsigned v = m.trace[i];
        if (!v) continue;
        const int top = 52 - (int)((v * 15 + peak / 2) / peak);
        const int x = 2 * (i + kScopeTrace - len);
        c.set(x, top);                                  // solid trace line
        c.set(x + 1, top);
        for (int y = top + 1; y <= 51; y++)             // dotted area below it
            for (int dx = 0; dx < 2; dx++)
                if ((x + dx + y) % 2 == 0) c.set(x + dx, y);
    }
    for (int x = 0; x < 2 * kScopeTrace; x += 2) c.set(x, 52);
    for (int y = 38; y <= 52; y += 2) c.set(83, y);
}

void rx_loss(const Canvas& c, const ScopeModel& m) {
    char s[16];
    snprintf(s, sizeof s, "RX %u", (unsigned)m.rx_kbps);
    c.text(86, 37, s);
    const unsigned pct = (unsigned)clampi((m.loss_pm + 5) / 10, 0, 99);
    snprintf(s, sizeof s, pct < 10 ? "LOSS %u%%" : "LOSS%u%%", pct);
    c.text(86, 45, s);
}

void spectrum(const Canvas& c, const ScopeModel& m) {
    for (int i = 0; i < ChanScores::kCount; i++) {
        if (m.chan_noise[i] == kNoiseNone) continue;
        const int h = clampi((m.chan_noise[i] + 105) / 5 + 1, 1, 6);
        const int x = 4 + 3 * i;
        for (int y = 61 - h; y <= 60; y++)
            for (int dx = 0; dx < 2; dx++)
                if ((x + dx + y) % 2 == 0) c.set(x + dx, y);
    }
    const int i = ChanScores::index(m.chan_mhz);
    if (i >= 0) {
        c.hline(4 + 3 * i, 6 + 3 * i, 63);
        c.set(5 + 3 * i, 62);
    }
}
}  // namespace

uint16_t scope_kbps(uint64_t bytes, int64_t us) {
    if (us <= 0) return 0;
    const uint64_t k = bytes * 8000ull / (uint64_t)us;
    return (uint16_t)(k > 65535 ? 65535 : k);
}

void scope_render(const ScopeModel& m, uint8_t* fb) {
    memset(fb, 0, kW * kH / 8);
    const Canvas c{fb};
    corners(c);
    top_line(c, m);
    rate_row(c, m);
    margin_row(c, m);
    trace(c, m);
    rx_loss(c, m);
    spectrum(c, m);
}
