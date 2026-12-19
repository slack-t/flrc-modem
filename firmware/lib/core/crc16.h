#pragma once
#include <cstddef>
#include <cstdint>

// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no xorout.
uint16_t crc16(const uint8_t* d, size_t n);
