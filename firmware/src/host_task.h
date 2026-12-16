#pragma once
#include <cstddef>
#include <cstdint>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "hostlink.h"
#include "stats.h"

constexpr size_t kSduMax = 2048;
constexpr size_t kIngressBuffers = 32;   // one credit per buffer
constexpr size_t kEgressBuffers = 16;

struct Sdu {
    uint16_t len;
    uint8_t pool;  // 0 = ingress (credit-bearing), 1 = egress
    uint8_t data[kSduMax];
};

extern QueueHandle_t g_ingress;  // host -> link, Sdu*
extern QueueHandle_t g_egress;   // link -> host, Sdu*
extern Stats g_stats;

Sdu* sdu_alloc_egress();          // nullptr when the egress pool is empty
void sdu_free(Sdu* s);            // freeing an ingress buffer earns the host a credit

void host_send(FrameType t, const uint8_t* p, size_t n);   // thread-safe
void host_sendf(FrameType t, const char* fmt, ...);         // printf-style text frame

// Command handlers write a one-line reply ("OK ..." / "ERR ...") into `reply`.
using CmdFn = void (*)(int argc, char** argv, char* reply, size_t cap);
void host_register_cmd(const char* name, CmdFn fn);
void host_set_identity(const char* role, uint16_t session);
// Extra "key=value" text appended to STATS replies (e.g. by the link layer).
using StatsExtraFn = size_t (*)(char* out, size_t cap);
void host_set_stats_extra(StatsExtraFn fn);

bool host_loop_mode();           // loopback test mode: the link must not consume ingress

void host_start();
