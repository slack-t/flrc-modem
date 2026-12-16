#include "sim_radio.h"
#include <cstring>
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
        else if (announced >= 0) actual += (int32_t)air_.t_.data_pkt_us;
        air_.now_ += ctrl ? air_.t_.ctrl_pkt_us : air_.t_.data_pkt_us;
        RxPacket p{};
        p.len = lens[i];
        memcpy(p.data, pkts[i], lens[i]);
        bool ok = air_.ch_[idx_].pass(p.data, p.len) && peer.freq_ == freq_;
        if (ok && freq_ == air_.bad_freq_ &&
            std::uniform_real_distribution<double>(0, 1)(air_.rng_) < air_.bad_loss_)
            ok = false;
        if (ok && !ctrl && air_.drop_data_[idx_] > 0) {
            air_.drop_data_[idx_]--;
            ok = false;
        }
        if (!ok) continue;
        p.crc_ok = true;
        p.rssi = -70;
        p.t_us = air_.now_;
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
    return -100;
}
