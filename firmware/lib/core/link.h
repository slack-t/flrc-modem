#pragma once
#include <cstddef>
#include <cstdint>
#include "arq_rx.h"
#include "arq_tx.h"
#include "chanscore.h"
#include "mac.h"
#include "policy.h"
#include "quality.h"
#include "radio_port.h"
#include "stats.h"

// Glue between the radio, the TDD MAC and the ARQ. Portable: the firmware's link
// task and the host simulation drive it the same way.
class Link {
public:
    using Clock = int64_t (*)(void* ctx);
    using Delay = void (*)(void* ctx, uint32_t us);   // busy-wait inside a survey slot
    // Survey slots: every kSurveyEveryUs, alternating the current channel and the next
    // other one; kSurveySamples noise readings over kSurveyUs at both ends.
    static constexpr int64_t kSurveyEveryUs = 500000;
    static constexpr uint32_t kSurveyUs = 3000;
    static constexpr int kSurveySamples = 12;

    // The radio must already be on `rdv_mhz` (the rendezvous channel). The link starts
    // at the slowest rate step; `prop_us` is the one-way propagation delay.
    Link(RadioPort& radio, Role role, uint32_t mac_lo, uint16_t session, SduSink sink, void* ctx,
         uint32_t prop_us = 0, uint16_t rdv_mhz = 2460);
    // Manual mode, configured the same on both boards: one fixed step with this timing,
    // used for rendezvous too; no automatic rate changes.
    // `kbps`: the coded rate to report (0 = the step's own).
    void set_fixed_step(int step, const MacTiming& t, uint16_t kbps = 0);
    // Pins a step (-1 = automatic). Acted on only while this board is master; the
    // link still finds its peer at the slowest step and then switches to the pin.
    void set_rate_pin(int step) { if (!fixed_) policy_.set_pin(step); }
    int step() const { return radio_.step(); }
    bool switch_pending() const { return sw_pending_; }
    uint32_t rate_downs() const { return rate_down_; }
    uint32_t rate_ups() const { return rate_up_; }
    uint32_t rate_up_fails() const { return policy_.rate_up_fails(); }
    uint32_t rate_reverts() const { return rate_revert_; }
    uint32_t rate_fallbacks() const { return rate_fallback_; }
    // The clock is read after each (blocking) burst to timestamp its end.
    void set_clock(Clock c, void* ctx) { clock_ = c; clock_ctx_ = ctx; }
    void set_delay(Delay d, void* ctx) { delay_ = d; delay_ctx_ = ctx; }
    // Channels this board may use (bit i = 2402 + 2i MHz). The master only picks these;
    // the slave refuses a switch elsewhere. Call right after construction.
    void set_allowed(uint64_t mask) { allowed_ = mask; scores_.set_allowed(mask); }
    // Master: an unechoed switch is given up after this many postponements.
    static constexpr int kSwGiveUp = 8;
    void set_survey_enabled(bool on) { survey_on_ = on; }   // test hook
    uint32_t survey_count() const { return surveys_; }
    uint32_t survey_conflicts() const { return survey_conflicts_; }   // surveys run with a switch pending
    bool survey_armed() const { return survey_armed_; }
    const ChanScores& scores() const { return scores_; }
    // Master: the rate policy's margin (worst direction). Slave: its own receive direction.
    int margin_db() const { return mac_.role() == Role::MASTER ? policy_.last_margin_db() : slave_margin_; }
    uint16_t loss_pm() const { return loss_pm_; }
    bool submit_sdu(const uint8_t* d, uint16_t n) { return tx_.push_sdu(d, n); }
    size_t tx_free_bytes() const { return tx_.free_bytes(); }
    void on_radio_event(int64_t now_us);   // drains read_rx
    void on_tick(int64_t now_us);
    int64_t next_deadline_us() const;   // the MAC's, or a rate fall-back / revert timer
    // Before the Link is destroyed: delivers complete received records the sink
    // takes and returns the SDUs that will be lost (the rest, plus everything queued).
    // Send-stream bytes the peer acknowledged / SDU bytes handed to the sink.
    unsigned long long acked_bytes() const {
        return (unsigned long long)tx_.stats().seg_acked * kDataPayload;
    }
    unsigned long long delivered_bytes() const { return rx_.stats().bytes_delivered; }
    uint32_t shutdown();
    void fill_stats(Stats& s) const;
    // Non-counter state as "key=value ..." for STATS replies.
    size_t format_state(char* out, size_t cap) const;
    const Mac& mac() const { return mac_; }
    // Startup noise scan result (the caller tunes the radio and measures).
    void seed_noise(uint16_t mhz, int8_t rssi) {
        scores_.seed_boot(mhz, rssi);
        policy_.want_initial_move();
    }
    uint16_t current_freq() const { return freq_; }
    int8_t peer_rssi() const { return peer_rssi_; }
    uint32_t chan_switches() const { return chan_switch_; }
    uint32_t chan_fallbacks() const { return chan_fallback_; }
    uint32_t chan_reverts() const { return chan_revert_; }

private:
    void handle_control(const Control& c, const RxPacket& p);
    void close_peer_burst();
    void send_burst(const MacAction& a, int64_t now_us);
    void tune(uint16_t mhz, int64_t now_us);
    MacTiming timing_of(int step) const;
    void apply_step(int step, int64_t now_us, bool trial);
    void hold_arq(int64_t now_us);                  // until the peer is heard after a switch
    uint8_t sw_arg() const;
    bool master_switch_due(uint16_t frame, int64_t now_us);   // true: the burst must be re-timed
    void switch_fields(Control& c);
    void switch_after_tx(uint16_t frame, int64_t now_us);
    void survey_fields(Control& c, int64_t now_us);
    uint16_t next_survey_other();
    void do_survey(int end, int64_t now_us);
    void slave_move(int64_t now_us);
    void channel_housekeeping(int64_t now_us);
    // Unlinked: listen at step 0 for kV1ProbeUs every kV1ProbeEveryUs, so a v1 board
    // (1.3 Mbaud only) shows up in pkt_unknown instead of failing silently.
    void v1_probe(int64_t now_us);
    static constexpr int64_t kV1ProbeEveryUs = 5000000, kV1ProbeUs = 70000;
    void evaluate(int64_t now_us);          // every kEvalUs: quality windows and the policy
    void reset_quality();

    RadioPort& radio_;
    Mac mac_;
    ArqTx tx_;
    ArqRx rx_;
    Clock clock_ = nullptr;
    void* clock_ctx_ = nullptr;
    Delay delay_ = nullptr;
    void* delay_ctx_ = nullptr;
    // Survey slots.
    bool survey_on_ = true;
    bool survey_armed_ = false;      // master: a slot is announced
    bool survey_due_ = false;        // the slot is this frame: survey once the reply is done
    uint16_t survey_mhz_ = 0, survey_at_ = 0;
    int64_t next_survey_us_ = 0;
    uint32_t survey_rr_ = 0;
    int survey_other_ = 0;
    uint8_t res_chan_ = kChanNone;   // slave: result for the next control packet
    int8_t res_peak_ = 0, res_avg_ = 0;
    uint32_t surveys_ = 0, survey_conflicts_ = 0;
    uint32_t bursts_ = 0;            // our bursts so far: the ARQ's frame counter
    // Quality of the peer's current burst.
    uint32_t peer_expected_ = 0, peer_got_ = 0;
    int8_t peer_rssi_ = 0;
    uint8_t peer_per_q8_ = 0;        // loss of the peer's last complete burst
    uint8_t my_per_q8_ = 0;          // what the peer reports about our bursts
    // Channel and rate management. The master decides; the slave follows sw_kind/sw_arg.
    static constexpr int64_t kEvalUs = 500000;
    ChanScores scores_;
    LinkPolicy policy_;
    QualityMeter rx_q_;              // what we receive from the peer
    QualityMeter peer_q_;            // master: what the slave reports receiving from us
    DirQuality rx_last_{};           // our last window (noise and busy go into our reports)
    int8_t peer_noise_ = kNoiseUnknown;
    uint8_t peer_busy_ = 0;
    uint32_t burst_crc_strong_ = 0, burst_crc_weak_ = 0;   // CRC failures in the peer's current burst
    int32_t burst_rssi_sum_ = 0;
    uint32_t burst_rssi_n_ = 0;
    uint8_t my_crc_strong_q8_ = 0;   // reported: share of the peer's lost packets that were strong CRC failures
    int64_t next_eval_ = 0;
    bool want_chan_ = false;         // master: the policy asked for a channel move
    uint16_t want_chan_to_ = 0;
    bool want_rate_ = false;         // master: the policy asked for a rate change
    uint8_t want_rate_to_ = 0;
    uint32_t prop_us_;
    bool fixed_ = false;
    MacTiming fixed_t_{};
    uint16_t fixed_kbps_ = 0;
    bool want_chan_interf_ = false;  // the wanted move is away from interference
    bool sw_interf_ = false;
    uint32_t chan_survey_better_ = 0;
    bool from_rdv_ = true;           // the next link-up is a first link from rendezvous
    bool arq_held_ = false;
    bool can_revert_rate_ = false;   // slave: changed rate, master not heard at the new one yet
    int prev_step_ = 0;
    int64_t revert_deadline_ = 0;
    bool v1_probe_ = false;
    int64_t v1_probe_next_ = kV1ProbeEveryUs, v1_probe_end_ = 0;
    uint32_t rate_up_ = 0, rate_down_ = 0, rate_revert_ = 0, rate_fallback_ = 0;
    uint16_t loss_pm_ = 0;
    int slave_margin_ = 0;           // slave only, for the screen and stats
    uint16_t freq_;
    bool sw_pending_ = false;        // a switch is announced (master) or received (slave)
    bool sw_echoed_ = false;         // master: the slave confirmed the announcement
    SwKind sw_kind_ = SwKind::NONE;
    uint16_t sw_to_ = 0, sw_at_ = 0;  // channel: MHz; rate: step
    uint32_t sw_sync_losses_ = 0;    // slave: sync-loss count when the switch arrived
    bool awaiting_reply_ = false;    // master: our last burst has no reply yet
    uint32_t last_sent_ = 0;         // master: packets in our last burst
    bool was_up_ = false;
    bool can_revert_ = false;        // slave: moved, master not heard on the new channel yet
    uint16_t prev_freq_ = 0;
    uint32_t revert_sync_losses_ = 0;
    uint32_t chan_switch_ = 0, chan_fallback_ = 0, chan_revert_ = 0;
    uint32_t sw_refused_ = 0;     // channel switches the slave never confirmed
    uint32_t rate_refused_ = 0;   // rate switches the slave never confirmed
    // Master: channel switches the slave refused mean its list is narrower than ours.
    // After one, choose only among channels it has followed us to (`confirmed_`), so the
    // policy does not keep proposing refused channels; reset when the peer restarts.
    uint64_t allowed_ = kChanAll, confirmed_ = 0;
    int sw_postponed_ = 0;           // master: postponements of the pending switch
    uint32_t sdu_drop_restart_ = 0;
    uint32_t peer_restart_ = 0, ctrl_rx_ = 0, data_rx_ = 0, pkt_unknown_ = 0, pkt_crc_fail_ = 0, peer_lost_ = 0;
    // The peer counts as heard while its control packets keep arriving (one per frame,
    // at least every idle cadence); ARQ give-up limits run only then (MacTiming::peer_heard_us).
    int64_t last_ctrl_us_ = INT64_MIN / 2;
};
