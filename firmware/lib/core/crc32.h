#pragma once
#include <cstddef>
#include <cstdint>

// IEEE CRC-32 (zlib crc32): reflected poly 0xEDB88320, init/xorout 0xFFFFFFFF.
// Pass the previous result as `prev` to continue a running CRC.
uint32_t crc32(const uint8_t* d, size_t n, uint32_t prev = 0);
