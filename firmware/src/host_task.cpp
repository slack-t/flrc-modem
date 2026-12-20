#include "host_task.h"
#include "credit.h"
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "usb_port.h"

QueueHandle_t g_ingress;
QueueHandle_t g_egress;
Stats g_stats;

namespace {
Sdu s_ingress_mem[kIngressBuffers];
Sdu s_egress_mem[kEgressBuffers];
QueueHandle_t s_free[2];
std::atomic<int> s_granted{0};          // credits the host holds, as far as we know
SemaphoreHandle_t s_tx_mutex;
SemaphoreHandle_t s_credit_mutex;
uint8_t s_tx_seq;
uint8_t s_tx_buf[HlDecoder::kMaxWire + 8];
QueueHandle_t s_cmd_q;
bool s_loop;
const char* s_role = "auto";
uint16_t s_session;
StatsExtraFn s_stats_extra;

struct CmdLine { char text[256]; bool too_long; };   // a whole chanlist fits
struct CmdEntry { const char* name; CmdFn fn; };
CmdEntry s_cmds[24];
size_t s_ncmds;

int free_ingress() { return (int)uxQueueMessagesWaiting(s_free[0]); }

Sdu* pool_get(int pool) {
    Sdu* s = nullptr;
    return xQueueReceive(s_free[pool], &s, 0) == pdTRUE ? s : nullptr;
}

void rx_task(void*) {
    static HlDecoder dec;
    static uint8_t buf[512];
    for (;;) {
        size_t n = usb_read(buf, sizeof buf, portMAX_DELAY);
        for (size_t i = 0; i < n; i++) {
            HlDecoder::Result r = dec.push(buf[i]);
            if (r == HlDecoder::NONE) continue;
            if (r == HlDecoder::BAD) { g_stats.hl_bad++; continue; }
            g_stats.hl_rx_frames++;
            if (dec.type() == FrameType::DATA) {
                if (dec.len() == 0 || dec.len() > kSduMax) {
                    g_stats.sdu_rejected_len++;
                    if (s_granted > 0) s_granted--;
                    continue;
                }
                Sdu* s = pool_get(0);          // pool count drops before the grant count
                if (s_granted > 0) s_granted--;
                if (!s) { g_stats.ingress_overrun++; continue; }
                if (free_ingress() == 0) g_stats.credit_wait++;   // host now waits for credit
                s->len = (uint16_t)dec.len();
                memcpy(s->data, dec.payload(), dec.len());
                xQueueSend(g_ingress, &s, portMAX_DELAY);  // depth == pool size: never blocks
            } else if (dec.type() == FrameType::CMD) {
                CmdLine c;
                c.too_long = dec.len() > sizeof c.text - 1;   // refused, never parsed cut short
                size_t l = c.too_long ? 0 : dec.len();
                memcpy(c.text, dec.payload(), l);
                c.text[l] = 0;
                if (xQueueSend(s_cmd_q, &c, 0) != pdTRUE) g_stats.cmd_overrun++;
            }
        }
    }
}

void send_hello(const char* tok = nullptr) {
    xSemaphoreTake(s_credit_mutex, portMAX_DELAY);
    int credits = free_ingress();
    s_granted = credits;
    // `tok` echoes the host's request token, so the host can tell a late answer to an
    // earlier hello (with a stale free count) from the one it is waiting for.
    host_sendf(FrameType::HELLO, "fw=" FW_VERSION " mtu=%u credits=%d role=%s session=%04x%s%.8s",
               (unsigned)kSduMax, credits, s_role, s_session, tok ? " tok=" : "", tok ? tok : "");
    xSemaphoreGive(s_credit_mutex);
}

void send_stats() {
    static char out[2040];      // one HostLink frame (max 2048 bytes)
    size_t n = stats_format(g_stats, out, sizeof out);
    n += snprintf(out + n, sizeof out - n, " loop=%d credits_free=%d egress_free=%d", s_loop ? 1 : 0,
                  free_ingress(), (int)uxQueueMessagesWaiting(s_free[1]));
    if (s_stats_extra && n + 2 < sizeof out) {
        out[n++] = ' ';
        n += s_stats_extra(out + n, sizeof out - n);
    }
    host_send(FrameType::STATS, (const uint8_t*)out, n);
}

void cmd_task(void*) {
    CmdLine c;
    static char reply[512];
    for (;;) {
        xQueueReceive(s_cmd_q, &c, portMAX_DELAY);
        if (c.too_long) {
            static const char kLong[] = "ERR line too long";
            host_send(FrameType::RESP, (const uint8_t*)kLong, sizeof kLong - 1);
            continue;
        }
        char* argv[8];
        int argc = 0;
        for (char* tok = strtok(c.text, " \t\r\n"); tok && argc < 8; tok = strtok(nullptr, " \t\r\n"))
            argv[argc++] = tok;
        if (argc == 0) continue;
        if (!strcmp(argv[0], "hello")) { send_hello(argc > 1 ? argv[1] : nullptr); continue; }
        if (!strcmp(argv[0], "stats")) { send_stats(); continue; }
        reply[0] = 0;
        bool found = false;
        for (size_t i = 0; i < s_ncmds; i++) {
            if (!strcmp(argv[0], s_cmds[i].name)) {
                s_cmds[i].fn(argc, argv, reply, sizeof reply);
                found = true;
                break;
            }
        }
        if (!found) snprintf(reply, sizeof reply, "ERR unknown command %s", argv[0]);
        if (reply[0]) host_send(FrameType::RESP, (const uint8_t*)reply, strlen(reply));
    }
}

void grant_credits(int64_t& last_us) {
    xSemaphoreTake(s_credit_mutex, portMAX_DELAY);
    int give = credits_to_grant([] { return s_granted.load(); }, free_ingress);
    int64_t now = esp_timer_get_time();
    if (give >= 4 || (give > 0 && now - last_us >= 10000)) {
        uint8_t p[2] = {(uint8_t)give, (uint8_t)(give >> 8)};
        s_granted += give;
        host_send(FrameType::CREDIT, p, 2);
        g_stats.credit_grants++;
        last_us = now;
    }
    xSemaphoreGive(s_credit_mutex);
}

void tx_task(void*) {
    int64_t last_grant = 0;
    for (;;) {
        Sdu* s;
        if (xQueueReceive(g_egress, &s, pdMS_TO_TICKS(5)) == pdTRUE) {
            host_send(FrameType::DATA, s->data, s->len);
            sdu_free(s);
        }
        grant_credits(last_grant);
    }
}

void loop_task(void*) {
    for (;;) {
        if (!s_loop) { vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        Sdu* s;
        if (xQueueReceive(g_ingress, &s, pdMS_TO_TICKS(10)) == pdTRUE)
            xQueueSend(g_egress, &s, portMAX_DELAY);
    }
}

void cmd_loop(int argc, char** argv, char* reply, size_t cap) {
    if (argc != 2) { snprintf(reply, cap, "ERR usage: loop 0|1"); return; }
    s_loop = atoi(argv[1]) != 0;
    snprintf(reply, cap, "OK loop=%d", s_loop ? 1 : 0);
}

void cmd_reset_stats(int, char**, char* reply, size_t cap) {
    memset(&g_stats, 0, sizeof g_stats);
    snprintf(reply, cap, "OK");
}
}  // namespace

Sdu* sdu_alloc_egress() { return pool_get(1); }

bool host_loop_mode() { return s_loop; }

void sdu_free(Sdu* s) { xQueueSend(s_free[s->pool], &s, 0); }

void host_send(FrameType t, const uint8_t* p, size_t n) {
    xSemaphoreTake(s_tx_mutex, portMAX_DELAY);
    size_t w = hl_encode(t, s_tx_seq++, p, n, s_tx_buf, sizeof s_tx_buf);
    if (w) {
        usb_write(s_tx_buf, w);
        g_stats.hl_tx_frames++;
    }
    xSemaphoreGive(s_tx_mutex);
}

void host_sendf(FrameType t, const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    host_send(t, (const uint8_t*)buf, (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1);
}

void host_register_cmd(const char* name, CmdFn fn) {
    if (s_ncmds < sizeof s_cmds / sizeof s_cmds[0]) s_cmds[s_ncmds++] = {name, fn};
}

void host_set_identity(const char* role, uint16_t session) { s_role = role; s_session = session; }
void host_set_stats_extra(StatsExtraFn fn) { s_stats_extra = fn; }

void host_start() {
    s_tx_mutex = xSemaphoreCreateMutex();
    s_credit_mutex = xSemaphoreCreateMutex();
    for (int p = 0; p < 2; p++) s_free[p] = xQueueCreate(kIngressBuffers, sizeof(Sdu*));
    for (size_t i = 0; i < kIngressBuffers; i++) {
        Sdu* s = &s_ingress_mem[i]; s->pool = 0; xQueueSend(s_free[0], &s, 0);
    }
    for (size_t i = 0; i < kEgressBuffers; i++) {
        Sdu* s = &s_egress_mem[i]; s->pool = 1; xQueueSend(s_free[1], &s, 0);
    }
    g_ingress = xQueueCreate(kIngressBuffers, sizeof(Sdu*));
    g_egress = xQueueCreate(kIngressBuffers + kEgressBuffers, sizeof(Sdu*));
    s_cmd_q = xQueueCreate(4, sizeof(CmdLine));
    host_register_cmd("loop", cmd_loop);
    host_register_cmd("reset_stats", cmd_reset_stats);
    usb_init();
    xTaskCreatePinnedToCore(rx_task, "host_rx", 4096, nullptr, 12, nullptr, 0);
    xTaskCreatePinnedToCore(tx_task, "host_tx", 4096, nullptr, 8, nullptr, 0);
    xTaskCreatePinnedToCore(cmd_task, "host_cmd", 6144, nullptr, 6, nullptr, 0);
    xTaskCreatePinnedToCore(loop_task, "loop", 2048, nullptr, 7, nullptr, 0);
}
