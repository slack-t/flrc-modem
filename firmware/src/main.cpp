#include "esp_random.h"
#include "host_task.h"

extern "C" void app_main(void) {
    host_start();
    host_set_identity("auto", (uint16_t)esp_random());
    host_sendf(FrameType::LOG, "READY fw=" FW_VERSION);
}
