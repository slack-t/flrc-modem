#include "chanmgr.h"

namespace {
constexpr int64_t kBanUs = 10LL * 60 * 1000000;
constexpr uint32_t kMinPkts = 200;
constexpr float kLossLimit = 0.05f;
constexpr float kAlphaPerPkt = 0.01f;    // EWMA weight of one packet
constexpr int kInitialMarginDb = 3;      // move off the rendezvous only for a clear gain
constexpr int8_t kUnknown = -100;
}  // namespace

ChanMgr::ChanMgr(uint16_t rdv_mhz) : rdv_(rdv_mhz), cur_(rdv_mhz) {
    for (int i = 0; i < kCount; i++) {
        noise_[i] = kUnknown;
        banned_until_[i] = 0;
    }
}

int ChanMgr::index(uint16_t mhz) {
    if (mhz < kFirst || mhz > kLast || (mhz - kFirst) % kStep) return -1;
    return (mhz - kFirst) / kStep;
}

void ChanMgr::seed_noise(uint16_t mhz, int8_t rssi) {
    int i = index(mhz);
    if (i < 0) return;
    noise_[i] = rssi;
    have_noise_ = initial_ = true;
}

void ChanMgr::on_burst_result(uint32_t sent, uint32_t lost) {
    if (sent == 0) return;
    if (lost > sent) lost = sent;
    float w = sent * kAlphaPerPkt;
    if (w > 1) w = 1;
    loss_ += w * ((float)lost / sent - loss_);
    pkts_ += sent;
}

bool ChanMgr::banned(int i, int64_t now_us) const {
    return now_us < banned_until_[i] && (uint16_t)(kFirst + i * kStep) != rdv_;
}

int ChanMgr::best(int64_t now_us, bool exclude_current) const {
    const int ci = index(cur_);
    int bi = -1;
    for (int i = 0; i < kCount; i++) {
        if (banned(i, now_us) || (exclude_current && i == ci)) continue;
        if (bi < 0) { bi = i; continue; }
        if (noise_[i] < noise_[bi]) { bi = i; continue; }
        // Equal noise: prefer distance from the current channel (Wi-Fi is 20 MHz wide).
        int di = i > ci ? i - ci : ci - i, db = bi > ci ? bi - ci : ci - bi;
        if (noise_[i] == noise_[bi] && di > db) bi = i;
    }
    return bi;
}

void ChanMgr::ban(uint16_t mhz, int64_t now_us) {
    int i = index(mhz);
    if (i >= 0 && mhz != rdv_) banned_until_[i] = now_us + kBanUs;
}

bool ChanMgr::want_switch(int64_t now_us, uint16_t& to_mhz) {
    if (pkts_ >= kMinPkts && loss_ > kLossLimit) {
        ban(cur_, now_us);
        int b = best(now_us, true);
        if (b < 0) return false;
        to_mhz = (uint16_t)(kFirst + b * kStep);
        return true;
    }
    if (initial_) {
        int b = best(now_us, false);
        int ci = index(cur_);
        if (b < 0 || b == ci) return false;
        if (ci >= 0 && noise_[b] > noise_[ci] - kInitialMarginDb) return false;
        to_mhz = (uint16_t)(kFirst + b * kStep);
        return true;
    }
    return false;
}

void ChanMgr::reset_quality() {
    loss_ = 0;
    pkts_ = 0;
}

void ChanMgr::on_switched(uint16_t mhz, int64_t now_us) {
    (void)now_us;
    cur_ = mhz;
    initial_ = false;
    reset_quality();
}

void ChanMgr::on_link_lost(int64_t now_us) {
    if (cur_ != rdv_) ban(cur_, now_us);
    cur_ = rdv_;
    initial_ = have_noise_;
    reset_quality();
}
