#include "radio_test.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "esp_timer.h"
#include "freertos/queue.h"
#include "host_task.h"

namespace {
struct Job { char kind; int a, b; };   // 't' tx(n,len) / 'r' rx(seconds) / 'f' fault
QueueHandle_t s_jobs;
Sx1280* s_radio_ref = nullptr;   // set by rtest_poll (the link task owns the radio)
std::atomic<bool> s_stop{false};
constexpr int kChunk = 32;

void build_pkt(uint8_t* p, int len, uint32_t seq, uint16_t burst) {
    p[0] = 'F';
    p[1] = 'L';
    memcpy(p + 2, &seq, 4);
    memcpy(p + 6, &burst, 2);
    for (int i = 8; i < len; ++i) p[i] = (uint8_t)(seq * 7u + (uint32_t)i);
}

bool check_pkt(const uint8_t* p, int len, uint32_t* seq, uint16_t* burst) {
    if (len < 8 || p[0] != 'F' || p[1] != 'L') return false;
    memcpy(seq, p + 2, 4);
    memcpy(burst, p + 6, 2);
    for (int i = 8; i < len; ++i)
        if (p[i] != (uint8_t)(*seq * 7u + (uint32_t)i)) return false;
    return true;
}

void run_tx(Sx1280& radio, int n, int len) {
    static uint8_t bufs[kChunk][127];
    const uint8_t* ptrs[kChunk];
    uint8_t lens[kChunk];
    const uint16_t burst = (uint16_t)esp_timer_get_time();
    const uint32_t busy0 = g_stats.radio_busy_to;
    int sent = 0;
    const int64_t t0 = esp_timer_get_time();
    for (int base = 0; base < n; base += kChunk) {
        int k = n - base < kChunk ? n - base : kChunk;
        for (int i = 0; i < k; i++) {
            build_pkt(bufs[i], len, (uint32_t)(base + i), burst);
            ptrs[i] = bufs[i];
            lens[i] = (uint8_t)len;
        }
        sent += (int)radio.tx_burst(ptrs, lens, (size_t)k);
    }
    const int64_t us = esp_timer_get_time() - t0;
    host_sendf(FrameType::RESP,
               "TXDONE n=%d len=%d sent=%d us=%lld period_us=%.1f kbps=%.1f freq=%u cr=%u busyTO=%lu",
               n, len, sent, (long long)us, (double)us / n, (double)n * len * 8000.0 / (double)us,
               radio.config().freq_mhz, radio.config().cr,
               (unsigned long)(g_stats.radio_busy_to - busy0));
}

void run_rx(Sx1280& radio, int seconds) {
    uint32_t ok = 0, crc = 0, bad = 0, missing = 0, dup = 0, expected = 0, first = 0, last = 0;
    int64_t t_first = 0, t_last = 0, rssi_sum = 0;
    uint16_t cur_burst = 0;
    bool active = false;
    const uint32_t busy0 = g_stats.radio_busy_to, reset0 = g_stats.radio_reset;
    s_stop = false;
    radio.start_rx();
    const int64_t deadline = esp_timer_get_time() + (int64_t)seconds * 1000000;
    RxPacket p;
    for (;;) {
        int64_t now = esp_timer_get_time();
        if (now > deadline || s_stop || (active && now - t_last > 1000000)) break;
        ulTaskNotifyTake(pdTRUE, 1);
        while (radio.read_rx(p)) {
            if (!p.crc_ok) { crc++; continue; }
            uint32_t seq; uint16_t burst;
            if (!check_pkt(p.data, p.len, &seq, &burst)) { bad++; continue; }
            if (!active || burst != cur_burst) {   // new burst: start counting afresh
                active = true;
                cur_burst = burst;
                ok = missing = dup = 0;
                rssi_sum = 0;
                first = expected = seq;
                t_first = p.t_us;
            }
            if (seq == expected) expected = seq + 1;
            else if (seq > expected) { missing += seq - expected; expected = seq + 1; }
            else dup++;
            ok++;
            rssi_sum += p.rssi;
            last = seq;
            t_last = p.t_us;
        }
    }
    const int64_t span = t_last - t_first;
    host_sendf(FrameType::RESP,
               "SUMMARY ok=%lu crc=%lu bad=%lu missing=%lu dup=%lu seq=%lu..%lu span_us=%lld "
               "kbps=%.1f rssi=%.1f freq=%u busyTO=%lu resets=%lu",
               (unsigned long)ok, (unsigned long)crc, (unsigned long)bad, (unsigned long)missing,
               (unsigned long)dup, (unsigned long)first, (unsigned long)last, (long long)span,
               span > 0 ? (double)ok * 127 * 8000.0 / (double)span : 0.0,
               ok ? (double)rssi_sum / ok : 0.0, radio.config().freq_mhz,
               (unsigned long)(g_stats.radio_busy_to - busy0),
               (unsigned long)(g_stats.radio_reset - reset0));
}

void cmd_rtest(int argc, char** argv, char* reply, size_t cap) {
    Job j{};
    if (argc == 4 && !strcmp(argv[1], "tx")) {
        j = {'t', atoi(argv[2]), atoi(argv[3])};
        if (j.a < 1 || j.b < 8 || j.b > 127) { snprintf(reply, cap, "ERR n>=1, 8<=len<=127"); return; }
    } else if (argc == 3 && !strcmp(argv[1], "rx")) {
        j = {'r', atoi(argv[2]), 0};
        if (j.a < 1) { snprintf(reply, cap, "ERR seconds>=1"); return; }
    } else if (argc == 2 && !strcmp(argv[1], "fault")) {
        j = {'f', 0, 0};                  // test hook: chip reset without reconfiguration
    } else if (argc == 3 && !strcmp(argv[1], "rssi_offset")) {
        const int db = atoi(argv[2]);
        if (db < 0 || db > 60) { snprintf(reply, cap, "ERR rssi_offset 0..60"); return; }
        if (!s_radio_ref) { snprintf(reply, cap, "ERR busy"); return; }
        s_radio_ref->set_rssi_offset((int8_t)db);   // test only, never saved
        snprintf(reply, cap, "OK rssi_offset=%d", db);
        return;
    } else if (argc == 2 && !strcmp(argv[1], "stop")) {
        s_stop = true;
        snprintf(reply, cap, "OK");
        return;
    } else {
        snprintf(reply, cap,
                 "ERR usage: rtest tx <n> <len> | rtest rx <seconds> | rtest fault | rtest rssi_offset <dB> | rtest stop");
        return;
    }
    if (xQueueSend(s_jobs, &j, 0) != pdTRUE) { snprintf(reply, cap, "ERR busy"); return; }
    snprintf(reply, cap, "OK rtest %s queued", argv[1]);
}
}  // namespace

void rtest_register() {
    s_jobs = xQueueCreate(2, sizeof(Job));
    host_register_cmd("rtest", cmd_rtest);
}

bool rtest_poll(Sx1280& radio) {
    s_radio_ref = &radio;
    Job j;
    if (xQueueReceive(s_jobs, &j, 0) != pdTRUE) return false;
    if (j.kind == 'f') {
        radio.inject_chip_reset();
        return false;                     // the link must find out on its own
    }
    if (j.kind == 't') run_tx(radio, j.a, j.b);
    else run_rx(radio, j.a);
    return true;
}
