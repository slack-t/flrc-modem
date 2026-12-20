#pragma once
#include "settings.h"
#include "scope_view.h"

#include <cstdint>

// Starts the task that owns the radio and runs the link (core 1).
void link_start(const Settings& s, uint16_t session);

struct LinkStatus {
    bool up = false, master = false, pa = false;
    uint16_t chan_mhz = 0;
    int8_t rssi = 0;
    // For the display (copies of values the link already holds).
    int8_t step = kSlowestStep;
    int16_t margin_db = 0;
    uint16_t loss_pm = 0;
    uint64_t delivered_bytes = 0;
    int64_t snap_us = 0;               // when this snapshot was taken
    int8_t chan_noise[ChanScores::kCount];
    LinkStatus() { for (int8_t& n : chan_noise) n = kNoiseNone; }
};
// Snapshot taken by the link task every 100 ms; safe from any task.
void link_get_status(LinkStatus& out);
