#pragma once
#include <cstddef>
#include <cstdint>

// HostLink frame: COBS(type u8 | seq u8 | payload | crc32 u32 LE) followed by 0x00.
enum class FrameType : uint8_t { DATA = 1, CREDIT, CMD, RESP, STATS, LOG, HELLO };

// Encodes one frame into `out`, including the trailing 0x00 delimiter.
// Returns the number of bytes written, or 0 if the payload is too long or `cap` too small.
size_t hl_encode(FrameType t, uint8_t seq, const uint8_t* p, size_t n, uint8_t* out, size_t cap);

class HlDecoder {
public:
    static constexpr size_t kMaxPayload = 2048;
    static constexpr size_t kMaxRaw = kMaxPayload + 6;
    static constexpr size_t kMaxWire = kMaxRaw + kMaxRaw / 254 + 2;
    enum Result { NONE, FRAME, BAD };

    // Push one received byte. FRAME: accessors are valid until the next push.
    Result push(uint8_t b);
    FrameType type() const { return (FrameType)raw_[0]; }
    uint8_t seq() const { return raw_[1]; }
    const uint8_t* payload() const { return raw_ + 2; }
    size_t len() const { return raw_len_ - 6; }

private:
    uint8_t wire_[kMaxWire];
    uint8_t raw_[kMaxRaw];
    size_t wire_len_ = 0;
    size_t raw_len_ = 6;
    bool overflow_ = false;
};
