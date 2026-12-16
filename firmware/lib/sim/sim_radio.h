#pragma once
#include <cstdint>
#include <deque>
#include <vector>
#include "channel_sim.h"
#include "mac.h"
#include "radio_port.h"

class SimAir;

// RadioPort double: two of these talk through ChannelSim in virtual time.
// tx_burst advances the shared clock by the airtime of each packet; a packet
// reaches the peer at its end time, only if both are on the same frequency.
class SimRadio : public RadioPort {
public:
    SimRadio(SimAir& air, int idx) : air_(air), idx_(idx) {}
    bool configure(const RadioConfig& c) override { freq_ = c.freq_mhz; return true; }
    void set_freq(uint16_t mhz) override { freq_ = mhz; }
    void start_rx() override {}
    size_t tx_burst(const uint8_t* const* pkts, const uint8_t* lens, size_t n) override;
    bool read_rx(RxPacket& out) override;
    int8_t noise_rssi() override;
    int64_t next_arrival() const { return inbox_.empty() ? INT64_MAX : inbox_.front().t_us; }
    void flush() { inbox_.clear(); }
    uint16_t freq() const { return freq_; }
    uint32_t max_burst_mismatch_us() const { return mismatch_; }
    uint32_t bursts() const { return bursts_; }

private:
    friend class SimAir;
    SimAir& air_;
    int idx_;
    uint16_t freq_ = 2460;
    std::deque<RxPacket> inbox_;
    uint32_t mismatch_ = 0, bursts_ = 0;
};

class SimAir {
public:
    SimAir(ChannelSim a_to_b, ChannelSim b_to_a, MacTiming t)
        : t_(t), ch_{a_to_b, b_to_a}, radios_{SimRadio(*this, 0), SimRadio(*this, 1)} {}
    int64_t now() const { return now_; }
    void advance_to(int64_t t) { if (t > now_) now_ = t; }
    SimRadio& radio(int i) { return radios_[i]; }
    ChannelSim& channel(int from) { return ch_[from]; }
    // Extra loss on one frequency (both directions), e.g. Wi-Fi interference.
    void set_freq_loss(uint16_t mhz, double p) { bad_freq_ = mhz; bad_loss_ = p; }
    void set_noise(uint16_t mhz, int8_t rssi) { noise_.push_back({mhz, rssi}); }
    // Loses the next `n` data packets sent by side `from` (control packets pass).
    void drop_next_data(int from, uint32_t n) { drop_data_[from] = n; }

private:
    friend class SimRadio;
    uint32_t drop_data_[2] = {0, 0};
    MacTiming t_;
    int64_t now_ = 0;
    ChannelSim ch_[2];
    SimRadio radios_[2];
    uint16_t bad_freq_ = 0;
    double bad_loss_ = 0;
    std::mt19937 rng_{99};
    struct Noise { uint16_t mhz; int8_t rssi; };
    std::vector<Noise> noise_;
};
