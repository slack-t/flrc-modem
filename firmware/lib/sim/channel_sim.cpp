#include "channel_sim.h"

bool ChannelSim::pass(uint8_t* pkt, size_t n) {
    bool lost = false;
    if (burst_left_ > 0) {
        burst_left_--;
        lost = true;
    } else if (p_burst_ > 0 && uni() < p_burst_) {
        burst_left_ = burst_len_ ? burst_len_ - 1 : 0;
        lost = true;
    } else if (uni() < p_loss_ || uni() < p_corrupt_) {
        lost = true;
    }
    if (lost) { lost_++; return false; }
    if (p_undetected_ > 0 && n > 0 && uni() < p_undetected_) {
        size_t bit = rng_() % (n * 8);
        pkt[bit / 8] ^= (uint8_t)(1u << (bit % 8));
    }
    passed_++;
    return true;
}
