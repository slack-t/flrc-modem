#pragma once
#include <cstddef>
#include <cstdint>
#include "freertos/FreeRTOS.h"

void usb_init();
// Reads up to n bytes, waiting at most `wait` for the first one.
size_t usb_read(uint8_t* buf, size_t n, TickType_t wait);
// Writes all n bytes, blocking while the host is not reading.
void usb_write(const uint8_t* buf, size_t n);
