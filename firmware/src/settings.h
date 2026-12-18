#pragma once
#include <cstdint>
#include "mac.h"

struct Settings {
    Role role = Role::AUTO;
    uint8_t cr = 34;
    int8_t power_dbm = -18;
    uint16_t rdv_mhz = 2460;
    int8_t rate = -1;          // pinned rate step 0..3, -1 = automatic (acted on while master)
    uint8_t range_km = 0;      // link length for the propagation delay, 0..100
};

Settings settings_load();               // defaults if nothing stored
bool settings_save(const Settings& s);  // NVS namespace "flrc"
const char* role_name(Role r);
bool parse_role(const char* s, Role& out);
