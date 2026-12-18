#pragma once
#include <cstddef>
#include <cstdint>

struct RadioConfig {
    uint16_t freq_mhz = 2460;
    uint8_t cr = 34;          // 12, 34 or 11 (coding rate 1/2, 3/4, 1/1)
    int8_t power_dbm = -18;
};

struct RxPacket {
    uint8_t len;              // 0 when crc_ok is false
    bool crc_ok;
    int8_t rssi;              // dBm at sync
    int64_t t_us;             // time RxDone was seen
    uint8_t data[127];
};

// The radio as the link layer sees it. Swappable (e.g. LR2021) and faked in tests.
class RadioPort {
public:
    virtual bool configure(const RadioConfig&) = 0;
    virtual void set_freq(uint16_t mhz) = 0;
    // Rate step (phy_step.h), changed in place: frequency and power kept, ends in RX.
    virtual void set_step(int step) = 0;
    virtual int step() const = 0;
    // Continuous receive until the next transmission.
    virtual void start_rx() = 0;
    // Sends packets back to back, then returns to continuous RX. Returns the number sent.
    virtual size_t tx_burst(const uint8_t* const* pkts, const uint8_t* lens, size_t n) = 0;
    // One pending received packet, non-blocking. CRC failures are returned with crc_ok=false.
    virtual bool read_rx(RxPacket& out) = 0;
    // Instantaneous channel RSSI in dBm (radio must be receiving).
    virtual int8_t noise_rssi() = 0;
    virtual ~RadioPort() = default;
};
