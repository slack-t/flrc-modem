#include "link.h"
#include <cstdio>
#include <cstring>

Link::Link(RadioPort& radio, Role role, uint32_t mac_lo, uint16_t session, SduSink sink, void* ctx,
           MacTiming t)
    : radio_(radio), mac_(role, mac_lo, session, t), rx_(sink, ctx) {}

void Link::close_peer_burst() {
    if (peer_expected_ == 0) return;
    uint32_t lost = peer_expected_ > peer_got_ ? peer_expected_ - peer_got_ : 0;
    peer_lost_ += lost;
    peer_per_q8_ = (uint8_t)(lost * 255 / peer_expected_);
    peer_expected_ = peer_got_ = 0;
}

void Link::handle_control(const Control& c, const RxPacket& p) {
    close_peer_burst();
    ctrl_rx_++;
    mac_.on_control(c, p.t_us);
    if (mac_.peer_session_changed()) {
        // The peer restarted: its ARQ state is gone, so ours must start over too.
        // Data in flight or queued towards it is dropped (counted by peer_restart).
        peer_restart_++;
        rx_.reset();
        tx_.reset(0);
    }
    peer_expected_ = 1 + c.burst_us / mac_.timing().data_pkt_us;
    peer_got_ = 1;
    peer_rssi_ = p.rssi;
    my_per_q8_ = c.per_q8;
    tx_.on_ack(c.ack_base, c.sack, bursts_);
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
    c.burst_us = (uint16_t)(n * mac_.timing().data_pkt_us);
    c.last = n == 0;
    rx_.fill_ack(c.ack_base, c.sack);
    c.discard_to = tx_.discard_to();
    c.rx_stalled = rx_.stalled();
    c.queue_pkts = tx_.queue_pkts();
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
    int64_t done = clock_ ? clock_(clock_ctx_)
                          : now_us + mac_.timing().ctrl_pkt_us + (int64_t)n * mac_.timing().data_pkt_us;
    mac_.on_burst_done(done);
}

void Link::on_tick(int64_t now_us) {
    rx_.pump();
    mac_.set_my_queue(tx_.queue_pkts());
    MacAction a = mac_.on_tick(now_us);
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
    s.sync_loss = mac_.sync_losses();
    s.bursts_tx = bursts_;
    s.ctrl_rx = ctrl_rx_;
    s.data_rx = data_rx_;
    s.pkt_unknown = pkt_unknown_;
    s.peer_lost_pkts = peer_lost_;
}

size_t Link::format_state(char* out, size_t cap) const {
    int n = snprintf(out, cap,
                     "role=%s link=%s down_reason=%s rendezvous=%d rssi=%d peer_per_q8=%u "
                     "my_per_q8=%u queue_pkts=%u rx_stalled=%d frame=%u",
                     mac_.role() == Role::MASTER ? "master" : "slave",
                     mac_.link_up() ? "UP" : "DOWN", *mac_.down_reason() ? mac_.down_reason() : "-",
                     mac_.in_rendezvous() ? 1 : 0, peer_rssi_, peer_per_q8_, my_per_q8_,
                     tx_.queue_pkts(), rx_.stalled() ? 1 : 0, mac_.frame());
    return n < 0 ? 0 : ((size_t)n < cap ? (size_t)n : cap - 1);
}
