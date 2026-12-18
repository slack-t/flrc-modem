#include "link.h"
#include <cstdio>
#include <cstring>

namespace {
constexpr uint16_t kAnnounceFrames = 4;   // switch at least 3 frames after the announcement
bool frame_reached(uint16_t frame, uint16_t at) { return (int16_t)(frame - at) >= 0; }
}  // namespace

Link::Link(RadioPort& radio, Role role, uint32_t mac_lo, uint16_t session, SduSink sink, void* ctx,
           MacTiming t, uint16_t rdv_mhz)
    : radio_(radio), mac_(role, mac_lo, session, t), rx_(sink, ctx), chan_(rdv_mhz), freq_(rdv_mhz) {}

void Link::tune(uint16_t mhz, int64_t now_us) {
    radio_.set_freq(mhz);
    radio_.start_rx();
    freq_ = mhz;
    chan_.on_switched(mhz, now_us);
    sw_pending_ = sw_echoed_ = false;
}

// Master: announce, repeat and execute a switch. Slave: echo what it was told.
void Link::channel_plan(Control& c, int64_t now_us) {
    c.sw_kind = SwKind::NONE;
    if (!c.is_master) {
        if (sw_pending_) {
            c.sw_kind = SwKind::CHANNEL;
            c.sw_arg = (uint8_t)(sw_to_ - 2400);
            c.sw_at = sw_at_;
        }
        return;
    }
    if (sw_pending_ && frame_reached(c.frame, sw_at_)) {
        if (sw_echoed_) {
            tune(sw_to_, now_us);          // this burst goes out on the new channel
            chan_switch_++;
            return;
        }
        sw_at_ = (uint16_t)(c.frame + kAnnounceFrames);   // not confirmed yet: postpone
    }
    if (!sw_pending_ && mac_.link_up() && chan_.want_switch(now_us, sw_to_)) {
        sw_pending_ = true;
        sw_echoed_ = false;
        sw_at_ = (uint16_t)(c.frame + kAnnounceFrames);
    }
    if (sw_pending_) {
        c.sw_kind = SwKind::CHANNEL;
        c.sw_arg = (uint8_t)(sw_to_ - 2400);
        c.sw_at = sw_at_;
    }
}

// Slave: move, remembering where we came from in case the master stayed behind.
void Link::slave_move(int64_t now_us) {
    prev_freq_ = freq_;
    tune(sw_to_, now_us);
    chan_switch_++;
    can_revert_ = true;
    revert_sync_losses_ = mac_.sync_losses();
}

// Slave: move right after answering the last frame before the switch.
void Link::channel_after_tx(uint16_t frame, int64_t now_us) {
    if (mac_.role() != Role::SLAVE || !sw_pending_) return;
    if (frame_reached((uint16_t)(frame + 1), sw_at_)) slave_move(now_us);
}

void Link::channel_housekeeping(int64_t now_us) {
    const bool up = mac_.link_up();
    if (was_up_ && !up) sw_pending_ = sw_echoed_ = awaiting_reply_ = false;
    was_up_ = up;
    if (mac_.role() == Role::SLAVE) {
        if (can_revert_ && mac_.sync_losses() != revert_sync_losses_) {
            // Moved, but the master never showed up here: it did not get our echo and
            // stayed. Go back before the ARQ gives up on anything.
            can_revert_ = false;
            radio_.set_freq(prev_freq_);
            radio_.start_rx();
            freq_ = prev_freq_;
            chan_.on_switched(prev_freq_, now_us);
            chan_revert_++;
        } else if (sw_pending_ && mac_.sync_losses() != sw_sync_losses_) {
            slave_move(now_us);     // lost the master with a switch pending: it has moved
            can_revert_ = false;    // nowhere better to go back to
        }
    }
    if (mac_.in_rendezvous() && freq_ != chan_.rendezvous()) {
        chan_.on_link_lost(now_us);
        radio_.set_freq(chan_.rendezvous());
        radio_.start_rx();
        freq_ = chan_.rendezvous();
        sw_pending_ = sw_echoed_ = can_revert_ = false;
        chan_fallback_++;
    }
}

void Link::close_peer_burst() {
    if (peer_expected_ == 0) return;
    uint32_t lost = peer_expected_ > peer_got_ ? peer_expected_ - peer_got_ : 0;
    peer_lost_ += lost;
    if (mac_.role() == Role::MASTER && mac_.link_up()) chan_.on_burst_result(peer_expected_, lost);
    peer_per_q8_ = (uint8_t)(lost * 255 / peer_expected_);
    peer_expected_ = peer_got_ = 0;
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
        sdu_drop_restart_ += rx_.restart();
        sdu_drop_restart_ += tx_.rebase(0);
    }
    peer_expected_ = 1 + c.burst_us / mac_.timing().data_pkt_us;
    peer_got_ = 1;
    peer_rssi_ = p.rssi;
    my_per_q8_ = c.per_q8;
    if (mac_.role() == Role::MASTER && !c.is_master) {
        // The slave's report covers our last burst.
        if (awaiting_reply_ && last_sent_)
            chan_.on_burst_result(last_sent_, (c.per_q8 * last_sent_ + 127) / 255);
        awaiting_reply_ = false;
        if (sw_pending_ && c.sw_kind == SwKind::CHANNEL && c.sw_arg == (uint8_t)(sw_to_ - 2400) &&
            c.sw_at == sw_at_)
            sw_echoed_ = true;
    } else if (mac_.role() == Role::SLAVE && c.is_master) {
        can_revert_ = false;                           // the master is here
        if (c.sw_kind == SwKind::CHANNEL) {
            if (!sw_pending_) sw_sync_losses_ = mac_.sync_losses();
            sw_pending_ = true;
            sw_to_ = (uint16_t)(2400 + c.sw_arg);
            sw_at_ = c.sw_at;
        } else {
            sw_pending_ = false;
        }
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
        if (!p.crc_ok) continue;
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
}

void Link::send_burst(const MacAction& a, int64_t now_us) {
    static uint8_t pkts[1 + 32][kDataLen];
    const uint8_t* ptrs[1 + 32];
    uint8_t lens[1 + 32];
    const uint32_t burst = bursts_ + 1;
    size_t n = 0;
    const uint16_t maxp = a.max_data_pkts < 32 ? a.max_data_pkts : 32;
    while (n < maxp && tx_.next_packet(now_us, burst, pkts[1 + n])) n++;
    if (n) pkts[n][0] |= 0x20;                     // last-in-burst flag on the final data packet

    Control c = a.ctrl;
    if (c.is_master && mac_.link_up() && awaiting_reply_)
        chan_.on_burst_result(1, 1);               // the slave's reply never came
    channel_plan(c, now_us);
    c.burst_us = (uint32_t)(n * mac_.timing().data_pkt_us);
    c.last = n == 0;
    rx_.fill_ack(c.ack_base, c.sack);
    c.discard_to = tx_.discard_to();
    c.rx_stalled = rx_.stalled();
    c.queue_pkts = tx_.queue_pkts(burst + 1);
    c.rssi = peer_rssi_;
    c.per_q8 = peer_per_q8_;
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
    if (!c.is_master) channel_after_tx(c.frame, done);
}

void Link::on_tick(int64_t now_us) {
    rx_.pump();
    tx_.set_peer_heard(mac_.link_up() && now_us - last_ctrl_us_ <= kPeerHeardUs, now_us);
    mac_.set_my_queue(tx_.queue_pkts(bursts_ + 1));
    MacAction a = mac_.on_tick(now_us);
    channel_housekeeping(now_us);      // after the MAC has applied its timeouts
    if (a.kind == MacAction::TX_BURST) send_burst(a, now_us);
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
    s.peer_lost_pkts = peer_lost_;
    s.chan_switch = chan_switch_;
    s.chan_fallback = chan_fallback_;
    s.chan_revert = chan_revert_;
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
                     "delivered_bytes=%llu",
                     mac_.role() == Role::MASTER ? "master" : "slave",
                     mac_.link_up() ? "UP" : "DOWN", mac_.link_up() ? 1 : 0,
                     *mac_.down_reason() ? mac_.down_reason() : "-",
                     mac_.in_rendezvous() ? 1 : 0, peer_rssi_, peer_per_q8_, my_per_q8_, my_per_q8_,
                     tx_.queue_pkts(bursts_ + 1), rx_.stalled() ? 1 : 0, mac_.frame(), freq_, freq_,
                     chan_.loss_permille(), air_tx, air_rx, acked_bytes(),
                     (unsigned long long)rx_.stats().bytes_delivered);
    return n < 0 ? 0 : ((size_t)n < cap ? (size_t)n : cap - 1);
}

uint32_t Link::shutdown() {
    return rx_.restart() + tx_.queued_sdus();
}
