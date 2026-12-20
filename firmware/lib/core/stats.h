#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>

// Every counter is a uint32_t named exactly as its STATS key. Each counter is
// written by one task only; 32-bit aligned reads are atomic on the ESP32-S3.
#define STATS_COUNTERS(X) \
    X(hl_bad)             \
    X(hl_rx_frames)       \
    X(hl_tx_frames)       \
    X(ingress_overrun)    \
    X(sdu_rejected_len)   \
    X(cmd_overrun)        \
    X(credit_grants)      \
    X(credit_wait)        \
    X(radio_tx)           \
    X(radio_rx)           \
    X(radio_crc)          \
    X(radio_reset)        \
    X(radio_busy_to)      \
    X(radio_txfail)       \
    X(radio_mode_err)     \
    X(tx_new)             \
    X(tx_retx)            \
    X(abandoned)          \
    X(link_rejected_len)  \
    X(rx_seg)             \
    X(rx_dup)             \
    X(rx_out_of_window)   \
    X(sdu_delivered)      \
    X(sdu_crc_fail)       \
    X(resync)             \
    X(peer_restart)       \
    X(sdu_drop_restart)   \
    X(sdu_drop_reconfig)  \
    X(sync_loss)          \
    X(bursts_tx)          \
    X(ctrl_rx)            \
    X(data_rx)            \
    X(pkt_unknown)        \
    X(pkt_crc_fail)       \
    X(peer_lost_pkts)     \
    X(chan_switch)        \
    X(chan_fallback)      \
    X(chan_revert)        \
    X(sw_refused)         \
    X(rate_refused)       \
    X(chan_interference)  \
    X(chan_survey_better) \
    X(rate_down)          \
    X(rate_up)            \
    X(rate_up_failed)     \
    X(rate_revert)        \
    X(rate_fallback)

struct Stats {
#define X(name) uint32_t name;
    STATS_COUNTERS(X)
#undef X
};

// Writes "key=value key=value ..." (no trailing space). Always NUL-terminates
// when cap > 0; returns the string length.
inline size_t stats_format(const Stats& s, char* out, size_t cap) {
    if (cap == 0) return 0;
    size_t n = 0;
    out[0] = 0;
#define X(name)                                                                    \
    if (n < cap) {                                                                 \
        int w = snprintf(out + n, cap - n, "%s" #name "=%lu", n ? " " : "",        \
                         (unsigned long)s.name);                                   \
        if (w < 0 || (size_t)w >= cap - n) { out[n] = 0; return n; }               \
        n += (size_t)w;                                                            \
    }
    STATS_COUNTERS(X)
#undef X
    return n;
}
