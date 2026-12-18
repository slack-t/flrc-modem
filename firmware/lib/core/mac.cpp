#include "mac.h"

Mac::Mac(Role role, uint32_t my_mac_lo, uint16_t session, MacTiming t)
    : t_(t), configured_(role), my_mac_(my_mac_lo), session_(session),
      rng_(my_mac_lo ^ ((uint32_t)session << 16) ^ 0x9E3779B9u) {
    state_ = role == Role::SLAVE ? S_LISTEN : M_WAIT;
    deadline_ = 0;
}

const char* Mac::down_reason() const {
    if (link_up_) return "";
    return configured_ == Role::SLAVE || !acting_master() ? "no_master" : "no_peer";
}

Control Mac::base_ctrl() const {
    Control c{};
    c.session = session_;
    c.frame = frame_;
    c.is_master = acting_master();
    c.link_up = link_up_;
    c.queue_pkts = my_queue_;
    c.mac_lo = my_mac_;
    c.sw_kind = SwKind::NONE;
    c.survey_chan = kChanNone;
    c.survey_res_chan = kChanNone;
    return c;
}

void Mac::become_slave() {
    state_ = S_LISTEN;
    synced_ = false;
}

void Mac::become_master(int64_t now_us) {
    state_ = M_WAIT;
    deadline_ = now_us;
}

int64_t Mac::next_deadline_us() const {
    if (state_ != S_LISTEN) return deadline_;
    // Nothing scheduled: wake for the next timeout that could change state.
    if (synced_) return last_peer_rx_ + t_.slave_sync_timeout_us + 1;
    if (link_up_) return last_peer_rx_ + t_.link_down_us + 1;
    if (!rendezvous_) return last_peer_rx_ + t_.rendezvous_after_us + 1;
    return INT64_MAX;
}

void Mac::set_timing(const MacTiming& t) {
    pending_t_ = t;
    timing_pending_ = true;
    if (state_ == S_LISTEN && !synced_) apply_pending_timing();
}

MacAction Mac::retime_burst(int64_t now_us) {
    frame_--;                       // master_burst counts the frame again
    return master_burst(now_us);
}

void Mac::reserve_gap_us(uint32_t us) {
    if (state_ == M_WAIT) deadline_ += us;   // the next frame is already scheduled
    else gap_us_ += us;
}

void Mac::apply_pending_timing() {
    if (!timing_pending_) return;
    t_ = pending_t_;
    timing_pending_ = false;
}

uint32_t Mac::jitter() {
    rng_ = rng_ * 1664525u + 1013904223u;
    return t_.beacon_jitter_us ? (rng_ >> 8) % t_.beacon_jitter_us : 0;
}

void Mac::schedule_next_frame(int64_t now_us, bool turnaround) {
    state_ = M_WAIT;
    // Without a peer, only jittered beacons: two masters must leave each other long,
    // unaligned listening windows, or neither ever hears the other.
    bool data = link_up_ && (my_queue_ > 0 || peer_queue_ > 0);
    int64_t next = data ? now_us + (turnaround ? t_.turnaround_us : 0)
                        : frame_start_ + t_.idle_cadence_us + (link_up_ ? 0 : jitter());
    next += gap_us_;
    gap_us_ = 0;
    deadline_ = next > now_us ? next : now_us;
}

MacAction Mac::master_burst(int64_t now_us) {
    apply_pending_timing();
    const uint32_t budget = t_.max_frame_us - 2 * t_.turnaround_us - 2 * t_.ctrl_pkt_us;
    const uint32_t total = budget / t_.data_pkt_us;
    uint32_t nm = 0, ns = 0;
    if (!link_up_) {
        // beacon only
    } else if (my_queue_ && peer_queue_) {
        ns = peer_queue_ < total / 2 ? peer_queue_ : total / 2;
        nm = my_queue_ < total - ns ? my_queue_ : total - ns;
        ns = peer_queue_ < total - nm ? peer_queue_ : total - nm;
    } else if (peer_queue_) {
        ns = peer_queue_ < total ? peer_queue_ : total;
    } else {
        nm = my_queue_ < total ? my_queue_ : total;
    }
    frame_++;
    frame_start_ = now_us;
    state_ = M_TX;
    deadline_ = now_us + t_.max_frame_us;   // safety net if on_burst_done never comes
    MacAction a;
    a.kind = MacAction::TX_BURST;
    a.max_data_pkts = (uint16_t)nm;
    a.ctrl = base_ctrl();
    a.ctrl.burst_us = (uint32_t)(nm * t_.data_pkt_us);
    a.ctrl.grant_us = (uint32_t)(t_.ctrl_pkt_us + ns * t_.data_pkt_us);
    a.ctrl.last = nm == 0;
    grant_us_ = a.ctrl.grant_us;
    return a;
}

MacAction Mac::slave_burst() {
    state_ = S_TX;
    deadline_ += t_.max_frame_us;
    uint32_t n = grant_us_ > t_.ctrl_pkt_us ? (grant_us_ - t_.ctrl_pkt_us) / t_.data_pkt_us : 0;
    MacAction a;
    a.kind = MacAction::TX_BURST;
    a.max_data_pkts = (uint16_t)n;
    a.ctrl = base_ctrl();
    a.ctrl.burst_us = (uint32_t)(n * t_.data_pkt_us);
    a.ctrl.last = n == 0;
    return a;
}

void Mac::check_timeouts(int64_t now_us) {
    if (start_us_ == INT64_MIN) {
        start_us_ = now_us;
        if (last_peer_rx_ < now_us - (int64_t)t_.rendezvous_after_us) last_peer_rx_ = now_us;
    }
    const int64_t quiet = now_us - last_peer_rx_;
    if (synced_ && !acting_master() && quiet > (int64_t)t_.slave_sync_timeout_us) {
        synced_ = false;
        sync_losses_++;
        if (state_ == S_WAIT_TURN) state_ = S_LISTEN;
    }
    if (quiet > (int64_t)t_.link_down_us) {
        link_up_ = false;
        // A master that stepped down for a peer that has gone resumes its own role.
        if (configured_ != Role::SLAVE && !acting_master()) become_master(now_us);
    }
    if (quiet > (int64_t)t_.rendezvous_after_us) rendezvous_ = true;
}

MacAction Mac::on_tick(int64_t now_us) {
    check_timeouts(now_us);
    switch (state_) {
        case M_WAIT:
            if (now_us >= deadline_) return master_burst(now_us);
            break;
        case M_RX:
            if (now_us >= deadline_) {                 // slave silent; turnaround already waited
                schedule_next_frame(now_us, false);
                if (now_us >= deadline_) return master_burst(now_us);
            }
            break;
        case S_WAIT_TURN:
            if (now_us >= deadline_) return slave_burst();
            break;
        case M_TX:
        case S_TX:
            if (now_us >= deadline_) on_burst_done(now_us);   // burst never confirmed
            break;
        default:
            break;
    }
    return MacAction{};
}

void Mac::on_burst_done(int64_t now_us) {
    if (state_ == M_TX) {
        state_ = M_RX;
        deadline_ = now_us + 2 * t_.turnaround_us + grant_us_ + t_.reply_slack_us + 2 * t_.prop_us;
    } else if (state_ == S_TX) {
        state_ = S_LISTEN;
    }
}

MacAction Mac::on_control(const Control& c, int64_t now_us) {
    if (start_us_ == INT64_MIN) start_us_ = now_us;
    if (have_peer_session_ && c.session != peer_session_) {
        session_changed_ = true;
        peer_restarts_++;
    }
    have_peer_session_ = true;
    peer_session_ = c.session;
    last_peer_rx_ = now_us;
    link_up_ = true;
    rendezvous_ = false;
    peer_queue_ = c.queue_pkts;

    if (acting_master()) {
        if (!c.is_master) {                            // slave's reply
            if (c.last) schedule_next_frame(now_us);
            else {
                state_ = M_RX;
                deadline_ = now_us + c.burst_us + t_.turnaround_us + t_.reply_slack_us;
            }
            return MacAction{};
        }
        if (configured_ == Role::SLAVE || c.mac_lo >= my_mac_) return MacAction{};  // we win
        become_slave();
    }
    if (!c.is_master) return MacAction{};              // another slave: ignore
    apply_pending_timing();
    synced_ = true;
    frame_ = c.frame;
    grant_us_ = c.grant_us;
    state_ = S_WAIT_TURN;
    deadline_ = now_us + (c.last ? 0 : c.burst_us) + t_.turnaround_us;
    return MacAction{};
}

void Mac::on_data_rx(bool last, int64_t now_us) {
    if (!last) return;
    if (state_ == M_RX) schedule_next_frame(now_us);
    else if (state_ == S_WAIT_TURN) deadline_ = now_us + t_.turnaround_us;
}
