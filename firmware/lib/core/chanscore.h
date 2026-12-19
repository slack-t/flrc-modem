#pragma once
#include <cstdint>
#include "chanlist.h"
#include "phy_step.h"

// Per-channel noise history at both ends of the link, plus an interference penalty
// that fades with a 5-minute half-life (it replaces the old 10-minute ban). Readings
// are kept per rate step, because a narrower receive bandwidth reads quieter; scores
// convert between steps with phy_step().noise_off_db. Pure: time is passed in.
class ChanScores {
public:
    static constexpr uint16_t kFirst = 2402, kLast = 2480, kStep = 2;
    static constexpr int kCount = (kLast - kFirst) / kStep + 1;

    explicit ChanScores(uint16_t rdv_mhz);
    void seed_boot(uint16_t mhz, int8_t peak_dbm);   // master's startup scan, step 0
    // One survey sample; `end` 0 = master, 1 = slave.
    void on_survey(uint16_t mhz, int end, int step, int8_t peak, int8_t avg, int64_t now);
    void on_interference(uint16_t mhz, int64_t now);
    // Noise or busy share well above this channel's history at the same step (false
    // until there are 3 samples there).
    bool noise_raised(uint16_t mhz, int end, int step, int8_t noise_dbm, uint8_t busy_q8) const;
    // Lower is better: worse end's noise converted to `step`, +10 dB for an always-busy
    // channel, plus the fading interference penalty.
    float score(uint16_t mhz, int step, int64_t now) const;
    // 1 and `out_mhz` when a channel beats `exclude_mhz` by at least 3 dB; equal
    // scores prefer distance from it (Wi-Fi is 20 MHz wide). 0 otherwise.
    int best(int step, int64_t now, uint16_t exclude_mhz, uint16_t& out_mhz) const;
    // Channels `best` may pick (bit i = 2402 + 2i MHz); default all.
    void set_allowed(uint64_t mask) { allowed_ = mask; }
    bool allowed(uint16_t mhz) const { return chanlist_has(allowed_, mhz); }
    uint16_t rendezvous() const { return rdv_; }
    static int index(uint16_t mhz);
    // For the `channels` listing: smoothed average and peak at `end`, converted to `step`.
    bool end_noise(uint16_t mhz, int end, int step, float& avg, float& peak) const;
    int64_t last_sample_us(uint16_t mhz) const;
    // For the display: the worse (higher) known end's smoothed average at `step`, rounded
    // and clamped to -127..0. False when neither end has samples.
    bool display_noise(uint16_t mhz, int step, int8_t& out) const;

private:
    struct Hist {
        float avg = 0, peak = 0, busy = 0;   // busy: share of samples with peak > avg + 6 dB
        uint32_t n = 0;
    };
    float end_value(int i, int end, int step) const;   // only for an end with samples
    bool end_known(int i, int end) const;

    uint16_t rdv_;
    uint64_t allowed_ = kChanAll;
    Hist h_[kCount][2][kStepCount];
    float penalty_[kCount];
    int64_t penalty_at_[kCount];
    int64_t last_us_[kCount];
};
