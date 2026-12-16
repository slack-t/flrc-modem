#pragma once
#include "settings.h"

#include <cstdint>

// Starts the task that owns the radio and runs the link (core 1).
void link_start(const Settings& s, uint16_t session);

struct LinkStatus {
    bool up = false, master = false;
    uint16_t chan_mhz = 0;
    int8_t rssi = 0;
};
// Snapshot taken by the link task every 100 ms; safe from any task.
void link_get_status(LinkStatus& out);
