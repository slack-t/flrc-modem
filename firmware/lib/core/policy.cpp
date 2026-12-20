#include "policy.h"

namespace {
bool counts(const DirQuality& d) { return d.pkts >= (uint32_t)LinkPolicy::kMinPkts; }
bool lossy(const DirQuality& d, int pct) { return counts(d) && d.loss_q8 * 100u > (uint32_t)pct * 255u; }
bool known(const DirQuality& d) { return d.rssi_dbm != 0; }
}  // namespace

int LinkPolicy::margin_at(const DirQuality& d, int step, int at_step) {
    const PhyStep& s = phy_step(at_step);
    int floor = s.sens_dbm;
    if (d.noise_dbm != kNoiseUnknown) {
        const int noise = d.noise_dbm + s.noise_off_db - phy_step(step).noise_off_db;
        if (noise + s.req_snr_db > floor) floor = noise + s.req_snr_db;
    }
    return d.rssi_dbm - floor;
}

int LinkPolicy::margin_db(const DirQuality& d, int step) { return margin_at(d, step, step); }

int LinkPolicy::hold_off_s(int step) const {
    if (step < 0 || step >= kStepCount || fails_[step] == 0) return 0;
    long h = (long)kHoldBaseS << (fails_[step] - 1 < 10 ? fails_[step] - 1 : 10);
    return h > kHoldMaxS ? kHoldMaxS : (int)h;
}

void LinkPolicy::record_margins(const int8_t m[kStepCount], int64_t now) {
    const int64_t slot = now / kBucketUs;
    const int i = (int)(slot % kBuckets);
    if (!hist_used_[i] || hist_slot_[i] != slot) {
        hist_used_[i] = true;
        hist_slot_[i] = slot;
        for (int k = 0; k < kStepCount; k++) hist_[i][k] = 127;
    }
    for (int k = 0; k < kStepCount; k++)
        if (m[k] < hist_[i][k]) hist_[i][k] = m[k];
}

int LinkPolicy::min_margin(int step, int64_t now) const {
    const int64_t slot = now / kBucketUs;
    int m = 127;
    for (int i = 0; i < kBuckets; i++)
        if (hist_used_[i] && slot - hist_slot_[i] < kBuckets && hist_[i][step] < m) m = hist_[i][step];
    return m;
}

void LinkPolicy::stepped_down_from(int step, int64_t now) {
    if (step >= 0 && step < kStepCount && now - climbed_at_[step] < kEarlyLossUs) unstable_[step] = true;
}

void LinkPolicy::on_rate_applied(int step, bool trial, int64_t now) {
    if (trial && step >= 0 && step < kStepCount) climbed_at_[step] = now;
    step_ = step;
    trial_ = trial;
    if (trial) trial_end_ = now + kTrialUs;
    settle_until_ = now + kSettleUs;
    clean_since_ = now;
}

void LinkPolicy::fail_trial(int64_t now) {
    if (!trial_) return;
    trial_ = false;
    stepped_down_from(step_, now);
    fails_[step_]++;
    failed_at_[step_] = now;
    rate_up_failed_++;
    fast_climb_ = false;
}

void LinkPolicy::on_trial_result(bool ok, int64_t now) {
    if (!trial_) return;
    if (ok) { trial_ = false; fails_[step_] = 0; }
    else fail_trial(now);
}

void LinkPolicy::on_link_lost_to_slowest(int64_t now) {
    on_trial_result(false, now);
    step_ = kSlowestStep;
    fast_climb_ = false;
    clean_since_ = now;
    settle_until_ = now + kSettleUs;
}

void LinkPolicy::on_peer_restart(int64_t) {
    trial_ = false;
    for (int k = 0; k < kStepCount; k++) {
        fails_[k] = 0;
        failed_at_[k] = 0;
        unstable_[k] = false;
    }
}

void LinkPolicy::on_first_link(int64_t now) {
    fast_climb_ = true;
    clean_since_ = now;
}

void LinkPolicy::on_channel_applied(uint16_t, int64_t now) {
    settle_until_ = now + kSettleUs;
    clean_since_ = now;
}

Decision LinkPolicy::evaluate(const PolicyIn& in, int64_t now) {
    Decision d;
    step_ = in.step;
    const DirQuality* dirs[2] = {&in.to_master, &in.to_slave};
    int margin = 127;
    bool loss = false, clean = true, strong_crc = false;
    for (const DirQuality* q : dirs) {
        const int m = known(*q) ? margin_db(*q, in.step) : 127;
        if (m < margin) margin = m;
        if (lossy(*q, kLossPct)) {
            loss = true;
            if (q->crc_strong_q8 > 127) strong_crc = true;
        }
        // Loss at a strong margin is interference: no reason to stay slow (bench 2026-12-18).
        if (lossy(*q, kCleanLossPct) && m < kLossDownMarginDb) clean = false;
    }
    if (margin < kDownMarginDb) clean = false;
    if (!clean) clean_since_ = now;
    last_margin_ = margin == 127 ? 0 : margin;
    if (known(in.to_master) || known(in.to_slave)) {
        int8_t m[kStepCount];
        for (int k = 0; k < kStepCount; k++) {
            int mk = 127;
            for (const DirQuality* q : dirs)
                if (known(*q)) {
                    const int v = margin_at(*q, in.step, k);
                    if (v < mk) mk = v;
                }
            m[k] = (int8_t)(mk < -128 ? -128 : (mk > 127 ? 127 : mk));
        }
        record_margins(m, now);
    }
    if (in.step >= 0 && in.step < kStepCount && unstable_[in.step] &&
        now - climbed_at_[in.step] >= kEarlyLossUs)
        unstable_[in.step] = false;          // held long enough after the climb

    // A pin overrides everything about the rate.
    if (pin_ >= 0 && in.step != pin_) {
        d.act = pin_ > in.step ? Act::RATE_DOWN : Act::RATE_UP;
        d.step = (uint8_t)pin_;
        return d;
    }
    if (now < settle_until_) return d;

    if (initial_move_) {
        initial_move_ = false;
        uint16_t to;
        if (in.chan_mhz == scores_.rendezvous() && scores_.best(in.step, now, in.chan_mhz, to)) {
            d.act = Act::CHANNEL;
            d.mhz = to;
            return d;
        }
    }

    if (trial_) {
        if ((loss && margin < kLossDownMarginDb) || margin < kDownMarginDb) {
            const int back = trial_from_ > in.step ? trial_from_ : in.step + 1;
            fail_trial(now);
            d.act = Act::RATE_DOWN;
            d.step = (uint8_t)(back < kStepCount ? back : kSlowestStep);
            return d;
        }
        if (now >= trial_end_) { trial_ = false; fails_[in.step] = 0; }
    }

    // Rule 1: interference.
    if (loss && (in.m_noise_raised || in.s_noise_raised || (margin >= kStrongMarginDb && strong_crc) ||
                 margin >= kLossDownMarginDb)) {
        scores_.on_interference(in.chan_mhz, now);
        chan_interference_++;
        uint16_t to;
        if (scores_.best(in.step, now, in.chan_mhz, to)) {
            d.act = Act::CHANNEL;
            d.mhz = to;
            d.interference = true;
            return d;
        }
    }
    // Rule 2: weak signal, or loss near the limit that rule 1 did not take.
    if (margin < kDownMarginDb || (loss && margin < kLossDownMarginDb)) {
        if (in.step < kSlowestStep && pin_ < 0) {
            d.act = Act::RATE_DOWN;
            d.step = (uint8_t)(in.step + 1);
            last_down_ = now;
            fast_climb_ = false;
            stepped_down_from(in.step, now);
            rate_down_++;
            return d;
        }
        uint16_t to;
        if (scores_.best(in.step, now, in.chan_mhz, to)) {
            d.act = Act::CHANNEL;
            d.mhz = to;
        }
        return d;
    }
    // Rule 3: room to go faster.
    if (pin_ < 0 && in.step > 0 && !trial_ && (known(in.to_master) || known(in.to_slave)) &&
        (fast_climb_ || now - clean_since_ >= kCleanUs) && now - last_down_ >= kNoUpAfterDownUs) {
        // One step at a time; the first climb after a link-up from rendezvous goes
        // straight to the fastest step with margin (still a single trial).
        int up = -1;
        for (int cand = in.step - 1; cand >= 0; cand--) {
            bool ok = true;
            for (const DirQuality* q : dirs)
                if (known(*q) && margin_at(*q, in.step, cand) < kUpMarginDb) ok = false;
            if (fails_[cand] && now - failed_at_[cand] < (int64_t)hold_off_s(cand) * 1000000) ok = false;
            if (unstable_[cand] && min_margin(cand, now) < kUpMarginDb) ok = false;
            if (!ok) break;
            up = cand;
            if (!fast_climb_) break;
        }
        if (up >= 0) {
            fast_climb_ = false;
            trial_from_ = in.step;
            d.act = Act::RATE_UP;
            d.step = (uint8_t)up;
            rate_up_++;
            return d;
        }
    }
    return d;
}
