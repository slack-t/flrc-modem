#include "hostlink.h"
#include "cobs.h"
#include "crc32.h"

size_t hl_encode(FrameType t, uint8_t seq, const uint8_t* p, size_t n, uint8_t* out, size_t cap) {
    if (n > HlDecoder::kMaxPayload) return 0;
    const size_t raw_len = n + 6;
    if (cap < raw_len + raw_len / 254 + 2) return 0;
    // Build the raw frame at the end of `out`, then COBS-encode to the front.
    // Encoding never overtakes its input because the output grows by at most
    // one byte per 254 input bytes plus one, which is the gap we leave.
    uint8_t* raw = out + (cap - raw_len);
    raw[0] = (uint8_t)t;
    raw[1] = seq;
    for (size_t i = 0; i < n; i++) raw[2 + i] = p[i];
    uint32_t c = crc32(raw, n + 2);
    for (int i = 0; i < 4; i++) raw[n + 2 + i] = (uint8_t)(c >> (8 * i));
    size_t e = cobs_encode(raw, raw_len, out);
    out[e] = 0x00;
    return e + 1;
}

HlDecoder::Result HlDecoder::push(uint8_t b) {
    if (b != 0) {
        if (wire_len_ < kMaxWire) wire_[wire_len_++] = b;
        else overflow_ = true;
        return NONE;
    }
    if (wire_len_ == 0 && !overflow_) return NONE;
    bool overflow = overflow_;
    size_t wl = wire_len_;
    wire_len_ = 0;
    overflow_ = false;
    size_t rl = 0;
    if (overflow || !cobs_decode(wire_, wl, raw_, kMaxRaw, &rl) || rl < 6) {
        raw_len_ = 6;
        return BAD;
    }
    uint32_t got = (uint32_t)raw_[rl - 4] | (uint32_t)raw_[rl - 3] << 8 |
                   (uint32_t)raw_[rl - 2] << 16 | (uint32_t)raw_[rl - 1] << 24;
    if (crc32(raw_, rl - 4) != got) {
        raw_len_ = 6;
        return BAD;
    }
    raw_len_ = rl;
    return FRAME;
}
