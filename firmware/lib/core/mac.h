#pragma once
#include <cstdint>
#include "wire.h"

enum class Role { MASTER, SLAVE, AUTO };

// Airtimes measured on the bench (hil/results/2026-12-16-radio.md), with margin.
struct MacTiming {
    uint32_t data_pkt_us = 1360, ctrl_pkt_us = 750, turnaround_us = 150, max_frame_us = 20000,
             idle_cadence_us = 50000, slave_sync_timeout_us = 200000, link_down_us = 1000000,
             rendezvous_after_us = 3000000, reply_slack_us = 2000, beacon_jitter_us = 10000;
    uint32_t prop_us = 0;              // one-way propagation delay
    uint32_t peer_heard_us = 150000;   // ARQ give-up limits run only while the peer was heard this recently
};

struct MacAction {
    enum Kind { NONE, TX_BURST } kind = NONE;
    uint16_t max_data_pkts = 0;
    // Filled: last, session, frame, is_master, link_up, burst_us (for max_data_pkts),
    // grant_us, queue_pkts, mac_lo, sw_kind = none, survey = none. The link fills ARQ/quality
    // fields and corrects burst_us/last to the packets it actually sends.
    Control ctrl{};
};

// TDD medium access: master burst -> turnaround -> slave burst -> turnaround.
// Pure state machine; time is passed in. Link calls on_tick at next_deadline_us().
class Mac {
public:
    Mac(Role role, uint32_t my_mac_lo, uint16_t session, MacTiming t = {});
    MacAction on_control(const Control& c, int64_t now_us);
    void on_data_rx(bool last, int64_t now_us);
    MacAction on_tick(int64_t now_us);
    void on_burst_done(int64_t now_us);
    void set_my_queue(uint16_t pkts) { my_queue_ = pkts; }
    int64_t next_deadline_us() const;
    Role role() const { return acting_master() ? Role::MASTER : Role::SLAVE; }
    bool link_up() const { return link_up_; }
    bool in_rendezvous() const { return rendezvous_; }
    bool peer_session_changed() { bool c = session_changed_; session_changed_ = false; return c; }
    const char* down_reason() const;
    uint32_t sync_losses() const { return sync_losses_; }
    uint32_t peer_restarts() const { return peer_restarts_; }
    uint16_t frame() const { return frame_; }
    const MacTiming& timing() const { return t_; }
    // New timing (rate step change). Takes effect at the next frame boundary: the
    // master's next burst, the slave's next frame from the master, or at once while
    // the slave is not synced.
    void set_timing(const MacTiming& t);
    // Master, right after on_tick returned a burst for a frame that switches the rate:
    // the same frame planned again with the pending timing.
    MacAction retime_burst(int64_t now_us);
    // Master: the frame after the current one starts `us` later (a survey slot).
    void reserve_gap_us(uint32_t us);
    bool master_between_frames() const { return state_ == M_WAIT; }

private:
    enum State { M_WAIT, M_TX, M_RX, S_LISTEN, S_WAIT_TURN, S_TX };
    bool acting_master() const { return state_ == M_WAIT || state_ == M_TX || state_ == M_RX; }
    void become_slave();
    void become_master(int64_t now_us);
    void schedule_next_frame(int64_t now_us, bool turnaround = true);
    MacAction master_burst(int64_t now_us);
    MacAction slave_burst();
    void check_timeouts(int64_t now_us);
    Control base_ctrl() const;
    uint32_t jitter();

    void apply_pending_timing();

    MacTiming t_;
    MacTiming pending_t_;
    bool timing_pending_ = false;
    Role configured_;
    uint32_t my_mac_;
    uint16_t session_;
    State state_;
    uint16_t frame_ = 0;
    uint16_t my_queue_ = 0, peer_queue_ = 0;
    uint32_t grant_us_ = 0;          // slave: airtime granted by the master
    uint32_t gap_us_ = 0;            // master: reserved before the next frame
    int64_t frame_start_ = 0;
    int64_t deadline_ = 0;           // state-specific: frame start, reply timeout, our turn
    int64_t last_peer_rx_ = INT64_MIN / 2;
    int64_t start_us_ = INT64_MIN;   // first tick seen (link-down timing without any peer)
    bool synced_ = false;
    bool link_up_ = false;
    bool rendezvous_ = false;
    bool have_peer_session_ = false;
    uint16_t peer_session_ = 0;
    bool session_changed_ = false;
    uint32_t sync_losses_ = 0, peer_restarts_ = 0;
    uint32_t rng_;
};
