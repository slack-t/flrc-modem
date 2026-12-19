#pragma once
#include <cstdint>
#include "chanscore.h"
#include "phy_step.h"

// "Scope" status screen for a 128x64 SSD1306. Pure drawing: no hardware, no locks.
constexpr int kScopeTrace = 40;
constexpr int8_t kNoiseNone = INT8_MIN;           // channel never measured

struct ScopeModel {
    bool up = false, master = false, blink_on = true;
    uint16_t chan_mhz = 0;
    int8_t rssi = 0;
    int step = kSlowestStep;
    int margin_db = 0;
    uint16_t loss_pm = 0;                          // per mille
    uint16_t rx_kbps = 0;
    uint16_t trace[kScopeTrace] = {};              // oldest first
    int trace_len = 0;                             // newest sample is trace[trace_len-1]
    int8_t chan_noise[ChanScores::kCount];         // dBm or kNoiseNone
    ScopeModel();                                  // sets every chan_noise to kNoiseNone
};

// fb: 1024 bytes in SSD1306 page layout (byte (y/8)*128 + x, bit y%8); cleared first.
void scope_render(const ScopeModel& m, uint8_t* fb);
