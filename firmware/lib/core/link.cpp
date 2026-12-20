#include "link.h"
#include "phy_step.h"
#include <cstdio>
#include <cstring>

namespace {
constexpr uint16_t kAnnounceFrames = 4;   // switch at least 3 frames after the announcement
constexpr int64_t kRevertSlackUs = 5000;
constexpr uint32_t kSurveyGapUs = Link::kSurveyUs + 500;   // the slot plus retuning, both ways
constexpr uint16_t kSurveyLeadFrames = 2;
bool frame_reached(uint16_t frame, uint16_t at) { return (int16_t)(frame - at) >= 0; }
}  // namespace

Link::Link(RadioPort& radio, Role role, uint32_t mac_lo, uint16_t session, SduSink sink, void* ctx,
           uint32_t prop_us, uint16_t rdv_mhz)
    : radio_(radio), mac_(role, mac_lo, session, timing_for_step(kSlowestStep, prop_us)), rx_(sink, ctx),
      scores_(rdv_mhz), policy_(scores_), prop_us_(prop_us), freq_(rdv_mhz) {
    radio_.set_step(kSlowestStep);
    tx_.set_frame_us(mac_.timing().max_frame_us);
}

void Link::set_fixed_step(int step, const MacTiming& t, uint16_t kbps) {
    fixed_ = true;
    fixed_t_ = t;
    fixed_kbps_ = kbps;
    policy_.set_pin(step);
    radio_.set_step(step);
    mac_.set_timing(t);
    tx_.set_frame_us(t.max_frame_us);
}

MacTiming Link::timing_of(int step) const { return fixed_ ? fixed_t_ : timing_for_step(step, prop_us_); }

void Link::reset_quality() {
    rx_q_.reset();
    peer_q_.reset();
    burst_crc_strong_ = burst_crc_weak_ = 0;
    burst_rssi_sum_ = 0;
    burst_rssi_n_ = 0;
}

void Link::hold_arq(int64_t now_us) {
    arq_held_ = true;
    tx_.set_switching(true, now_us);
}

void Link::tune(uint16_t mhz, int64_t now_us) {
    radio_.set_freq(mhz);
    radio_.start_rx();
    freq_ = mhz;
    policy_.on_channel_applied(mhz, now_us);
    reset_quality();
    sw_pending_ = sw_echoed_ = false;
}

void Link::apply_step(int step, int64_t now_us, bool trial) {
    radio_.set_step(step);
    radio_.start_rx();
    mac_.set_timing(timing_of(step));
    tx_.set_frame_us(mac_.timing().max_frame_us);
    policy_.on_rate_applied(step, trial, now_us);
    reset_quality();
}

uint8_t Link::sw_arg() const {
    return sw_kind_ == SwKind::CHANNEL ? (uint8_t)(sw_to_ - 2400) : (uint8_t)sw_to_;
}

// Master: execute an announced switch at its frame once the slave has echoed it.
bool Link::master_switch_due(uint16_t frame, int64_t now_us) {
    if (!sw_pending_ || !frame_reached(frame, sw_at_)) return false;
    if (!sw_echoed_) {
        if (++sw_postponed_ >= kSwGiveUp) {
            // The slave keeps not confirming: it refuses (outside its channel list) or
            // does not hear us. Stay here; the policy decides again.
            sw_pending_ = false;
            (sw_kind_ == SwKind::CHANNEL ? sw_refused_ : rate_refused_)++;
            if (sw_kind_ == SwKind::CHANNEL) {
                scores_.on_interference(sw_to_, now_us);
                confirmed_ |= (1ULL << chan_bit(freq_)) | (1ULL << chan_bit(scores_.rendezvous()));
                scores_.set_allowed(allowed_ & confirmed_);
            }
            return false;
        }
        sw_at_ = (uint16_t)(frame + kAnnounceFrames);   // not confirmed yet: postpone
        return false;
    }
    hold_arq(now_us);
    if (sw_kind_ == SwKind::CHANNEL) {
        confirmed_ |= 1ULL << chan_bit(sw_to_);          // the slave followed: it allows this one
        tune(sw_to_, now_us);                           // this burst goes out on the new channel
        chan_switch_++;
        if (!sw_interf_) chan_survey_better_++;
        return false;
    }
    const int from = radio_.step(), to = sw_to_;
    sw_pending_ = sw_echoed_ = false;
    apply_step(to, now_us, to < from && policy_.pin() < 0);
    (to < from ? rate_up_ : rate_down_)++;
    return true;                                        // this burst goes out at the new rate
}

// Master: announce and repeat a switch. Slave: echo what it was told.
void Link::switch_fields(Control& c) {
    c.sw_kind = SwKind::NONE;
    if (c.is_master && !sw_pending_ && mac_.link_up() && (want_chan_ || want_rate_)) {
        if (want_chan_) {
            sw_kind_ = SwKind::CHANNEL;
            sw_to_ = want_chan_to_;
            sw_interf_ = want_chan_interf_;
        } else {
            sw_kind_ = SwKind::RATE;
            sw_to_ = want_rate_to_;
        }
        want_chan_ = want_rate_ = false;
        sw_pending_ = true;
        sw_echoed_ = false;
        sw_postponed_ = 0;
        sw_at_ = (uint16_t)(c.frame + kAnnounceFrames);
    }
    if (sw_pending_) {
        c.sw_kind = sw_kind_;
        c.sw_arg = sw_arg();
        c.sw_at = sw_at_;
    }
}

// Slave: move, remembering where we came from in case the master stayed behind.
void Link::slave_move(int64_t now_us) {
    hold_arq(now_us);
    if (sw_kind_ == SwKind::CHANNEL) {
        prev_freq_ = freq_;
        tune(sw_to_, now_us);
        chan_switch_++;
        can_revert_ = true;
        revert_sync_losses_ = mac_.sync_losses();
        return;
    }
    // Rate: the master's first frame at the new rate comes within one old idle cadence
    // plus one new frame; without it, the master never got our echo and stayed.
    prev_step_ = radio_.step();
    const int to = sw_to_;
    sw_pending_ = sw_echoed_ = false;
    revert_deadline_ = now_us + timing_of(prev_step_).idle_cadence_us + timing_of(to).max_frame_us +
                       kRevertSlackUs;
    apply_step(to, now_us, false);
    (to < prev_step_ ? rate_up_ : rate_down_)++;
    can_revert_rate_ = true;
}

// Slave: move right after answering the last frame before the switch.
void Link::switch_after_tx(uint16_t frame, int64_t now_us) {
    if (mac_.role() != Role::SLAVE || !sw_pending_) return;
    if (frame_reached((uint16_t)(frame + 1), sw_at_)) slave_move(now_us);
}

void Link::v1_probe(int64_t now_us) {
    if (v1_probe_) {
        if (now_us < v1_probe_end_ && !mac_.link_up()) return;
        v1_probe_ = false;
        radio_.set_step(kSlowestStep);
        radio_.start_rx();
        return;
    }
    if (fixed_ || mac_.link_up() || radio_.step() != kSlowestStep) {
        v1_probe_next_ = now_us + kV1ProbeEveryUs;      // only after 5 s without a link
        return;
    }
    if (now_us < v1_probe_next_) return;
    v1_probe_ = true;
    v1_probe_end_ = now_us + kV1ProbeUs;
    v1_probe_next_ = now_us + kV1ProbeEveryUs;
    radio_.set_step(0);
    radio_.start_rx();
}

void Link::channel_housekeeping(int64_t now_us) {
    const bool up = mac_.link_up();
    if (was_up_ && !up) {
        sw_pending_ = sw_echoed_ = awaiting_reply_ = want_chan_ = want_rate_ = survey_armed_ = survey_due_ = false;
        // The peer may have changed its list while we could not hear it (a restart we
        // never saw, or a new list without one): learn it again.
        confirmed_ = 0;
        scores_.set_allowed(allowed_);
    }
    if (!was_up_ && up && from_rdv_) policy_.on_first_link(now_us);
    if (up) from_rdv_ = false;
    was_up_ = up;
    if (mac_.role() == Role::SLAVE) {
        if (can_revert_rate_ && now_us > revert_deadline_) {
            can_revert_rate_ = false;
            apply_step(prev_step_, now_us, false);
            rate_revert_++;
        }
        if (can_revert_ && mac_.sync_losses() != revert_sync_losses_) {
            // Moved, but the master never showed up here: it did not get our echo and
            // stayed. Go back before the ARQ gives up on anything.
            can_revert_ = false;
            radio_.set_freq(prev_freq_);
            radio_.start_rx();
            freq_ = prev_freq_;
            policy_.on_channel_applied(prev_freq_, now_us);
            reset_quality();
            chan_revert_++;
        } else if (sw_pending_ && mac_.sync_losses() != sw_sync_losses_) {
            slave_move(now_us);     // lost the master with a switch pending: it has moved
            can_revert_ = can_revert_rate_ = false;   // nowhere better to go back to
        }
    }
    // Peer silent at a faster step: both ends drop to the slowest step on this channel.
    const MacTiming& t = mac_.timing();
    if (!fixed_ && !v1_probe_ && radio_.step() != kSlowestStep &&
        now_us - last_ctrl_us_ > (int64_t)t.slave_sync_timeout_us + (int64_t)t.idle_cadence_us) {
        sw_pending_ = sw_echoed_ = want_rate_ = want_chan_ = can_revert_rate_ = false;
        policy_.on_link_lost_to_slowest(now_us);   // first: it fails a running trial
        apply_step(kSlowestStep, now_us, false);
        rate_fallback_++;
    }
    if (mac_.in_rendezvous()) from_rdv_ = true;
    if (mac_.in_rendezvous() && freq_ != scores_.rendezvous()) {
        // The channel we were on failed: it counts against that channel, and fresh
        // noise data may move the link off the rendezvous channel again.
        scores_.on_interference(freq_, now_us);
        policy_.want_initial_move();
        reset_quality();
        radio_.set_freq(scores_.rendezvous());
        radio_.start_rx();
        freq_ = scores_.rendezvous();
        sw_pending_ = sw_echoed_ = can_revert_ = want_chan_ = want_rate_ = false;
        chan_fallback_++;
    }
}

uint16_t Link::next_survey_other() {
    for (int k = 0; k < ChanScores::kCount; k++) {
        survey_other_ = (survey_other_ + 1) % ChanScores::kCount;
        const uint16_t f = (uint16_t)(ChanScores::kFirst + survey_other_ * ChanScores::kStep);
        if (f != freq_) return f;
    }
    return freq_;
}

// Master: announce slots kSurveyLeadFrames ahead and reserve the gap in the slot's frame.
// Slave: report the last result once. Never while a switch is pending.
void Link::survey_fields(Control& c, int64_t now_us) {
    c.survey_chan = kChanNone;
    c.survey_at = 0;
    c.survey_res_chan = kChanNone;
    if (!c.is_master) {
        c.survey_res_chan = res_chan_;
        c.survey_peak_dbm = res_peak_;
        c.survey_avg_dbm = res_avg_;
        res_chan_ = kChanNone;
        return;
    }
    if (sw_pending_ || !mac_.link_up()) {
        survey_armed_ = false;                         // a switch cancels a pending slot
        return;
    }
    if (!survey_armed_ && survey_on_ && now_us >= next_survey_us_) {
        survey_mhz_ = (survey_rr_++ % 2 == 0) ? freq_ : next_survey_other();
        survey_at_ = (uint16_t)(c.frame + kSurveyLeadFrames);
        survey_armed_ = true;
        next_survey_us_ = now_us + kSurveyEveryUs;
    }
    if (!survey_armed_) return;
    c.survey_chan = (uint8_t)(survey_mhz_ - 2400);
    c.survey_at = survey_at_;
    if (frame_reached(c.frame, survey_at_)) {
        survey_armed_ = false;
        survey_due_ = true;                            // after the slave's reply
        mac_.reserve_gap_us(kSurveyGapUs);
    }
}

// Both ends: leave the link channel for kSurveyUs, sample the noise, come back.
void Link::do_survey(int end, int64_t now_us) {
    survey_due_ = false;
    if (sw_pending_) survey_conflicts_++;
    const uint16_t home = freq_;
    const bool away = survey_mhz_ != home;
    if (away) radio_.set_freq(survey_mhz_);
    radio_.start_rx();
    int peak = -128, sum = 0;
    for (int i = 0; i < kSurveySamples; i++) {
        const int8_t r = radio_.noise_rssi();
        if (r > peak) peak = r;
        sum += r;
        if (!away) rx_q_.on_noise_sample(r);
        if (delay_) delay_(delay_ctx_, kSurveyUs / kSurveySamples);
    }
    if (away) radio_.set_freq(home);
    radio_.start_rx();
    const int avg = (sum + (sum < 0 ? -kSurveySamples / 2 : kSurveySamples / 2)) / kSurveySamples;
    scores_.on_survey(survey_mhz_, end, radio_.step(), (int8_t)peak, (int8_t)avg, now_us);
    if (end == 1) {
        res_chan_ = (uint8_t)(survey_mhz_ - 2400);
        res_peak_ = (int8_t)peak;
        res_avg_ = (int8_t)avg;
    }
    surveys_++;
}

int64_t Link::next_deadline_us() const {
    int64_t d = mac_.next_deadline_us();
    if (v1_probe_ && v1_probe_end_ < d) d = v1_probe_end_;
    if (!fixed_ && !v1_probe_ && !mac_.link_up() && v1_probe_next_ < d) d = v1_probe_next_;
    if (!fixed_ && !v1_probe_ && radio_.step() != kSlowestStep) {
        const MacTiming& t = mac_.timing();
        const int64_t fb = last_ctrl_us_ + (int64_t)t.slave_sync_timeout_us + (int64_t)t.idle_cadence_us + 1;
        if (fb < d) d = fb;
    }
    if (can_revert_rate_ && revert_deadline_ + 1 < d) d = revert_deadline_ + 1;
    return d;
}

void Link::close_peer_burst() {
    if (peer_expected_ == 0) return;
    uint32_t lost = peer_expected_ > peer_got_ ? peer_expected_ - peer_got_ : 0;
    peer_lost_ += lost;
    const int8_t rssi = burst_rssi_n_ ? (int8_t)(burst_rssi_sum_ / (int32_t)burst_rssi_n_) : peer_rssi_;
    rx_q_.on_burst(peer_expected_, peer_got_, burst_crc_strong_, burst_crc_weak_, rssi);
    const uint32_t strong = burst_crc_strong_ < lost ? burst_crc_strong_ : lost;
    my_crc_strong_q8_ = lost ? (uint8_t)(strong * 255 / lost) : 0;
    peer_per_q8_ = (uint8_t)(lost * 255 / peer_expected_);
    peer_expected_ = peer_got_ = 0;
    burst_crc_strong_ = burst_crc_weak_ = 0;
    burst_rssi_sum_ = 0;
    burst_rssi_n_ = 0;
}

void Link::handle_control(const Control& c, const RxPacket& p) {
    close_peer_burst();
    ctrl_rx_++;
    last_ctrl_us_ = p.t_us;
    mac_.on_control(c, p.t_us);
    if (mac_.peer_session_changed()) {
        // The peer restarted: its ARQ state is gone, so ours must start over too.
        // Complete records from it are delivered or counted; everything towards it
        // that it had not acknowledged is sent again from seq 0.
        peer_restart_++;
        policy_.on_peer_restart(p.t_us);                // failed climbs were likely the restart
        confirmed_ = 0;                                 // its channel list may have changed
        scores_.set_allowed(allowed_);
        sdu_drop_restart_ += rx_.restart();
        sdu_drop_restart_ += tx_.rebase(0);
    }
    peer_expected_ = 1 + c.burst_us / mac_.timing().data_pkt_us;
    peer_got_ = 1;
    peer_rssi_ = p.rssi;
    burst_rssi_sum_ += p.rssi;
    burst_rssi_n_++;
    my_per_q8_ = c.per_q8;
    if (mac_.role() == Role::MASTER && !c.is_master) {
        // The slave's report covers our last burst.
        if (awaiting_reply_ && last_sent_) {
            const uint32_t lost = (c.per_q8 * last_sent_ + 127) / 255;
            peer_q_.on_burst(last_sent_, last_sent_ - lost, lost * c.crc_strong_q8 / 255, 0, c.rssi);
        }
        peer_noise_ = c.noise_dbm;
        peer_busy_ = c.busy_q8;
        if (c.survey_res_chan != kChanNone && ChanScores::index((uint16_t)(2400 + c.survey_res_chan)) >= 0)
            scores_.on_survey((uint16_t)(2400 + c.survey_res_chan), 1, radio_.step(), c.survey_peak_dbm,
                              c.survey_avg_dbm, p.t_us);
        awaiting_reply_ = false;
        if (sw_pending_ && c.sw_kind == sw_kind_ && c.sw_arg == sw_arg() && c.sw_at == sw_at_)
            sw_echoed_ = true;
    } else if (mac_.role() == Role::SLAVE && c.is_master) {
        can_revert_ = can_revert_rate_ = false;        // the master is here
        // A channel outside our list counts as no switch: not echoed, so the master stays.
        const bool chan = c.sw_kind == SwKind::CHANNEL && scores_.allowed((uint16_t)(2400 + c.sw_arg));
        if (chan || (c.sw_kind == SwKind::RATE && c.sw_arg < kStepCount)) {
            if (!sw_pending_) sw_sync_losses_ = mac_.sync_losses();
            sw_pending_ = true;
            sw_kind_ = c.sw_kind;
            sw_to_ = chan ? (uint16_t)(2400 + c.sw_arg) : c.sw_arg;
            sw_at_ = c.sw_at;
        } else {
            sw_pending_ = false;
        }
        // A slot in this very frame: survey right after our reply.
        survey_due_ = !sw_pending_ && c.survey_chan != kChanNone && c.survey_at == c.frame &&
                      ChanScores::index((uint16_t)(2400 + c.survey_chan)) >= 0;
        if (survey_due_) survey_mhz_ = (uint16_t)(2400 + c.survey_chan);
    }
    if (arq_held_) {                                   // heard at the new rate/channel
        arq_held_ = false;
        tx_.set_switching(false, p.t_us);
    }
    tx_.on_ack(c.ack_base, c.sack, bursts_);
    tx_.set_peer_heard(true, p.t_us);
    tx_.set_peer_stalled(c.rx_stalled, p.t_us);
    rx_.on_discard_to(c.discard_to);
}

void Link::on_radio_event(int64_t now_us) {
    (void)now_us;
    RxPacket p;
    while (radio_.read_rx(p)) {
        if (!p.crc_ok) {
            // Corrupted at a strong signal points to interference; near sensitivity, to a fade.
            if (peer_expected_) {
                if (p.rssi >= phy_step(radio_.step()).sens_dbm + 6) burst_crc_strong_++;
                else burst_crc_weak_++;
                burst_rssi_sum_ += p.rssi;
                burst_rssi_n_++;
            }
            continue;
        }
        if (pkt_damaged(p.data, p.len)) {             // torn or damaged after the radio CRC: a lost packet
            pkt_crc_fail_++;
            continue;
        }
        switch (pkt_type(p.data, p.len)) {
            case PktType::CONTROL: {
                Control c;
                if (decode_control(p.data, p.len, c)) handle_control(c, p);
                else pkt_unknown_++;
                break;
            }
            case PktType::DATA: {
                DataHdr h;
                const uint8_t* payload;
                if (!decode_data(p.data, p.len, h, &payload)) { pkt_unknown_++; break; }
                data_rx_++;
                peer_got_++;
                burst_rssi_sum_ += p.rssi;
                burst_rssi_n_++;
                rx_.on_data(h, payload);
                mac_.on_data_rx(h.last, p.t_us);
                if (h.last) close_peer_burst();
                break;
            }
            default:
                pkt_unknown_++;
        }
    }
    rx_.pump();
    if (survey_due_ && mac_.role() == Role::MASTER && mac_.master_between_frames())
        do_survey(0, clock_ ? clock_(clock_ctx_) : now_us);
}

void Link::send_burst(const MacAction& planned, int64_t now_us) {
    MacAction a = planned;
    if (a.ctrl.is_master && master_switch_due(a.ctrl.frame, now_us)) a = mac_.retime_burst(now_us);
    static uint8_t pkts[1 + 32][kDataLen];
    const uint8_t* ptrs[1 + 32];
    uint8_t lens[1 + 32];
    const uint32_t burst = bursts_ + 1;
    size_t n = 0;
    const uint16_t maxp = a.max_data_pkts < 32 ? a.max_data_pkts : 32;
    while (n < maxp && tx_.next_packet(now_us, burst, pkts[1 + n])) n++;
    if (n) set_pkt_last(pkts[n], kDataLen);        // last-in-burst flag on the final data packet

    Control c = a.ctrl;
    if (c.is_master && mac_.link_up() && awaiting_reply_)
        peer_q_.on_burst(1, 0, 0, 0, 0);             // the slave's reply never came
    switch_fields(c);
    survey_fields(c, now_us);
    c.burst_us = (uint32_t)(n * mac_.timing().data_pkt_us);
    c.last = n == 0;
    rx_.fill_ack(c.ack_base, c.sack);
    c.discard_to = tx_.discard_to();
    c.rx_stalled = rx_.stalled();
    c.queue_pkts = tx_.queue_pkts(burst + 1);
    c.rssi = peer_rssi_;
    c.per_q8 = peer_per_q8_;
    c.step = (uint8_t)radio_.step();
    c.noise_dbm = rx_last_.noise_dbm;
    c.busy_q8 = rx_last_.busy_q8;
    c.crc_strong_q8 = my_crc_strong_q8_;
    encode_control(c, pkts[0]);
    for (size_t i = 0; i <= n; i++) {
        ptrs[i] = pkts[i];
        lens[i] = i == 0 ? (uint8_t)kCtrlLen : (uint8_t)kDataLen;
    }
    close_peer_burst();
    radio_.tx_burst(ptrs, lens, n + 1);
    bursts_ = burst;
    if (c.is_master) {
        awaiting_reply_ = mac_.link_up();
        last_sent_ = n + 1;
    }
    int64_t done = clock_ ? clock_(clock_ctx_)
                          : now_us + mac_.timing().ctrl_pkt_us + (int64_t)n * mac_.timing().data_pkt_us;
    mac_.on_burst_done(done);
    if (!c.is_master) {
        switch_after_tx(c.frame, done);
        if (survey_due_) do_survey(1, done);
    }
}

void Link::on_tick(int64_t now_us) {
    rx_.pump();
    tx_.set_peer_heard(mac_.link_up() && now_us - last_ctrl_us_ <= (int64_t)mac_.timing().peer_heard_us,
                       now_us);
    mac_.set_my_queue(tx_.queue_pkts(bursts_ + 1));
    MacAction a = mac_.on_tick(now_us);
    if (survey_due_ && mac_.role() == Role::MASTER &&
        (mac_.master_between_frames() || a.kind == MacAction::TX_BURST))
        do_survey(0, now_us);          // the reply never came: survey before the next frame
    v1_probe(now_us);
    channel_housekeeping(now_us);      // after the MAC has applied its timeouts
    if (now_us >= next_eval_) evaluate(now_us);
    if (a.kind == MacAction::TX_BURST) send_burst(a, now_us);
}

void Link::evaluate(int64_t now_us) {
    next_eval_ = now_us + kEvalUs;
    rx_last_ = rx_q_.window();
    DirQuality s = peer_q_.window();
    if (mac_.role() != Role::MASTER) {
        // The slave runs no rate policy; for the screen and stats it reports what it
        // receives itself. Nothing here changes how the link behaves.
        const bool up = mac_.link_up() && rx_last_.rssi_dbm != 0;
        slave_margin_ = up ? LinkPolicy::margin_db(rx_last_, radio_.step()) : 0;
        loss_pm_ = up ? (uint16_t)(rx_last_.loss_q8 * 1000u / 255u) : 0;
        return;
    }
    if (!mac_.link_up()) return;
    s.noise_dbm = peer_noise_;
    s.busy_q8 = peer_busy_;
    PolicyIn in;
    in.to_master = rx_last_;
    in.to_slave = s;
    in.step = radio_.step();
    in.chan_mhz = freq_;
    in.m_noise_raised = rx_last_.noise_dbm != kNoiseUnknown &&
                        scores_.noise_raised(freq_, 0, in.step, rx_last_.noise_dbm, rx_last_.busy_q8);
    in.s_noise_raised = s.noise_dbm != kNoiseUnknown &&
                        scores_.noise_raised(freq_, 1, in.step, s.noise_dbm, s.busy_q8);
    const uint8_t worst = rx_last_.loss_q8 > s.loss_q8 ? rx_last_.loss_q8 : s.loss_q8;
    loss_pm_ = (uint16_t)(worst * 1000u / 255u);
    // The policy changes its state with each decision (trial, fast climb, interference
    // count), so ask only when the decision can be acted on.
    if (sw_pending_ || want_chan_ || want_rate_) return;
    const Decision d = policy_.evaluate(in, now_us);
    if (d.act == Act::CHANNEL) {
        want_chan_ = true;
        want_chan_to_ = d.mhz;
        want_chan_interf_ = d.interference;
    } else if (d.act == Act::RATE_DOWN || d.act == Act::RATE_UP) {
        want_rate_ = true;
        want_rate_to_ = d.step;
    }
}

void Link::fill_stats(Stats& s) const {
    const ArqTxStats& t = tx_.stats();
    const ArqRxStats& r = rx_.stats();
    s.tx_new = t.tx_new;
    s.tx_retx = t.tx_retx;
    s.abandoned = t.abandoned;
    s.link_rejected_len = t.sdu_rejected_len;
    s.rx_seg = r.rx_seg;
    s.rx_dup = r.rx_dup;
    s.rx_out_of_window = r.rx_out_of_window;
    s.sdu_delivered = r.sdu_delivered;
    s.sdu_crc_fail = r.sdu_crc_fail;
    s.resync = r.resync;
    s.peer_restart = peer_restart_;
    s.sdu_drop_restart = sdu_drop_restart_;
    s.sync_loss = mac_.sync_losses();
    s.bursts_tx = bursts_;
    s.ctrl_rx = ctrl_rx_;
    s.data_rx = data_rx_;
    s.pkt_unknown = pkt_unknown_;
    s.pkt_crc_fail = pkt_crc_fail_;
    s.peer_lost_pkts = peer_lost_;
    s.chan_switch = chan_switch_;
    s.chan_fallback = chan_fallback_;
    s.chan_revert = chan_revert_;
    s.sw_refused = sw_refused_;
    s.rate_refused = rate_refused_;
    s.chan_interference = policy_.chan_interference();
    s.chan_survey_better = chan_survey_better_;
    s.rate_down = rate_down_;
    s.rate_up = rate_up_;
    s.rate_up_failed = policy_.rate_up_fails();
    s.rate_revert = rate_revert_;
    s.rate_fallback = rate_fallback_;
}

size_t Link::format_state(char* out, size_t cap) const {
    const MacTiming& tm = mac_.timing();
    const ArqTxStats& ts = tx_.stats();
    const unsigned long long air_tx =
        (unsigned long long)(ts.tx_new + ts.tx_retx) * tm.data_pkt_us +
        (unsigned long long)bursts_ * tm.ctrl_pkt_us;
    const unsigned long long air_rx =
        (unsigned long long)data_rx_ * tm.data_pkt_us + (unsigned long long)ctrl_rx_ * tm.ctrl_pkt_us;
    int n = snprintf(out, cap,
                     "role=%s link=%s link_up=%d down_reason=%s rendezvous=%d rssi=%d peer_per_q8=%u "
                     "my_per_q8=%u per_q8=%u queue_pkts=%u rx_stalled=%d frame=%u chan=%u chan_mhz=%u "
                     "chan_loss_pm=%u airtime_tx_us=%llu airtime_rx_us=%llu acked_bytes=%llu "
                     "delivered_bytes=%llu rate_step=%d rate_kbps=%u margin_db=%d noise_dbm=%d "
                     "peer_noise_dbm=%d busy_pm=%u peer_busy_pm=%u surveys=%lu",
                     mac_.role() == Role::MASTER ? "master" : "slave",
                     mac_.link_up() ? "UP" : "DOWN", mac_.link_up() ? 1 : 0,
                     *mac_.down_reason() ? mac_.down_reason() : "-",
                     mac_.in_rendezvous() ? 1 : 0, peer_rssi_, peer_per_q8_, my_per_q8_, my_per_q8_,
                     tx_.queue_pkts(bursts_ + 1), rx_.stalled() ? 1 : 0, mac_.frame(), freq_, freq_,
                     loss_pm_, air_tx, air_rx, acked_bytes(),
                     (unsigned long long)rx_.stats().bytes_delivered, radio_.step(),
                     (unsigned)(fixed_ && fixed_kbps_ ? fixed_kbps_ : phy_step(radio_.step()).coded_kbps),
                     margin_db(), rx_last_.noise_dbm, peer_noise_,
                     (unsigned)(rx_last_.busy_q8 * 1000u / 255u), (unsigned)(peer_busy_ * 1000u / 255u),
                     (unsigned long)surveys_);
    return n < 0 ? 0 : ((size_t)n < cap ? (size_t)n : cap - 1);
}

uint32_t Link::shutdown() {
    return rx_.restart() + tx_.queued_sdus();
}
