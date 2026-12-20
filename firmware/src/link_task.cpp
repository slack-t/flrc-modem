#include "link_task.h"
#include "esp_rom_sys.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host_task.h"
#include "board.h"
#include "chanlist.h"
#include "link.h"
#include "phy_step.h"
#include "rate.h"
#include "session.h"
#include "radio_test.h"
#include "sx1280.h"

namespace {
Sx1280 s_radio;
Link* s_link;
Settings s_set;            // live settings (applied on restart of the link)
std::atomic<bool> s_restart{false};
uint16_t s_session;
std::atomic<bool> s_power_pending{false};
std::atomic<bool> s_rate_pending{false};
std::atomic<bool> s_channels_req{false};
uint32_t s_mac_lo;
SemaphoreHandle_t s_state_mutex;
char s_state[900];
RateMeter s_good_tx, s_good_rx;   // written by the link task, read under s_state_mutex
LinkStatus s_status;
int8_t s_noise[ChanScores::kCount];   // display copy, refreshed in slices by the link task
int s_noise_tick = 0;                 // next channel to refresh
uint32_t s_disp_copy_us_max = 0;      // worst cost of that refresh, in µs
int64_t s_disp_slack_us_min = INT64_MAX;   // least time left to the next radio deadline when it ran

// Airtime per packet for each coding rate (CR 3/4 measured; others estimated from the spike).
MacTiming timing_for(uint8_t cr) {
    MacTiming t;
    if (cr == 11) { t.data_pkt_us = 1080; t.ctrl_pkt_us = 575; }   // +2 B packet CRC (estimated)
    else if (cr == 12) { t.data_pkt_us = 1880; t.ctrl_pkt_us = 930; }   // +2 B packet CRC (estimated)
    return t;
}

bool egress_sink(void*, const uint8_t* d, uint16_t n) {
    Sdu* e = sdu_alloc_egress();
    if (!e) return false;               // host is slow: hold the data, withhold the ack
    e->len = n;
    memcpy(e->data, d, n);
    xQueueSend(g_egress, &e, portMAX_DELAY);
    return true;
}

int64_t clock_now(void*) { return esp_timer_get_time(); }

void build_link() {
    if (s_link) {
        // A rebuilt Link starts its ARQ at seq 0: tell the peer with a new session
        // id so it resets too (same id would wedge both directions).
        g_stats.sdu_drop_reconfig += s_link->shutdown();
        s_session = next_session(s_session, esp_random());
    }
    delete s_link;
    RadioConfig rc;
    rc.freq_mhz = s_set.rdv_mhz;
    rc.cr = s_set.cr;
    rc.power_dbm = chip_dbm(s_set.board, s_set.power_dbm);
    s_radio.set_pa(s_set.board != Board::STD);       // unset: drive the switch to be safe
    if (!s_radio.configure(rc)) host_sendf(FrameType::LOG, "ERR radio configure");
    // A possible master ranks the channels by noise first: 5 ms per channel, peak RSSI.
    static int8_t noise[ChanScores::kCount];
    const bool scan = s_set.role != Role::SLAVE;
    if (scan) {
        for (int i = 0; i < ChanScores::kCount; i++) {
            s_radio.set_freq((uint16_t)(ChanScores::kFirst + i * ChanScores::kStep));
            s_radio.start_rx();
            esp_rom_delay_us(300);                       // let the AGC settle
            int8_t peak = -127;
            for (int64_t end = esp_timer_get_time() + 5000; esp_timer_get_time() < end;) {
                int8_t r = s_radio.noise_rssi();
                if (r > peak) peak = r;
                esp_rom_delay_us(200);
            }
            noise[i] = peak;
        }
        s_radio.set_freq(s_set.rdv_mhz);
    }
    s_radio.start_rx();
    const uint32_t prop_us = (uint32_t)s_set.range_km * 3336u / 1000u;   // light: 3.336 us/km
    s_link = new Link(s_radio, s_set.role, s_mac_lo, s_session, egress_sink, nullptr, prop_us, s_set.rdv_mhz);
    s_link->set_allowed(s_set.chan_mask);
    if (s_set.cr != 34) {
        // Manual test mode: 1.3 Mbaud at that coding rate on both boards, no rate ladder.
        MacTiming t = timing_for(s_set.cr);
        t.prop_us = prop_us;
        s_link->set_fixed_step(0, t, (uint16_t)(1300u * (s_set.cr / 10) / (s_set.cr % 10)));
    } else {
        s_link->set_rate_pin(s_set.rate);
    }
    s_link->set_clock(clock_now, nullptr);
    s_link->set_delay([](void*, uint32_t us) { esp_rom_delay_us(us); }, nullptr);   // survey slots
    if (scan)
        for (int i = 0; i < ChanScores::kCount; i++)
            s_link->seed_noise((uint16_t)(ChanScores::kFirst + i * ChanScores::kStep), noise[i]);
    host_set_identity(role_name(s_set.role), s_session);
}

size_t stats_extra(char* out, size_t cap) {
    char chans[200];
    chanlist_format(s_set.chan_mask, chans, sizeof chans);
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    int n = snprintf(out, cap,
                     "%s goodput_tx_kbps=%u goodput_rx_kbps=%u cfg_role=%s cr=%u power=%d chip=%d board=%s "
                     "rdv=%u chanlist=%s "
                     "session=%04x cfg_rate=%d range_km=%u rssi_offset=%d disp_copy_us=%u disp_slack_us=%lld",
                     s_state, (unsigned)s_good_tx.kbps(), (unsigned)s_good_rx.kbps(),
                     role_name(s_set.role), s_set.cr, s_set.power_dbm, chip_dbm(s_set.board, s_set.power_dbm),
                     board_name(s_set.board), s_set.rdv_mhz, chans, s_session,
                     s_set.rate, s_set.range_km, s_radio.rssi_offset(),
                     (unsigned)s_disp_copy_us_max,
                     (long long)(s_disp_slack_us_min == INT64_MAX ? -1 : s_disp_slack_us_min));
    xSemaphoreGive(s_state_mutex);
    return n < 0 ? 0 : ((size_t)n < cap ? (size_t)n : cap - 1);
}

// One channel of the display's noise copy. Called only from the loop's idle branch (the
// next radio deadline is more than 1.5 ms away), so it never delays a radio event.
void refresh_display_noise() {
    const int64_t t0 = esp_timer_get_time();
    const int64_t slack = s_link->next_deadline_us() - t0;
    if (slack < s_disp_slack_us_min) s_disp_slack_us_min = slack;
    const ChanScores& sc = s_link->scores();
    const int i = s_noise_tick;
    s_noise_tick = (s_noise_tick + 1) % ChanScores::kCount;
    if (!sc.display_noise((uint16_t)(ChanScores::kFirst + i * ChanScores::kStep), s_link->step(),
                          s_noise[i]))
        s_noise[i] = kNoiseNone;
    const uint32_t dt = (uint32_t)(esp_timer_get_time() - t0);
    if (dt > s_disp_copy_us_max) s_disp_copy_us_max = dt;
}

void publish_state() {
    Stats tmp = g_stats;
    s_link->fill_stats(tmp);
    // Copy only the link-owned counters back; host counters are written elsewhere.
#define C(f) g_stats.f = tmp.f;
    C(tx_new) C(tx_retx) C(abandoned) C(link_rejected_len) C(rx_seg) C(rx_dup)
    C(rx_out_of_window) C(sdu_delivered) C(sdu_crc_fail) C(resync) C(peer_restart) C(sync_loss)
    C(bursts_tx) C(ctrl_rx) C(data_rx) C(pkt_unknown) C(peer_lost_pkts)
    C(chan_switch) C(chan_fallback) C(chan_revert) C(sw_refused) C(rate_refused) C(chan_interference) C(chan_survey_better)
    C(rate_down) C(rate_up) C(rate_up_failed) C(rate_revert) C(rate_fallback)
#undef C
    char buf[sizeof s_state];
    s_link->format_state(buf, sizeof buf);
    LinkStatus ls;
    ls.up = s_link->mac().link_up();
    ls.master = s_link->mac().role() == Role::MASTER;
    ls.pa = s_set.board == Board::PA;
    ls.chan_mhz = s_link->current_freq();
    ls.rssi = s_link->peer_rssi();
    ls.step = (int8_t)s_link->step();
    ls.margin_db = (int16_t)s_link->margin_db();
    ls.loss_pm = s_link->loss_pm();
    ls.delivered_bytes = s_link->delivered_bytes();
    ls.snap_us = esp_timer_get_time();
    memcpy(ls.chan_noise, s_noise, sizeof s_noise);
    const int64_t now = esp_timer_get_time();
    // Never wait in the radio task: if a reader holds the lock, skip this snapshot.
    if (xSemaphoreTake(s_state_mutex, 0) != pdTRUE) return;
    s_good_tx.sample(s_link->acked_bytes(), now);
    s_good_rx.sample(s_link->delivered_bytes(), now);
    memcpy(s_state, buf, sizeof s_state);
    s_status = ls;
    xSemaphoreGive(s_state_mutex);
}

// `channels`: the link task (which owns the scores) only copies them into a snapshot;
// cmd_task formats and sends, so a slow host never blocks the radio.
struct ChanRow { uint16_t mhz; float score, ma, mp, sa, sp; bool m, s; long age_s; bool cur; };
ChanRow s_chan_rows[ChanScores::kCount];
int s_chan_step = 0;
SemaphoreHandle_t s_chan_done;

void snapshot_channels() {
    const ChanScores& sc = s_link->scores();
    const int step = s_link->step();
    const int64_t now = esp_timer_get_time();
    int i = 0;
    for (uint16_t f = ChanScores::kFirst; f <= ChanScores::kLast && i < ChanScores::kCount;
         f += ChanScores::kStep, i++) {
        ChanRow& r = s_chan_rows[i];
        r = ChanRow{};
        r.mhz = f;
        r.m = sc.end_noise(f, 0, step, r.ma, r.mp);
        r.s = sc.end_noise(f, 1, step, r.sa, r.sp);
        r.score = sc.score(f, step, now);
        const int64_t last = sc.last_sample_us(f);
        r.age_s = last > 0 ? (long)((now - last) / 1000000) : -1L;
        r.cur = f == s_link->current_freq();
    }
    s_chan_step = step;
    xSemaphoreGive(s_chan_done);
}

void link_task(void*) {
    s_radio.set_irq_task(xTaskGetCurrentTaskHandle());
    if (!s_radio.init()) host_sendf(FrameType::LOG, "ERR radio init");
    build_link();
    int64_t last_pub = 0;
    int64_t last_noise = 0;
    for (;;) {
        // A pending rebuild (new chanlist, rdv, board...) goes first, so a raw test queued
        // right after it already runs with the new settings.
        if (s_restart.exchange(false)) build_link();
        if (rtest_poll(s_radio)) build_link();      // raw tests leave the radio in another state
        if (s_power_pending.exchange(false)) s_radio.set_power(chip_dbm(s_set.board, s_set.power_dbm));
        if (s_rate_pending.exchange(false)) s_link->set_rate_pin(s_set.rate);
        if (s_channels_req.exchange(false)) snapshot_channels();
        // Feed host SDUs while the send stream has room for them.
        if (!host_loop_mode()) {
            Sdu* s;
            while (xQueuePeek(g_ingress, &s, 0) == pdTRUE &&
                   s_link->tx_free_bytes() >= (size_t)s->len + 7) {
                xQueueReceive(g_ingress, &s, 0);
                s_link->submit_sdu(s->data, s->len);
                sdu_free(s);
            }
        }
        int64_t now = esp_timer_get_time();
        s_link->on_radio_event(now);
        now = esp_timer_get_time();
        if (now >= s_link->next_deadline_us()) s_link->on_tick(now);
        if (now - last_pub > 100000) { publish_state(); last_pub = now; }
        // Sleep only when the next deadline is far; turnaround needs sub-ms timing.
        int64_t wait = s_link->next_deadline_us() - esp_timer_get_time();
        if (wait > 1500) {
            if (now - last_noise > 100000) { refresh_display_noise(); last_noise = now; }
            ulTaskNotifyTake(pdTRUE, 1);
        }
    }
}

void cmd_role(int argc, char** argv, char* reply, size_t cap) {
    Role r;
    if (argc != 2 || !parse_role(argv[1], r)) { snprintf(reply, cap, "ERR usage: role master|slave|auto"); return; }
    s_set.role = r;
    s_restart = true;
    snprintf(reply, cap, "OK role=%s", role_name(r));
}

void cmd_mode(int argc, char** argv, char* reply, size_t cap) {
    int cr = argc == 2 ? atoi(argv[1]) : 0;
    if (cr != 12 && cr != 34 && cr != 11) { snprintf(reply, cap, "ERR usage: mode 12|34|11"); return; }
    s_set.cr = (uint8_t)cr;
    s_restart = true;
    snprintf(reply, cap, "OK mode=%d", cr);
}

void cmd_power(int argc, char** argv, char* reply, size_t cap) {
    int lo, hi;
    power_range(s_set.board, lo, hi);
    char* end = nullptr;
    const long p = argc == 2 ? strtol(argv[1], &end, 10) : 99;
    if (argc != 2 || !end || *end || p < lo || p > hi) {
        snprintf(reply, cap, "ERR usage: power %d..%d (board %s)", lo, hi, board_name(s_set.board));
        return;
    }
    s_set.power_dbm = (int8_t)p;
    s_set.power_clamped = false;
    s_power_pending = true;                    // applied in place: no link rebuild
    snprintf(reply, cap, "OK power=%d chip=%d", (int)p, chip_dbm(s_set.board, (int)p));
}

void cmd_rdv(int argc, char** argv, char* reply, size_t cap) {
    char* end = nullptr;
    const long f = argc == 2 ? strtol(argv[1], &end, 10) : 0;
    if (argc != 2 || !end || *end || f < 2402 || f > 2480 || chan_bit((uint16_t)f) < 0) {
        snprintf(reply, cap, "ERR usage: rdv 2402..2480 (even MHz)");
        return;
    }
    if (!chanlist_has(s_set.chan_mask, (uint16_t)f)) {
        snprintf(reply, cap, "ERR rdv %ld is not in the chanlist", f);
        return;
    }
    s_set.rdv_mhz = (uint16_t)f;
    s_set.rdv_replaced = false;
    s_restart = true;
    snprintf(reply, cap, "OK rdv=%ld", f);
}

void cmd_chanlist(int argc, char** argv, char* reply, size_t cap) {
    uint64_t m = 0;
    if (argc != 2 || !chanlist_parse(argv[1], m)) {
        snprintf(reply, cap, "ERR usage: chanlist all|wifi-gaps|MHZ[-MHZ][,...]");
        return;
    }
    if (!chanlist_has(m, s_set.rdv_mhz)) {
        snprintf(reply, cap, "ERR rdv %u is not in that list: set rdv first", s_set.rdv_mhz);
        return;
    }
    s_set.chan_mask = m;
    s_restart = true;
    char f[200];
    chanlist_format(m, f, sizeof f);
    snprintf(reply, cap, "OK chanlist=%s", f);
}

void cmd_board(int argc, char** argv, char* reply, size_t cap) {
    Board b;
    if (argc != 2 || !parse_board(argv[1], b)) { snprintf(reply, cap, "ERR usage: board std|pa"); return; }
    s_set.board = b;
    s_set.power_dbm = (int8_t)clamp_power(b, s_set.power_dbm);
    s_set.power_clamped = false;
    s_restart = true;                          // PA switch pins and power on the rebuilt link
    snprintf(reply, cap, "OK board=%s power=%d chip=%d", board_name(b), s_set.power_dbm,
             chip_dbm(b, s_set.power_dbm));
}

void cmd_config(int, char**, char* reply, size_t cap) {
    char f[200], r[8];
    chanlist_format(s_set.chan_mask, f, sizeof f);
    snprintf(r, sizeof r, s_set.rate < 0 ? "auto" : "%d", s_set.rate);
    int n = snprintf(reply, cap, "OK role=%s cr=%u rate=%s range=%u rdv=%u chanlist=%s board=%s power=%d chip=%d",
                     role_name(s_set.role), s_set.cr, r, s_set.range_km, s_set.rdv_mhz, f,
                     board_name(s_set.board), s_set.power_dbm, chip_dbm(s_set.board, s_set.power_dbm));
    if (s_set.power_clamped && n > 0 && (size_t)n < cap)
        n += snprintf(reply + n, cap - n, " power_clamped_from=%d", s_set.power_stored);
    if (s_set.rdv_replaced && n > 0 && (size_t)n < cap)
        snprintf(reply + n, cap - n, " rdv_replaced_from=%u", s_set.rdv_stored);
}

void cmd_rate(int argc, char** argv, char* reply, size_t cap) {
    int r = -2;
    if (argc == 2 && !strcmp(argv[1], "auto")) r = -1;
    else if (argc == 2 && argv[1][0] >= '0' && argv[1][0] <= '3' && !argv[1][1]) r = argv[1][0] - '0';
    if (r == -2) { snprintf(reply, cap, "ERR usage: rate auto|0..3"); return; }
    s_set.rate = (int8_t)r;
    s_rate_pending = true;                      // in place, through the switch handshake
    char v[8];
    snprintf(v, sizeof v, r < 0 ? "auto" : "%d", r);
    LinkStatus ls;
    link_get_status(ls);
    if (s_set.cr != 34) snprintf(reply, cap, "OK rate=%s (applies in mode 34)", v);
    else if (!ls.master) snprintf(reply, cap, "OK rate=%s (applies when this board is master)", v);
    else snprintf(reply, cap, "OK rate=%s", v);
}

void cmd_range(int argc, char** argv, char* reply, size_t cap) {
    int km = argc == 2 ? atoi(argv[1]) : -1;
    if (argc != 2 || km < 0 || km > 100) { snprintf(reply, cap, "ERR usage: range 0..100"); return; }
    s_set.range_km = (uint8_t)km;
    s_restart = true;
    snprintf(reply, cap, "OK range=%d prop_us=%u", km, (unsigned)(km * 3336 / 1000));
}

void cmd_channels(int, char**, char* reply, size_t n) {
    xSemaphoreTake(s_chan_done, 0);              // drop a stale completion
    s_channels_req = true;
    if (xSemaphoreTake(s_chan_done, pdMS_TO_TICKS(1000)) != pdTRUE) {
        snprintf(reply, n, "ERR channels: link task busy");
        return;
    }
    for (const ChanRow& r : s_chan_rows) {
        char a[4][8];
        snprintf(a[0], 8, r.m ? "%.0f" : "-", r.ma);
        snprintf(a[1], 8, r.s ? "%.0f" : "-", r.sa);
        snprintf(a[2], 8, r.m ? "%.0f" : "-", r.mp);
        snprintf(a[3], 8, r.s ? "%.0f" : "-", r.sp);
        host_sendf(FrameType::LOG, "CHAN mhz=%u score=%.1f m_avg=%s s_avg=%s m_peak=%s s_peak=%s age_s=%ld%s",
                   r.mhz, r.score, a[0], a[1], a[2], a[3], r.age_s, r.cur ? " current" : "");
    }
    snprintf(reply, n, "OK channels=%d step=%d", ChanScores::kCount, s_chan_step);
}

void cmd_save(int, char**, char* reply, size_t cap) {
    snprintf(reply, cap, settings_save(s_set) ? "OK saved" : "ERR nvs");
}

void cmd_reboot(int, char**, char* reply, size_t cap) {
    host_send(FrameType::RESP, (const uint8_t*)"OK rebooting", 12);
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
    reply[0] = 0;
    (void)cap;
}
}  // namespace

void link_get_status(LinkStatus& out) {
    if (!s_state_mutex) return;
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    out = s_status;
    xSemaphoreGive(s_state_mutex);
}

void link_start(const Settings& s, uint16_t session) {
    s_set = s;
    s_session = session;
    uint8_t mac[6] = {};
    esp_efuse_mac_get_default(mac);
    s_mac_lo = (uint32_t)mac[2] << 24 | (uint32_t)mac[3] << 16 | (uint32_t)mac[4] << 8 | mac[5];
    s_state_mutex = xSemaphoreCreateMutex();
    s_chan_done = xSemaphoreCreateBinary();
    memset(s_noise, (uint8_t)kNoiseNone, sizeof s_noise);
    strcpy(s_state, "link=INIT");
    host_set_stats_extra(stats_extra);
    if (s_set.power_clamped)
        host_sendf(FrameType::LOG, "WARN stored power %d dBm is outside board %s's range: running at %d dBm; "
                   "set `board std|pa`", s_set.power_stored, board_name(s_set.board), s_set.power_dbm);
    if (s_set.rdv_replaced)
        host_sendf(FrameType::LOG, "WARN stored rdv %u MHz is off the 2 MHz grid: using %u; set `rdv`",
                   s_set.rdv_stored, s_set.rdv_mhz);
    host_register_cmd("role", cmd_role);
    host_register_cmd("mode", cmd_mode);
    host_register_cmd("power", cmd_power);
    host_register_cmd("rdv", cmd_rdv);
    host_register_cmd("rate", cmd_rate);
    host_register_cmd("range", cmd_range);
    host_register_cmd("channels", cmd_channels);
    host_register_cmd("chanlist", cmd_chanlist);
    host_register_cmd("board", cmd_board);
    host_register_cmd("config", cmd_config);
    host_register_cmd("save", cmd_save);
    host_register_cmd("reboot", cmd_reboot);
    xTaskCreatePinnedToCore(link_task, "link", 8192, nullptr, 10, nullptr, 1);
}
