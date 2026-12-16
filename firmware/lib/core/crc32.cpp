#include "crc32.h"

namespace {
struct Table {
    uint32_t t[256];
    constexpr Table() : t() {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            t[i] = c;
        }
    }
};
constexpr Table kTable;
}  // namespace

uint32_t crc32(const uint8_t* d, size_t n, uint32_t prev) {
    uint32_t c = ~prev;
    for (size_t i = 0; i < n; i++) c = kTable.t[(c ^ d[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}
