#pragma once
#include <cstdint>

constexpr int8_t kNoiseUnknown = -128;

// What one end sees of the direction it receives, over one evaluation window.
struct DirQuality {
    int8_t rssi_dbm = 0;            // mean packet RSSI (CRC failures included)
    int8_t noise_dbm = kNoiseUnknown;   // smoothed noise floor on the current channel
    uint8_t busy_q8 = 0;            // share of noise samples > floor + 6 dB
    uint8_t loss_q8 = 0;            // packets lost of those expected
    uint8_t crc_strong_q8 = 0;      // of the lost: CRC failures at strong RSSI
    uint32_t pkts = 0;              // packets expected in the window
};

// Accumulates per-burst results and noise samples for the direction we receive.
// Pure: time-free; the caller reads a window every evaluation period.
class QualityMeter {
public:
    // `expected` packets in a peer burst: `ok` received, `crc_fail_strong` / `crc_fail_weak`
    // received with a CRC failure at RSSI ≥ / < sensitivity + 6 dB, the rest missing.
    // `rssi_dbm` is the burst's mean RSSI over everything received.
    void on_burst(uint32_t expected, uint32_t ok, uint32_t crc_fail_strong, uint32_t crc_fail_weak,
                  int8_t rssi_dbm);
    void on_noise_sample(int8_t dbm);
    // Returns this window and starts the next; the noise floor and RSSI carry over.
    DirQuality window();
    void reset();                   // after a rate or channel change

private:
    static constexpr int kMaxSamples = 64;
    uint32_t expected_ = 0, ok_ = 0, strong_ = 0;
    int32_t rssi_sum_ = 0;
    uint32_t rssi_n_ = 0;
    int8_t rssi_ = 0;
    int8_t samples_[kMaxSamples];
    int n_samples_ = 0;
    float floor_ = 0;
    bool have_floor_ = false;
};
