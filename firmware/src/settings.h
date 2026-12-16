#pragma once
#include <cstdint>
#include "mac.h"

struct Settings {
    Role role = Role::AUTO;
    uint8_t cr = 34;
    int8_t power_dbm = -18;
    uint16_t rdv_mhz = 2460;
};

Settings settings_load();               // defaults if nothing stored
bool settings_save(const Settings& s);  // NVS namespace "flrc"
const char* role_name(Role r);
bool parse_role(const char* s, Role& out);
