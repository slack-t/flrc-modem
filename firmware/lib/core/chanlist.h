#pragma once
#include <cstddef>
#include <cstdint>

// Allowed-channel list: bit i = channel 2402 + 2*i MHz (the 40-channel grid of
// ChanScores). Pure, host-tested.
constexpr uint64_t kChanAll = (1ULL << 40) - 1;
// Between Wi-Fi channels 1/6, 6/11 and above 11: 2424, 2450, 2474, 2476, 2478.
constexpr uint64_t kChanWifiGaps = (1ULL << 11) | (1ULL << 24) | (1ULL << 36) | (1ULL << 37) |
                                   (1ULL << 38);

// 0..39, or -1 when `mhz` is off the grid.
int chan_bit(uint16_t mhz);
bool chanlist_has(uint64_t mask, uint16_t mhz);
// "all", "wifi-gaps", or items "MHZ" / "MHZ-MHZ" (low <= high) joined by single commas,
// no spaces. False (and `out` unchanged) on anything else.
bool chanlist_parse(const char* spec, uint64_t& out);
// "all", or ascending items joined by ',', runs of consecutive channels as "a-b".
void chanlist_format(uint64_t mask, char* out, size_t cap);
