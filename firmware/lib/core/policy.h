#pragma once
#include <cstdint>
#include "chanscore.h"
#include "phy_step.h"
#include "quality.h"

// Inputs for one evaluation (every 500 ms on the master).
struct PolicyIn {
    DirQuality to_master, to_slave;   // what each end receives
    int step = 0;
    uint16_t chan_mhz = 0;
    bool m_noise_raised = false, s_noise_raised = false;
};

enum class Act { NONE, RATE_DOWN, RATE_UP, CHANNEL };

struct Decision {
    Act act = Act::NONE;
    uint8_t step = 0;     // RATE_*: the new step
    uint16_t mhz = 0;     // CHANNEL: the new channel
    bool interference = false;   // CHANNEL: moving away from interference (rule 1)
};

// The master's decision table (design §5.2), first rule wins:
//   1 interference (loss with raised noise, or strong-signal CRC failures) -> channel;
//   2 weak signal or unexplained loss -> one step slower (at the slowest: channel or stay);
//   3 clean with margin to spare -> one step faster, as a 5 s trial.
// A failed trial returns one step and doubles that step's hold-off (60 s .. 15 min).
class LinkPolicy {
public:
    // Thresholds (starting values; tuned in simulation and on the bench).
    static constexpr int kDownMarginDb = 3, kStrongMarginDb = 6, kUpMarginDb = 8;
    // Loss at or above this margin is interference: a slower step (3-9 dB more
    // sensitivity) cannot help, so it never steps the rate down (bench 2026-12-18).
    static constexpr int kLossDownMarginDb = 10;
    static constexpr int kLossPct = 5, kCleanLossPct = 1, kMinPkts = 20;
    static constexpr int64_t kCleanUs = 10000000, kNoUpAfterDownUs = 60000000,
                             kTrialUs = 5000000, kSettleUs = 1000000;
    static constexpr int kHoldBaseS = 60, kHoldMaxS = 900;
    // A step lost within kEarlyLossUs of climbing into it is "unstable": the next climb
    // into it needs the margin to have held over the whole last kEarlyLossUs.
    static constexpr int64_t kEarlyLossUs = 600000000, kBucketUs = 30000000;
    static constexpr int kBuckets = (int)(kEarlyLossUs / kBucketUs) + 1;   // covers >= kEarlyLossUs

    explicit LinkPolicy(ChanScores& scores) : scores_(scores) {}
    void set_pin(int step) { pin_ = step; }   // -1 = auto
    int pin() const { return pin_; }
    Decision evaluate(const PolicyIn& in, int64_t now);
    void on_rate_applied(int step, bool trial, int64_t now);
    // A trial that lost the link (the Link fell back to the slowest step) counts as failed.
    void on_trial_result(bool ok, int64_t now);
    void on_link_lost_to_slowest(int64_t now);
    void on_first_link(int64_t now);
    // The peer restarted: failed climbs (often caused by the restart itself) no longer
    // count, so the hold-offs and "unstable" marks are cleared.
    void on_peer_restart(int64_t now);
    void on_channel_applied(uint16_t mhz, int64_t now);
    // The boot scan (or a fallback to rendezvous) gives fresh noise data: the next
    // evaluation may move off the rendezvous channel once, to the best channel.
    void want_initial_move() { initial_move_ = true; }
    int hold_off_s(int step) const;
    static int margin_db(const DirQuality& d, int step);
    // Margin the same signal would have at `at_step` (noise converted between steps).
    static int margin_at(const DirQuality& d, int step, int at_step);
    uint32_t rate_downs() const { return rate_down_; }
    uint32_t rate_ups() const { return rate_up_; }
    uint32_t rate_up_fails() const { return rate_up_failed_; }
    uint32_t chan_interference() const { return chan_interference_; }
    int last_margin_db() const { return last_margin_; }

private:
    void fail_trial(int64_t now);
    void stepped_down_from(int step, int64_t now);
    void record_margins(const int8_t m[kStepCount], int64_t now);
    int min_margin(int step, int64_t now) const;   // over the last kEarlyLossUs

    ChanScores& scores_;
    int pin_ = -1;
    int step_ = kSlowestStep;
    bool trial_ = false;
    int trial_from_ = 0;            // step to return to if the trial fails
    int64_t trial_end_ = 0;
    int64_t settle_until_ = 0;
    int64_t clean_since_ = 0;
    int64_t last_down_ = INT64_MIN / 2;
    bool fast_climb_ = false;       // first link from rendezvous: no 10 s wait per climb
    bool initial_move_ = false;
    int fails_[kStepCount] = {};
    int64_t failed_at_[kStepCount] = {};
    int last_margin_ = 0;
    int64_t climbed_at_[kStepCount] = {INT64_MIN / 2, INT64_MIN / 2, INT64_MIN / 2, INT64_MIN / 2};
    bool unstable_[kStepCount] = {};
    int8_t hist_[kBuckets][kStepCount] = {};
    int64_t hist_slot_[kBuckets] = {};
    bool hist_used_[kBuckets] = {};
    uint32_t rate_down_ = 0, rate_up_ = 0, rate_up_failed_ = 0, chan_interference_ = 0;
};
