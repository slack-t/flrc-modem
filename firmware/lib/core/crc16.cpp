#include "crc16.h"

namespace {
struct Table {
    uint16_t t[256];
    constexpr Table() : t() {
        for (uint32_t i = 0; i < 256; i++) {
            uint16_t c = (uint16_t)(i << 8);
            for (int k = 0; k < 8; k++) c = (uint16_t)((c & 0x8000) ? (c << 1) ^ 0x1021 : c << 1);
            t[i] = c;
        }
    }
};
constexpr Table kTable;
}  // namespace

uint16_t crc16(const uint8_t* d, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; i++) c = (uint16_t)((c << 8) ^ kTable.t[((c >> 8) ^ d[i]) & 0xFF]);
    return c;
}
