#pragma once
#include <cstddef>
#include <cstdint>

// Consistent Overhead Byte Stuffing. Neither function handles the 0x00 frame
// delimiter: the caller appends it after encoding and strips it before decoding.
// `out` for encode must hold n + n/254 + 1 bytes.
size_t cobs_encode(const uint8_t* in, size_t n, uint8_t* out);
// Returns false on an embedded zero, a truncated block or if `cap` is too small.
bool cobs_decode(const uint8_t* in, size_t n, uint8_t* out, size_t cap, size_t* out_len);
