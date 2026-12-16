#pragma once
#include <cstdint>

// Session id for a freshly built Link: the peer resets its ARQ state for us only
// when it sees the id change.
inline uint16_t next_session(uint16_t prev, uint32_t rnd) {
    uint16_t v = (uint16_t)rnd;
    if (v == 0 || v == prev) v = (uint16_t)(prev + 1);
    if (v == 0) v = 1;
    return v;
}
