#include "usb_port.h"
#include "driver/usb_serial_jtag.h"

void usb_init() {
    usb_serial_jtag_driver_config_t cfg = {};
    cfg.tx_buffer_size = 8192;
    // The driver's ISR drops bytes when this ring is full. The host task never
    // stops reading and credits bound DATA in flight, so it cannot fill.
    cfg.rx_buffer_size = 16384;
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&cfg));
}

size_t usb_read(uint8_t* buf, size_t n, TickType_t wait) {
    int r = usb_serial_jtag_read_bytes(buf, n, wait);
    return r > 0 ? (size_t)r : 0;
}

void usb_write(const uint8_t* buf, size_t n) {
    while (n) {
        int w = usb_serial_jtag_write_bytes(buf, n, pdMS_TO_TICKS(100));
        if (w > 0) { buf += w; n -= (size_t)w; }
    }
}
