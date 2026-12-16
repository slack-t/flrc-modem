#include "esp_random.h"
#include "host_task.h"
#include "link_task.h"
#include "oled.h"
#include "radio_test.h"
#include "settings.h"

extern "C" void app_main(void) {
    Settings s = settings_load();
    uint16_t session = (uint16_t)esp_random();
    host_start();
    host_set_identity(role_name(s.role), session);
    rtest_register();
    link_start(s, session);
    oled_start();
    host_sendf(FrameType::LOG, "READY fw=" FW_VERSION);
}
