#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host_task.h"
#include "radio_test.h"
#include "sx1280.h"

static Sx1280 s_radio;

static void radio_task(void*) {
    s_radio.set_irq_task(xTaskGetCurrentTaskHandle());
    if (!s_radio.init() || !s_radio.configure(RadioConfig{})) {
        host_sendf(FrameType::LOG, "ERR radio init status=0x%02x", s_radio.status());
    }
    s_radio.start_rx();
    for (;;) {
        if (!rtest_poll(s_radio)) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));
    }
}

extern "C" void app_main(void) {
    host_start();
    host_set_identity("auto", (uint16_t)esp_random());
    rtest_register();
    xTaskCreatePinnedToCore(radio_task, "radio", 6144, nullptr, 10, nullptr, 1);
    host_sendf(FrameType::LOG, "READY fw=" FW_VERSION);
}
