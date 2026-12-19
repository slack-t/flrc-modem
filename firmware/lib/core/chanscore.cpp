#include "chanscore.h"
#include <cmath>

namespace {
constexpr float kAlpha = 0.25f;
constexpr float kHalfLifeUs = 300e6f;
constexpr float kInterferenceDb = 10;
constexpr float kBusyDb = 10;
constexpr float kMoveGainDb = 3;
constexpr float kTieDb = 0.5f;
constexpr int kRaisedDb = 6;
constexpr float kRaisedBusy = 0.2f;
constexpr float kUnknown = 0;          // neither end measured: never chosen

void ewma(float& v, float x, uint32_t n) { v = n == 0 ? x : v + kAlpha * (x - v); }
}  // namespace

ChanScores::ChanScores(uint16_t rdv_mhz) : rdv_(rdv_mhz) {
    for (int i = 0; i < kCount; i++) {
        penalty_[i] = 0;
        penalty_at_[i] = 0;
        last_us_[i] = INT64_MIN;
    }
}

int ChanScores::index(uint16_t mhz) {
    if (mhz < kFirst || mhz > kLast || (mhz - kFirst) % kStep) return -1;
    return (mhz - kFirst) / kStep;
}

void ChanScores::seed_boot(uint16_t mhz, int8_t peak_dbm) {
    int i = index(mhz);
    if (i < 0) return;
    Hist& h = h_[i][0][0];          // a fresh scan replaces what it measured before
    h.avg = h.peak = peak_dbm;
    if (h.n == 0) h.n = 1;
}

void ChanScores::on_survey(uint16_t mhz, int end, int step, int8_t peak, int8_t avg, int64_t now) {
    int i = index(mhz);
    if (i < 0 || end < 0 || end > 1 || step < 0 || step >= kStepCount) return;
    Hist& h = h_[i][end][step];
    ewma(h.avg, avg, h.n);
    ewma(h.peak, peak, h.n);
    ewma(h.busy, peak > avg + kRaisedDb ? 1.0f : 0.0f, h.n);
    h.n++;
    last_us_[i] = now;
}

void ChanScores::on_interference(uint16_t mhz, int64_t now) {
    int i = index(mhz);
    if (i < 0) return;
    const float decayed = penalty_[i] * std::exp2(-(float)(now - penalty_at_[i]) / kHalfLifeUs);
    penalty_[i] = decayed + kInterferenceDb;
    penalty_at_[i] = now;
}

bool ChanScores::noise_raised(uint16_t mhz, int end, int step, int8_t noise_dbm,
                              uint8_t busy_q8) const {
    int i = index(mhz);
    if (i < 0 || end < 0 || end > 1 || step < 0 || step >= kStepCount) return false;
    const Hist& h = h_[i][end][step];
    if (h.n < 3) return false;
    return noise_dbm > h.avg + kRaisedDb || busy_q8 / 255.0f > h.busy + kRaisedBusy;
}

bool ChanScores::end_known(int i, int end) const {
    for (int s = 0; s < kStepCount; s++) if (h_[i][end][s].n) return true;
    return false;
}

// Count-weighted mean over steps, each converted to `step`, plus the busy term.
float ChanScores::end_value(int i, int end, int step) const {
    float sum = 0, w = 0;
    for (int s = 0; s < kStepCount; s++) {
        const Hist& h = h_[i][end][s];
        if (!h.n) continue;
        const float conv = (float)(phy_step(step).noise_off_db - phy_step(s).noise_off_db);
        sum += (h.avg + conv + kBusyDb * h.busy) * (float)h.n;
        w += (float)h.n;
    }
    return sum / w;
}

float ChanScores::score(uint16_t mhz, int step, int64_t now) const {
    int i = index(mhz);
    if (i < 0) return 1e9f;
    const bool k0 = end_known(i, 0), k1 = end_known(i, 1);
    float v;
    if (k0 && k1) v = std::fmax(end_value(i, 0, step), end_value(i, 1, step));
    else if (k0) v = end_value(i, 0, step);
    else if (k1) v = end_value(i, 1, step);
    else v = kUnknown;
    return v + penalty_[i] * std::exp2(-(float)(now - penalty_at_[i]) / kHalfLifeUs);
}

int ChanScores::best(int step, int64_t now, uint16_t exclude_mhz, uint16_t& out_mhz) const {
    const int ex = index(exclude_mhz);
    const float ref = score(exclude_mhz, step, now);
    int bi = -1;
    float bs = 0;
    for (int i = 0; i < kCount; i++) {
        const uint16_t mhz = (uint16_t)(kFirst + i * kStep);
        if (i == ex || !allowed(mhz)) continue;
        const float s = score(mhz, step, now);
        if (bi < 0 || s < bs - kTieDb) { bi = i; bs = s; continue; }
        if (std::fabs(s - bs) <= kTieDb && ex >= 0) {
            int di = i > ex ? i - ex : ex - i, db = bi > ex ? bi - ex : ex - bi;
            if (di > db) { bi = i; bs = s < bs ? s : bs; }
        }
    }
    if (bi < 0 || bs > ref - kMoveGainDb) return 0;
    out_mhz = (uint16_t)(kFirst + bi * kStep);
    return 1;
}

bool ChanScores::end_noise(uint16_t mhz, int end, int step, float& avg, float& peak) const {
    int i = index(mhz);
    if (i < 0 || end < 0 || end > 1 || !end_known(i, end)) return false;
    float sa = 0, sp = 0, w = 0;
    for (int s = 0; s < kStepCount; s++) {
        const Hist& h = h_[i][end][s];
        if (!h.n) continue;
        const float conv = (float)(phy_step(step).noise_off_db - phy_step(s).noise_off_db);
        sa += (h.avg + conv) * (float)h.n;
        sp += (h.peak + conv) * (float)h.n;
        w += (float)h.n;
    }
    avg = sa / w;
    peak = sp / w;
    return true;
}

int64_t ChanScores::last_sample_us(uint16_t mhz) const {
    int i = index(mhz);
    return i < 0 ? INT64_MIN : last_us_[i];
}

bool ChanScores::display_noise(uint16_t mhz, int step, int8_t& out) const {
    float a[2], peak;
    const bool m = end_noise(mhz, 0, step, a[0], peak);
    const bool s = end_noise(mhz, 1, step, a[1], peak);
    if (!m && !s) return false;
    const float v = m && s ? (a[0] > a[1] ? a[0] : a[1]) : m ? a[0] : a[1];
    const long r = lroundf(v);
    out = (int8_t)(r < -127 ? -127 : r > 0 ? 0 : r);
    return true;
}
