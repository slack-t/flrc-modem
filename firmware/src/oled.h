#pragma once

// SSD1306 128x64 status screen on I2C (SDA 18, SCL 17, 0x3C), refreshed every
// 500 ms by a core-0 task. Silently does nothing if no display answers.
void oled_start();
