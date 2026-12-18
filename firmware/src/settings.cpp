#include "settings.h"
#include <cstring>
#include "nvs.h"
#include "nvs_flash.h"

static bool s_nvs_ready;

static void nvs_ready() {
    if (s_nvs_ready) return;
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    s_nvs_ready = true;
}

Settings settings_load() {
    Settings s;
    nvs_ready();
    nvs_handle_t h;
    if (nvs_open("flrc", NVS_READONLY, &h) != ESP_OK) return s;
    uint8_t u8;
    int8_t i8;
    uint16_t u16;
    if (nvs_get_u8(h, "role", &u8) == ESP_OK && u8 <= 2) s.role = (Role)u8;
    if (nvs_get_u8(h, "cr", &u8) == ESP_OK && (u8 == 12 || u8 == 34 || u8 == 11)) s.cr = u8;
    if (nvs_get_i8(h, "power", &i8) == ESP_OK && i8 >= -18 && i8 <= 13) s.power_dbm = i8;
    if (nvs_get_u16(h, "rdv", &u16) == ESP_OK && u16 >= 2402 && u16 <= 2480) s.rdv_mhz = u16;
    if (nvs_get_i8(h, "rate", &i8) == ESP_OK && i8 >= -1 && i8 <= 3) s.rate = i8;
    if (nvs_get_u8(h, "range", &u8) == ESP_OK && u8 <= 100) s.range_km = u8;
    nvs_close(h);
    return s;
}

bool settings_save(const Settings& s) {
    nvs_ready();
    nvs_handle_t h;
    if (nvs_open("flrc", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_u8(h, "role", (uint8_t)s.role) == ESP_OK &&
              nvs_set_u8(h, "cr", s.cr) == ESP_OK &&
              nvs_set_i8(h, "power", s.power_dbm) == ESP_OK &&
              nvs_set_u16(h, "rdv", s.rdv_mhz) == ESP_OK && nvs_set_i8(h, "rate", s.rate) == ESP_OK &&
              nvs_set_u8(h, "range", s.range_km) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}

const char* role_name(Role r) {
    switch (r) {
        case Role::MASTER: return "master";
        case Role::SLAVE: return "slave";
        default: return "auto";
    }
}

bool parse_role(const char* s, Role& out) {
    if (!strcmp(s, "master")) out = Role::MASTER;
    else if (!strcmp(s, "slave")) out = Role::SLAVE;
    else if (!strcmp(s, "auto")) out = Role::AUTO;
    else return false;
    return true;
}
