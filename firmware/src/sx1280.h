#pragma once
#include <atomic>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/spi_master.h"
#include "radio_port.h"

// Direct SPI driver for the SX1280 in FLRC mode (rate steps from phy_step.h, BT 0.5, 4-byte CRC).
// Not thread-safe: one task owns the radio.
class Sx1280 : public RadioPort {
public:
    bool init();                                   // SPI bus, GPIOs, DIO1 interrupt
    bool configure(const RadioConfig& c) override;
    void set_freq(uint16_t mhz) override;
    void set_step(int step) override;   // kept across recover()
    int step() const override { return step_; }
    void start_rx() override;
    size_t tx_burst(const uint8_t* const* pkts, const uint8_t* lens, size_t n) override;
    bool read_rx(RxPacket& out) override;
    int8_t noise_rssi() override;
    void set_irq_task(TaskHandle_t t) { irq_task_ = t; }
    const RadioConfig& config() const { return cfg_; }
    uint8_t status();
    // Test hook: the chip forgets its configuration (as after a silent reset).
    // New TX power on the running radio (standby, SetTxParams, back to RX); kept by recover().
    void set_power(int8_t dbm);
    // PA board's RF switch: RXEN (GPIO 21) high while receiving, TXEN (GPIO 10) high while
    // sending, both low otherwise. Off: the pins are released (plain board). Call before
    // configure().
    void set_pa(bool on);
    void inject_chip_reset() { hw_reset(); }
    // Test hook (`rtest rssi_offset`): subtracted from every RSSI the board measures,
    // so the bench can play a weak link. Safe to set from another task; never saved.
    void set_rssi_offset(int8_t db) { rssi_offset_ = db; }
    int8_t rssi_offset() const { return rssi_offset_; }

private:
    static void IRAM_ATTR dio1_isr(void* arg);
    void standby();       // STDBY_RC, RF switch pins low
    void switch_off();    // RF switch pins low (PA board only)
    bool wait_busy(uint32_t timeout_us);
    void xfer(size_t n, bool want_rx);
    void cmd(uint8_t op, const uint8_t* p, size_t n);
    void cmd1(uint8_t op, uint8_t a) { cmd(op, &a, 1); }
    uint16_t get_irq();
    void clr_irq(uint16_t m);
    void set_buf_base(uint8_t tx, uint8_t rx);
    void set_payload_len(uint8_t len);
    void write_buf(uint8_t off, const uint8_t* d, size_t n);
    void hw_reset();
    bool apply_config();
    void recover();                                 // counted reset + reconfigure

    spi_device_handle_t spi_ = nullptr;
    TaskHandle_t irq_task_ = nullptr;
    RadioConfig cfg_;
    int step_ = 0;
    std::atomic<int8_t> rssi_offset_{0};
    int8_t pkt_rssi();                              // GetPacketStatus RSSI, offset applied
    int8_t offset_rssi(int raw) const;
    bool pa_ = false;
    uint8_t pkt_len_ = 0;          // payload length currently in the packet params
    bool busy_fault_ = false;
    bool in_recover_ = false;
    int64_t busy_since_ = 0;
    int64_t last_mode_check_ = 0;
    static constexpr int64_t kModeCheckUs = 250000;
    uint8_t txb_[136];
    uint8_t rxb_[136];
};
