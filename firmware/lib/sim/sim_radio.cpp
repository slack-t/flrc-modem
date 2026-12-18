#include "sim_radio.h"
#include <cstring>
#include <cmath>
#include "phy_step.h"
#include "wire.h"

size_t SimRadio::tx_burst(const uint8_t* const* pkts, const uint8_t* lens, size_t n) {
    SimRadio& peer = air_.radios_[1 - idx_];
    int32_t announced = -1;   // burst_us from this burst's control packet
    int32_t actual = 0;
    bursts_++;
    for (size_t i = 0; i < n; i++) {
        const bool ctrl = lens[i] == kCtrlLen;
        Control c;
        if (ctrl && decode_control(pkts[i], lens[i], c)) announced = c.burst_us;
        else if (announced >= 0) actual += (int32_t)phy_step(step_).data_pkt_us;
        air_.now_ += ctrl ? phy_step(step_).ctrl_pkt_us : phy_step(step_).data_pkt_us;   // this step's airtime
        RxPacket p{};
        p.len = lens[i];
        memcpy(p.data, pkts[i], lens[i]);
        bool ok = air_.ch_[idx_].pass(p.data, p.len) && peer.freq_ == freq_ && peer.step_ == step_;
        // A bad frequency corrupts packets (interference): they arrive as CRC failures.
        const bool bad = ok && freq_ == air_.bad_freq_ && air_.uni() < air_.bad_loss_;
        if (ok && step_ == air_.dead_step_[idx_]) ok = false;
        if (ok && !ctrl && air_.drop_data_[idx_] > 0) {
            air_.drop_data_[idx_]--;
            ok = false;
        }
        if (ok && ctrl && air_.drop_ctrl_[idx_] > 0) {
            air_.drop_ctrl_[idx_]--;
            ok = false;
        }
        const double sig = air_.signal_dbm(idx_);
        if (ok) {
            // Margin to the receiver's sensitivity: ~1 % loss at +2.6 dB, 50 % at −0.5 dB.
            const double m = sig - phy_step(peer.step_).sens_dbm;
            if (air_.uni() < 1.0 / (1.0 + std::exp(1.5 * (m + 0.5)))) ok = false;
        }
        if (!ok) continue;
        int8_t level;
        const bool hit = bad || (air_.interference(1 - idx_, freq_, level) &&
                                 sig < level + kCaptureDb);
        p.crc_ok = !hit;
        if (hit) p.len = 0;
        p.rssi = (int8_t)std::lround(sig);
        p.t_us = air_.now_ + air_.prop_us_;
        peer.inbox_.push_back(p);
    }
    if (announced >= 0) {
        uint32_t d = (uint32_t)(announced > actual ? announced - actual : actual - announced);
        if (d > mismatch_) mismatch_ = d;
    }
    return n;
}

bool SimRadio::read_rx(RxPacket& out) {
    if (inbox_.empty() || inbox_.front().t_us > air_.now_) return false;
    out = inbox_.front();
    inbox_.pop_front();
    return true;
}

int8_t SimRadio::noise_rssi() {
    for (auto& n : air_.noise_) if (n.mhz == freq_) return n.rssi;
    int8_t level;
    if (air_.interference(idx_, freq_, level)) return level;
    // Quiet channel: below sensitivity − required SNR, so a clean link is sensitivity-limited.
    return (int8_t)(kQuietNoiseDbm + phy_step(step_).noise_off_db);
}

bool SimAir::interference(int at, uint16_t mhz, int8_t& level) {
    for (auto& i : interferers_) {
        if (i.mhz != mhz || (i.at >= 0 && i.at != at)) continue;
        if (uni() < i.duty) { level = i.level; return true; }
    }
    return false;
}
