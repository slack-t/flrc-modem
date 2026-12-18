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
#include "link.h"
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
uint32_t s_mac_lo;
SemaphoreHandle_t s_state_mutex;
char s_state[640];
RateMeter s_good_tx, s_good_rx;   // written by the link task, read under s_state_mutex
LinkStatus s_status;

// Airtime per packet for each coding rate (CR 3/4 measured; others estimated from the spike).
MacTiming timing_for(uint8_t cr) {
    MacTiming t;
    if (cr == 11) { t.data_pkt_us = 1080; t.ctrl_pkt_us = 560; }
    else if (cr == 12) { t.data_pkt_us = 1880; t.ctrl_pkt_us = 900; }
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
    rc.power_dbm = s_set.power_dbm;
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
    s_link = new Link(s_radio, s_set.role, s_mac_lo, s_session, egress_sink, nullptr, 0, s_set.rdv_mhz);
    s_link->set_fixed_step(0, timing_for(s_set.cr));   // today's fixed 1.3 Mbaud until the rate setting exists
    s_link->set_clock(clock_now, nullptr);
    s_link->set_delay([](void*, uint32_t us) { esp_rom_delay_us(us); }, nullptr);   // survey slots
    if (scan)
        for (int i = 0; i < ChanScores::kCount; i++)
            s_link->seed_noise((uint16_t)(ChanScores::kFirst + i * ChanScores::kStep), noise[i]);
    host_set_identity(role_name(s_set.role), s_session);
}

size_t stats_extra(char* out, size_t cap) {
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    int n = snprintf(out, cap,
                     "%s goodput_tx_kbps=%u goodput_rx_kbps=%u cfg_role=%s cr=%u power=%d rdv=%u "
                     "session=%04x",
                     s_state, (unsigned)s_good_tx.kbps(), (unsigned)s_good_rx.kbps(),
                     role_name(s_set.role), s_set.cr, s_set.power_dbm, s_set.rdv_mhz, s_session);
    xSemaphoreGive(s_state_mutex);
    return n < 0 ? 0 : ((size_t)n < cap ? (size_t)n : cap - 1);
}

void publish_state() {
    Stats tmp = g_stats;
    s_link->fill_stats(tmp);
    // Copy only the link-owned counters back; host counters are written elsewhere.
#define C(f) g_stats.f = tmp.f;
    C(tx_new) C(tx_retx) C(abandoned) C(link_rejected_len) C(rx_seg) C(rx_dup)
    C(rx_out_of_window) C(sdu_delivered) C(sdu_crc_fail) C(resync) C(peer_restart) C(sync_loss)
    C(bursts_tx) C(ctrl_rx) C(data_rx) C(pkt_unknown) C(peer_lost_pkts)
    C(chan_switch) C(chan_fallback) C(chan_revert)
#undef C
    char buf[sizeof s_state];
    s_link->format_state(buf, sizeof buf);
    LinkStatus ls;
    ls.up = s_link->mac().link_up();
    ls.master = s_link->mac().role() == Role::MASTER;
    ls.chan_mhz = s_link->current_freq();
    ls.rssi = s_link->peer_rssi();
    const int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    s_good_tx.sample(s_link->acked_bytes(), now);
    s_good_rx.sample(s_link->delivered_bytes(), now);
    memcpy(s_state, buf, sizeof s_state);
    s_status = ls;
    xSemaphoreGive(s_state_mutex);
}

void link_task(void*) {
    s_radio.set_irq_task(xTaskGetCurrentTaskHandle());
    if (!s_radio.init()) host_sendf(FrameType::LOG, "ERR radio init");
    build_link();
    int64_t last_pub = 0;
    for (;;) {
        if (rtest_poll(s_radio)) s_restart = true;   // raw tests leave the radio in another state
        if (s_restart.exchange(false)) build_link();
        if (s_power_pending.exchange(false)) s_radio.set_power(s_set.power_dbm);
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
        if (wait > 1500) ulTaskNotifyTake(pdTRUE, 1);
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
    int p = argc == 2 ? atoi(argv[1]) : 99;
    if (p < -18 || p > 13) { snprintf(reply, cap, "ERR usage: power -18..13"); return; }
    s_set.power_dbm = (int8_t)p;
    s_power_pending = true;                    // applied in place: no link rebuild
    snprintf(reply, cap, "OK power=%d", p);
}

void cmd_rdv(int argc, char** argv, char* reply, size_t cap) {
    int f = argc == 2 ? atoi(argv[1]) : 0;
    if (f < 2402 || f > 2480) { snprintf(reply, cap, "ERR usage: rdv 2402..2480"); return; }
    s_set.rdv_mhz = (uint16_t)f;
    s_restart = true;
    snprintf(reply, cap, "OK rdv=%d", f);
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
    strcpy(s_state, "link=INIT");
    host_set_stats_extra(stats_extra);
    host_register_cmd("role", cmd_role);
    host_register_cmd("mode", cmd_mode);
    host_register_cmd("power", cmd_power);
    host_register_cmd("rdv", cmd_rdv);
    host_register_cmd("save", cmd_save);
    host_register_cmd("reboot", cmd_reboot);
    xTaskCreatePinnedToCore(link_task, "link", 8192, nullptr, 10, nullptr, 1);
}
