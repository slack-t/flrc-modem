#include "chanlist.h"
#include <cstdio>
#include <cstring>

int chan_bit(uint16_t mhz) {
    if (mhz < 2402 || mhz > 2480 || (mhz - 2402) % 2) return -1;
    return (mhz - 2402) / 2;
}

bool chanlist_has(uint64_t mask, uint16_t mhz) {
    int b = chan_bit(mhz);
    return b >= 0 && (mask >> b) & 1;
}

namespace {
// Reads 4 digits at p into a grid channel bit; advances p.
bool read_chan(const char*& p, int& bit) {
    unsigned v = 0;
    int n = 0;
    while (*p >= '0' && *p <= '9' && n < 5) { v = v * 10 + (*p - '0'); p++; n++; }
    if (n == 0 || n > 4) return false;
    bit = chan_bit((uint16_t)v);
    return bit >= 0;
}
}  // namespace

bool chanlist_parse(const char* spec, uint64_t& out) {
    if (!spec || !*spec) return false;
    if (!strcmp(spec, "all")) { out = kChanAll; return true; }
    if (!strcmp(spec, "wifi-gaps")) { out = kChanWifiGaps; return true; }
    uint64_t m = 0;
    const char* p = spec;
    for (;;) {
        int lo, hi;
        if (!read_chan(p, lo)) return false;
        hi = lo;
        if (*p == '-') {
            p++;
            if (!read_chan(p, hi) || hi < lo) return false;
        }
        for (int b = lo; b <= hi; b++) m |= 1ULL << b;
        if (*p == '\0') break;
        if (*p != ',') return false;
        p++;
    }
    out = m;
    return true;
}

void chanlist_format(uint64_t mask, char* out, size_t cap) {
    if (cap == 0) return;
    out[0] = '\0';
    mask &= kChanAll;
    if (mask == kChanAll) { snprintf(out, cap, "all"); return; }
    size_t len = 0;
    for (int b = 0; b < 40;) {
        if (!((mask >> b) & 1)) { b++; continue; }
        int e = b;
        while (e + 1 < 40 && ((mask >> (e + 1)) & 1)) e++;
        int n = (e > b) ? snprintf(out + len, cap - len, "%s%d-%d", len ? "," : "", 2402 + 2 * b,
                                   2402 + 2 * e)
                        : snprintf(out + len, cap - len, "%s%d", len ? "," : "", 2402 + 2 * b);
        if (n < 0 || (size_t)n >= cap - len) { out[len] = '\0'; return; }
        len += n;
        b = e + 1;
    }
}
