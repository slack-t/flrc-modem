#pragma once
#include <cstddef>
#include <cstdint>
#include <random>

// Lossy packet channel for host tests. Random loss, burst loss (a burst drops
// `burst_len` packets in a row) and corruption. Corruption the radio CRC would
// catch counts as loss; set_undetected() adds corruption that gets through.
class ChannelSim {
public:
    ChannelSim(uint32_t seed, double p_loss, double p_burst_start, uint32_t burst_len,
               double p_corrupt)
        : rng_(seed), p_loss_(p_loss), p_burst_(p_burst_start), burst_len_(burst_len),
          p_corrupt_(p_corrupt) {}
    void set_undetected(double p) { p_undetected_ = p; }
    void set_loss(double p) { p_loss_ = p; }
    // false = packet lost (or rejected by the radio CRC). May flip bits and return true.
    bool pass(uint8_t* pkt, size_t n);
    uint32_t lost() const { return lost_; }
    uint32_t passed() const { return passed_; }

private:
    double uni() { return std::uniform_real_distribution<double>(0.0, 1.0)(rng_); }
    std::mt19937 rng_;
    double p_loss_, p_burst_;
    uint32_t burst_len_;
    double p_corrupt_, p_undetected_ = 0;
    uint32_t burst_left_ = 0, lost_ = 0, passed_ = 0;
};
