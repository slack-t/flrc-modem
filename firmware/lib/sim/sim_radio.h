#pragma once
#include <cstdint>
#include <deque>
#include <vector>
#include "channel_sim.h"
#include "mac.h"
#include "radio_port.h"

class SimAir;

constexpr int8_t kCaptureDb = 10;          // signal over a co-channel interferer needed to decode
constexpr int8_t kQuietNoiseDbm = -100;   // noise reading of a quiet channel at step 0 (bench)

// RadioPort double: two of these talk through ChannelSim in virtual time.
// tx_burst advances the shared clock by the airtime of each packet; a packet
// reaches the peer at its end time, only if both are on the same frequency.
class SimRadio : public RadioPort {
public:
    SimRadio(SimAir& air, int idx) : air_(air), idx_(idx) {}
    bool configure(const RadioConfig& c) override { freq_ = c.freq_mhz; return true; }
    void set_freq(uint16_t mhz) override { freq_ = mhz; }
    void set_step(int step) override { step_ = step; }
    int step() const override { return step_; }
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
    int step_ = 0;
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
    // Packets on one frequency (both directions) arrive corrupted with probability p,
    // e.g. Wi-Fi interference: CRC failures at the true RSSI.
    void set_freq_loss(uint16_t mhz, double p) { bad_freq_ = mhz; bad_loss_ = p; }
    void set_noise(uint16_t mhz, int8_t rssi) { noise_.push_back({mhz, rssi}); }
    // Loses the next `n` data packets sent by side `from` (control packets pass).
    void drop_next_data(int from, uint32_t n) { drop_data_[from] = n; }
    // Loses the next `n` control packets sent by side `from`.
    void drop_next_ctrl(int from, uint32_t n) { drop_ctrl_[from] = n; }
    // Signal model: packets sent by `from` arrive at 0 dBm − db (default 70 dB: −70 dBm).
    // Loss rises steeply as the signal nears the receiving step's sensitivity.
    void set_path_loss_db(int from, double db) { path_loss_[from] = db; }
    double signal_dbm(int from) const { return -path_loss_[from]; }
    // An interferer on `mhz` heard by side `at` (−1 = both) at `level_dbm`, on for a
    // fraction `duty` of the time: packets it hits arrive as CRC failures at their true
    // RSSI, and noise readings there show it.
    void set_interferer(uint16_t mhz, int at, int8_t level_dbm, double duty) {
        interferers_.push_back({mhz, at, level_dbm, duty});
    }
    void set_prop_delay_us(uint32_t us) { prop_us_ = us; }
    // Packets sent by `from` at `step` never arrive (a step the margin estimate overrates).
    void set_dead_step(int from, int step) { dead_step_[from] = step; }

private:
    friend class SimRadio;
    uint32_t drop_data_[2] = {0, 0};
    uint32_t drop_ctrl_[2] = {0, 0};
    MacTiming t_;
    int64_t now_ = 0;
    ChannelSim ch_[2];
    SimRadio radios_[2];
    uint16_t bad_freq_ = 0;
    double bad_loss_ = 0;
    int dead_step_[2] = {-1, -1};
    std::mt19937 rng_{99};
    struct Noise { uint16_t mhz; int8_t rssi; };
    std::vector<Noise> noise_;
    double path_loss_[2] = {70, 70};
    struct Interferer { uint16_t mhz; int at; int8_t level; double duty; };
    std::vector<Interferer> interferers_;
    uint32_t prop_us_ = 0;
    double uni() { return std::uniform_real_distribution<double>(0, 1)(rng_); }
    // Level of an interferer that is on right now at side `at` on `mhz`, or false.
    bool interference(int at, uint16_t mhz, int8_t& level);
};
