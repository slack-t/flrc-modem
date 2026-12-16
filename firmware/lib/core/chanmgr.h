#pragma once
#include <cstdint>

// Channel choice for the master. Pure logic; time is passed in.
// Channels 2402..2480 MHz in 2 MHz steps. The link starts on the rendezvous channel,
// moves to the quietest one from the startup noise scan, and moves again when the
// smoothed packet loss passes 5 % over at least 200 packets. A channel left for being
// bad (or on which the link died) is banned for 10 minutes; the rendezvous never is.
class ChanMgr {
public:
    static constexpr uint16_t kFirst = 2402, kLast = 2480, kStep = 2;
    static constexpr int kCount = (kLast - kFirst) / kStep + 1;

    explicit ChanMgr(uint16_t rdv_mhz);
    void seed_noise(uint16_t mhz, int8_t rssi);
    void on_burst_result(uint32_t sent, uint32_t lost);
    // True when the link should move; `to_mhz` is where. Bans the current channel when
    // the reason is loss.
    bool want_switch(int64_t now_us, uint16_t& to_mhz);
    void on_switched(uint16_t mhz, int64_t now_us);
    // Both sides fell back to the rendezvous channel: the channel we were on failed.
    void on_link_lost(int64_t now_us);
    uint16_t current() const { return cur_; }
    uint16_t rendezvous() const { return rdv_; }
    // Smoothed loss of the current channel, per mille.
    uint16_t loss_permille() const { return (uint16_t)(loss_ * 1000.0f + 0.5f); }

private:
    static int index(uint16_t mhz);
    bool banned(int i, int64_t now_us) const;
    int best(int64_t now_us, bool exclude_current) const;
    void ban(uint16_t mhz, int64_t now_us);
    void reset_quality();

    uint16_t rdv_, cur_;
    int8_t noise_[kCount];
    int64_t banned_until_[kCount];
    bool have_noise_ = false;
    bool initial_ = false;           // a scan result has not been acted on yet
    float loss_ = 0;
    uint32_t pkts_ = 0;
};
