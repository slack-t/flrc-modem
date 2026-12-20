#pragma once
#include <cstdint>
#include "board.h"
#include "chanlist.h"
#include "mac.h"

struct Settings {
    Role role = Role::AUTO;
    uint8_t cr = 34;
    int8_t power_dbm = -18;    // output dBm; range depends on `board`
    uint16_t rdv_mhz = 2460;
    int8_t rate = -1;          // pinned rate step 0..3, -1 = automatic (acted on while master)
    uint8_t range_km = 0;      // link length for the propagation delay, 0..100
    uint64_t chan_mask = kChanAll;   // allowed channels; always holds rdv_mhz
    Board board = Board::UNSET;
    // Set at load when the stored power was outside the board's range and was clamped:
    // the stored value, reported until power or board is set again.
    bool power_clamped = false;
    int8_t power_stored = 0;
    // Set at load when the stored rendezvous was off the 2 MHz grid (older firmware allowed
    // odd MHz) and the default was used instead: the stored value, reported until rdv is set.
    bool rdv_replaced = false;
    uint16_t rdv_stored = 0;
};

Settings settings_load();               // defaults if nothing stored
bool settings_save(const Settings& s);  // NVS namespace "flrc"
const char* role_name(Role r);
bool parse_role(const char* s, Role& out);
