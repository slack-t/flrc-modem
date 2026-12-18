#include "quality.h"
#include <algorithm>
#include <cmath>

namespace {
constexpr float kFloorAlpha = 0.25f;
constexpr int kBusyAboveDb = 6;
uint8_t q8(uint32_t num, uint32_t den) { return den ? (uint8_t)(num * 255u / den) : 0; }
}  // namespace

void QualityMeter::on_burst(uint32_t expected, uint32_t ok, uint32_t crc_fail_strong,
                            uint32_t crc_fail_weak, int8_t rssi_dbm) {
    if (ok > expected) ok = expected;
    expected_ += expected;
    ok_ += ok;
    strong_ += crc_fail_strong;
    if (ok + crc_fail_strong + crc_fail_weak > 0) {
        rssi_sum_ += rssi_dbm;
        rssi_n_++;
    }
}

void QualityMeter::on_noise_sample(int8_t dbm) {
    if (n_samples_ < kMaxSamples) samples_[n_samples_++] = dbm;
}

DirQuality QualityMeter::window() {
    DirQuality d;
    if (rssi_n_) rssi_ = (int8_t)std::lround((float)rssi_sum_ / (float)rssi_n_);
    d.rssi_dbm = rssi_;
    d.pkts = expected_;
    const uint32_t lost = expected_ - ok_;
    d.loss_q8 = q8(lost, expected_);
    d.crc_strong_q8 = q8(strong_ < lost ? strong_ : lost, lost);
    if (n_samples_) {
        // Floor: the lower quartile of this window's samples, smoothed across windows.
        int8_t sorted[kMaxSamples];
        std::copy(samples_, samples_ + n_samples_, sorted);
        std::sort(sorted, sorted + n_samples_);
        const float quartile = sorted[n_samples_ / 4];
        floor_ = have_floor_ ? floor_ + kFloorAlpha * (quartile - floor_) : quartile;
        have_floor_ = true;
        uint32_t busy = 0;
        for (int i = 0; i < n_samples_; i++)
            if (samples_[i] > floor_ + kBusyAboveDb) busy++;
        d.busy_q8 = q8(busy, (uint32_t)n_samples_);
    }
    d.noise_dbm = have_floor_ ? (int8_t)std::lround(floor_) : kNoiseUnknown;
    expected_ = ok_ = strong_ = 0;
    rssi_sum_ = 0;
    rssi_n_ = 0;
    n_samples_ = 0;
    return d;
}

void QualityMeter::reset() {
    expected_ = ok_ = strong_ = 0;
    rssi_sum_ = 0;
    rssi_n_ = 0;
    n_samples_ = 0;
    have_floor_ = false;
}
