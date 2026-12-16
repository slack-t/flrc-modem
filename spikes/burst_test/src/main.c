// THROWAWAY SPIKE: raw SX1280 FLRC burst test for the Lilygo T3S3.
//
// Measures, per FLRC mode, how fast packets can be sent back to back and how
// many arrive intact. Talks to the SX1280 directly over SPI (no RadioLib).
// Driven by line commands over the USB-Serial-JTAG console:
//
//   cfg <br_kbps> <cr:12|34|11> <pwr_dbm> <sync:0|1>   configure radio
//   tx <count> <db:0|1>        send <count> 127-byte packets back to back
//                               (db=1: double-buffer, write next packet during TX)
//   rx <cont|single>           receive until the next command; prints a
//                               SUMMARY line after each burst
//   spi <mhz>                  change SPI clock
//   ping                       -> PONG

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define PIN_SCK  5
#define PIN_MISO 3
#define PIN_MOSI 6
#define PIN_NSS  7
#define PIN_RST  8
#define PIN_BUSY 36
#define PIN_DIO1 9

#define OP_GET_STATUS        0xC0
#define OP_WRITE_REG         0x18
#define OP_WRITE_BUF         0x1A
#define OP_READ_BUF          0x1B
#define OP_SET_STANDBY       0x80
#define OP_SET_TX            0x83
#define OP_SET_RX            0x82
#define OP_SET_PKT_TYPE      0x8A
#define OP_SET_RF_FREQ       0x86
#define OP_SET_TX_PARAMS     0x8E
#define OP_SET_BUF_BASE      0x8F
#define OP_SET_MOD_PARAMS    0x8B
#define OP_SET_PKT_PARAMS    0x8C
#define OP_GET_RX_BUF_STATUS 0x17
#define OP_GET_PKT_STATUS    0x1D
#define OP_SET_DIO_IRQ       0x8D
#define OP_GET_IRQ           0x15
#define OP_CLR_IRQ           0x97
#define OP_SET_REGULATOR     0x96
#define OP_SET_AUTO_FS       0x9E

#define IRQ_TX_DONE  0x0001
#define IRQ_RX_DONE  0x0002
#define IRQ_SYNC_ERR 0x0008
#define IRQ_HDR_ERR  0x0020
#define IRQ_CRC_ERR  0x0040
#define IRQ_TIMEOUT  0x4000
#define IRQ_ALL      0xFFFF

#define PKT_LEN 127
#define MAGIC0 'F'
#define MAGIC1 'L'

static spi_device_handle_t s_spi;
static uint32_t s_busy_timeouts;
static uint8_t s_txb[PKT_LEN + 8];
static uint8_t s_rxb[PKT_LEN + 8];

// Current radio config, kept so RX can re-init after a stuck-BUSY event.
static int s_br = 1300, s_cr = 34, s_pwr = -18, s_sync = 1, s_freq = 2480;
static int s_pre_bits = 16;  // AGC preamble: 8..32 in steps of 4
static int s_gap_us = 0;     // extra idle time inserted before each TX
// T3S3 SX1280 *PA* variant: external RF switch (LilyGO utilities.h).
#define PIN_RXEN 21
#define PIN_TXEN 10
static bool s_rfsw = false;

static void rfsw_tx(void) {
    if (!s_rfsw) return;
    gpio_set_level(PIN_RXEN, 0);
    gpio_set_level(PIN_TXEN, 1);
}

static void rfsw_rx(void) {
    if (!s_rfsw) return;
    gpio_set_level(PIN_TXEN, 0);
    gpio_set_level(PIN_RXEN, 1);
}

// ── SPI / SX1280 primitives ─────────────────────────────────────────────────
static bool wait_busy(uint32_t timeout_us) {
    const int64_t t0 = esp_timer_get_time();
    while (gpio_get_level(PIN_BUSY)) {
        if (esp_timer_get_time() - t0 > timeout_us) {
            s_busy_timeouts++;
            return false;
        }
    }
    return true;
}

static void xfer(size_t n, bool want_rx) {
    wait_busy(20000);
    spi_transaction_t t = {
        .length = n * 8,
        .tx_buffer = s_txb,
        .rx_buffer = want_rx ? s_rxb : NULL,
    };
    spi_device_polling_transmit(s_spi, &t);
}

static void cmd(uint8_t op, const uint8_t* p, size_t n) {
    s_txb[0] = op;
    if (n) memcpy(s_txb + 1, p, n);
    xfer(n + 1, false);
}

static void cmd1(uint8_t op, uint8_t a) { cmd(op, &a, 1); }

static uint16_t get_irq(void) {
    memset(s_txb, 0, 4);
    s_txb[0] = OP_GET_IRQ;
    xfer(4, true);
    return (uint16_t)((s_rxb[2] << 8) | s_rxb[3]);
}

static void clr_irq(uint16_t m) {
    const uint8_t p[2] = {(uint8_t)(m >> 8), (uint8_t)m};
    cmd(OP_CLR_IRQ, p, 2);
}

static void write_reg(uint16_t addr, const uint8_t* d, size_t n) {
    s_txb[0] = OP_WRITE_REG;
    s_txb[1] = (uint8_t)(addr >> 8);
    s_txb[2] = (uint8_t)addr;
    memcpy(s_txb + 3, d, n);
    xfer(n + 3, false);
}

static void write_buf(uint8_t off, const uint8_t* d, size_t n) {
    s_txb[0] = OP_WRITE_BUF;
    s_txb[1] = off;
    memcpy(s_txb + 2, d, n);
    xfer(n + 2, false);
}

static void read_buf(uint8_t off, uint8_t* out, size_t n) {
    memset(s_txb, 0, n + 3);
    s_txb[0] = OP_READ_BUF;
    s_txb[1] = off;
    xfer(n + 3, true);
    memcpy(out, s_rxb + 3, n);
}

static void get_rx_buf_status(uint8_t* len, uint8_t* start) {
    memset(s_txb, 0, 4);
    s_txb[0] = OP_GET_RX_BUF_STATUS;
    xfer(4, true);
    *len = s_rxb[2];
    *start = s_rxb[3];
}

static int get_rssi_sync(void) {
    memset(s_txb, 0, 7);
    s_txb[0] = OP_GET_PKT_STATUS;
    xfer(7, true);
    return -(int)s_rxb[3] / 2;  // FLRC: packetStatus[1] = rssiSync
}

static uint8_t get_status(void) {
    s_txb[0] = OP_GET_STATUS;
    xfer(1, true);
    return s_rxb[0];
}

static void set_tx_timeout_ms(uint16_t ms) {
    const uint8_t p[3] = {0x02 /* 1 ms base */, (uint8_t)(ms >> 8), (uint8_t)ms};
    cmd(OP_SET_TX, p, 3);
}

static void set_rx(bool continuous) {
    const uint16_t c = continuous ? 0xFFFF : 0x0000;
    const uint8_t p[3] = {0x02, (uint8_t)(c >> 8), (uint8_t)c};
    cmd(OP_SET_RX, p, 3);
}

static void set_buf_base(uint8_t tx, uint8_t rx) {
    const uint8_t p[2] = {tx, rx};
    cmd(OP_SET_BUF_BASE, p, 2);
}

static void spi_setup(int mhz) {
    if (s_spi) spi_bus_remove_device(s_spi);
    spi_device_interface_config_t dev = {
        .clock_speed_hz = mhz * 1000 * 1000,
        .mode = 0,
        .spics_io_num = PIN_NSS,
        .queue_size = 1,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dev, &s_spi));
}

static void radio_reset(void) {
    gpio_set_level(PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(2));
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    wait_busy(100000);
}

static uint8_t br_code(int kbps) {
    switch (kbps) {
        case 1300: return 0x45;
        case 1040: return 0x69;
        case 650:  return 0x86;
        case 520:  return 0xAA;
        case 325:  return 0xC7;
        case 260:  return 0xEB;
        default:   return 0;
    }
}

static int cr_code(int cr) {
    switch (cr) {
        case 12: return 0x00;
        case 34: return 0x02;
        case 11: return 0x04;
        default: return -1;
    }
}

static bool radio_config(int br, int cr, int pwr, int sync) {
    const uint8_t brc = br_code(br);
    const int crc = cr_code(cr);
    if (!brc || crc < 0 || pwr < -18 || pwr > 13) return false;
    s_br = br; s_cr = cr; s_pwr = pwr; s_sync = sync;

    radio_reset();
    cmd1(OP_SET_STANDBY, 0x00);       // STDBY_RC
    cmd1(OP_SET_REGULATOR, 0x01);     // DC-DC
    cmd1(OP_SET_PKT_TYPE, 0x03);      // FLRC
    const uint32_t f = (uint32_t)((uint64_t)s_freq * 1000000ULL * 262144ULL / 52000000ULL);
    const uint8_t fp[3] = {(uint8_t)(f >> 16), (uint8_t)(f >> 8), (uint8_t)f};
    cmd(OP_SET_RF_FREQ, fp, 3);
    set_buf_base(0x00, 0x00);
    const uint8_t mp[3] = {brc, (uint8_t)crc, 0x20 /* BT 0.5 */};
    cmd(OP_SET_MOD_PARAMS, mp, 3);
    const uint8_t pp[7] = {
        (uint8_t)(((s_pre_bits / 4) - 1) << 4),  // AGC preamble length
        (uint8_t)(sync ? 0x04 : 0x00),  // 32-bit sync word or none
        (uint8_t)(sync ? 0x10 : 0x00),  // match sync word 1
        0x20,                       // variable length
        PKT_LEN,                    // max payload
        0x10,                       // CRC 2 bytes
        0x08,                       // whitening disabled (required for FLRC)
    };
    cmd(OP_SET_PKT_PARAMS, pp, 7);
    if (sync) {
        // Avoids erratum 16.4 forbidden patterns for CR 1/2 and 3/4.
        const uint8_t sw[4] = {0x7E, 0xC5, 0xA2, 0x3D};
        write_reg(0x09CF, sw, 4);
    }
    const uint8_t tp[2] = {(uint8_t)(pwr + 18), 0x00 /* 2 us ramp */};
    cmd(OP_SET_TX_PARAMS, tp, 2);
    const uint16_t m = IRQ_TX_DONE | IRQ_RX_DONE | IRQ_CRC_ERR | IRQ_HDR_ERR |
                       IRQ_SYNC_ERR | IRQ_TIMEOUT;
    const uint8_t ip[8] = {(uint8_t)(m >> 8), (uint8_t)m, (uint8_t)(m >> 8), (uint8_t)m,
                           0, 0, 0, 0};
    cmd(OP_SET_DIO_IRQ, ip, 8);
    cmd1(OP_SET_AUTO_FS, 0x01);       // stay in FS after TX/RX: faster turnaround
    clr_irq(IRQ_ALL);
    return true;
}

// ── Console ────────────────────────────────────────────────────────────────
static char s_line[128];
static int s_line_len;

// Non-blocking: returns true once a full line is in s_line.
static bool poll_line(void) {
    uint8_t c;
    while (usb_serial_jtag_read_bytes(&c, 1, 0) == 1) {
        if (c == '\r' || c == '\n') {
            if (s_line_len == 0) continue;
            s_line[s_line_len] = 0;
            s_line_len = 0;
            return true;
        }
        if (s_line_len < (int)sizeof(s_line) - 1) s_line[s_line_len++] = (char)c;
    }
    return false;
}

// ── Test payload ─────────────────────────────────────────────────────────────
static void build_pkt(uint8_t* p, uint32_t seq, uint16_t burst) {
    p[0] = MAGIC0;
    p[1] = MAGIC1;
    memcpy(p + 2, &seq, 4);
    memcpy(p + 6, &burst, 2);
    for (int i = 8; i < PKT_LEN; ++i) p[i] = (uint8_t)(seq * 7u + (uint32_t)i);
}

static bool check_pkt(const uint8_t* p, uint8_t len, uint32_t* seq, uint16_t* burst) {
    if (len != PKT_LEN || p[0] != MAGIC0 || p[1] != MAGIC1) return false;
    memcpy(seq, p + 2, 4);
    memcpy(burst, p + 6, 2);
    for (int i = 8; i < PKT_LEN; ++i) {
        if (p[i] != (uint8_t)(*seq * 7u + (uint32_t)i)) return false;
    }
    return true;
}

// ── TX test ──────────────────────────────────────────────────────────────────
static void run_tx(int count, bool db) {
    static uint8_t pkt[PKT_LEN];
    const uint16_t burst = (uint16_t)esp_timer_get_time();
    int64_t toa_sum = 0, gap_sum = 0, t_prev_done = 0;
    int errs = 0;
    uint8_t cur = 0x00;
    s_busy_timeouts = 0;

    rfsw_tx();
    const int64_t t_start = esp_timer_get_time();
    if (db) {
        build_pkt(pkt, 0, burst);
        write_buf(0x00, pkt, PKT_LEN);
    }
    for (int i = 0; i < count; ++i) {
        if (db) {
            set_buf_base(cur, 0x00);
        } else {
            build_pkt(pkt, (uint32_t)i, burst);
            write_buf(0x00, pkt, PKT_LEN);
        }
        if (s_gap_us > 0) {
            const int64_t until = esp_timer_get_time() + s_gap_us;
            while (esp_timer_get_time() < until) {
            }
        }
        set_tx_timeout_ms(20);
        const int64_t t_tx = esp_timer_get_time();
        if (i > 0) gap_sum += t_tx - t_prev_done;
        if (db && i + 1 < count) {
            // Write the next packet into the other buffer half while this one is on air.
            build_pkt(pkt, (uint32_t)(i + 1), burst);
            write_buf(cur ^ 0x80, pkt, PKT_LEN);
        }
        while (!gpio_get_level(PIN_DIO1)) {
            if (esp_timer_get_time() - t_tx > 30000) break;
        }
        const int64_t t_done = esp_timer_get_time();
        const uint16_t irq = get_irq();
        clr_irq(IRQ_ALL);
        if (!(irq & IRQ_TX_DONE)) errs++;
        toa_sum += t_done - t_tx;
        t_prev_done = t_done;
        cur ^= 0x80;
    }
    const int64_t total = esp_timer_get_time() - t_start;
    rfsw_rx();
    printf("TXDONE n=%d db=%d br=%d cr=%d us=%lld period_us=%.1f txwait_us=%.1f gap_us=%.1f "
           "kbps=%.1f txerr=%d busyTO=%lu\n",
           count, db ? 1 : 0, s_br, s_cr, (long long)total, (double)total / count,
           (double)toa_sum / count, count > 1 ? (double)gap_sum / (count - 1) : 0.0,
           (double)count * PKT_LEN * 8.0 * 1000.0 / (double)total, errs,
           (unsigned long)s_busy_timeouts);
    fflush(stdout);
}

// ── RX test ──────────────────────────────────────────────────────────────────
typedef struct {
    uint32_t ok, crc, bad, missing, dup, other_irq;
    uint32_t first_seq, last_seq, expected;
    int64_t t_first, t_last;
    int64_t rssi_sum;
    uint32_t rssi_n;
    uint16_t burst;
    bool active;
} RxStats;

static void rx_summary(RxStats* s, bool single) {
    const int64_t span = s->t_last - s->t_first;
    printf("SUMMARY mode=%s br=%d cr=%d sync=%d ok=%lu crc=%lu bad=%lu missing=%lu dup=%lu "
           "other=%lu seq=%lu..%lu span_us=%lld kbps=%.1f rssi=%.1f busyTO=%lu\n",
           single ? "single" : "cont", s_br, s_cr, s_sync, (unsigned long)s->ok,
           (unsigned long)s->crc, (unsigned long)s->bad, (unsigned long)s->missing,
           (unsigned long)s->dup, (unsigned long)s->other_irq, (unsigned long)s->first_seq,
           (unsigned long)s->last_seq, (long long)span,
           span > 0 ? (double)s->ok * PKT_LEN * 8.0 * 1000.0 / (double)span : 0.0,
           s->rssi_n ? (double)s->rssi_sum / s->rssi_n : 0.0, (unsigned long)s_busy_timeouts);
    fflush(stdout);
    memset(s, 0, sizeof(*s));
}

static void run_rx(bool continuous) {
    static uint8_t buf[PKT_LEN + 1];
    RxStats s;
    memset(&s, 0, sizeof(s));
    s_busy_timeouts = 0;
    clr_irq(IRQ_ALL);
    rfsw_rx();
    set_rx(continuous);
    printf("OK rx %s rfsw=%d\n", continuous ? "cont" : "single", s_rfsw ? 1 : 0);
    fflush(stdout);
    int64_t busy_since = 0;

    for (;;) {
        if (poll_line()) {
            if (s.active) rx_summary(&s, !continuous);
            return;  // caller handles the new command in s_line
        }
        const int64_t now = esp_timer_get_time();

        // Erratum 16.1: continuous RX can leave BUSY stuck high under heavy traffic.
        if (gpio_get_level(PIN_BUSY)) {
            if (!busy_since) busy_since = now;
            if (now - busy_since > 50000) {
                printf("BUSY_STUCK at ok=%lu -> reinit\n", (unsigned long)s.ok);
                fflush(stdout);
                radio_config(s_br, s_cr, s_pwr, s_sync);
                set_rx(continuous);
                busy_since = 0;
            }
            continue;
        }
        busy_since = 0;

        if (s.active && now - s.t_last > 1000000) rx_summary(&s, !continuous);
        if (!gpio_get_level(PIN_DIO1)) continue;

        const uint16_t irq = get_irq();
        clr_irq(IRQ_ALL);
        if (irq & IRQ_RX_DONE) {
            const int64_t t = esp_timer_get_time();
            if (irq & IRQ_CRC_ERR) {
                s.crc++;  // erratum 16.3: RxDone fires on bad CRC too
            } else {
                uint8_t len = 0, start = 0;
                get_rx_buf_status(&len, &start);
                if (len > PKT_LEN) len = PKT_LEN;
                read_buf(start, buf, len);
                uint32_t seq = 0;
                uint16_t burst = 0;
                if (!check_pkt(buf, len, &seq, &burst)) {
                    s.bad++;
                } else {
                    if (!s.active || burst != s.burst) {
                        if (s.active) rx_summary(&s, !continuous);
                        s.active = true;
                        s.burst = burst;
                        s.first_seq = seq;
                        s.expected = seq;
                        s.t_first = t;
                    }
                    if (seq == s.expected) {
                        s.expected = seq + 1;
                    } else if (seq > s.expected) {
                        s.missing += seq - s.expected;
                        s.expected = seq + 1;
                    } else {
                        s.dup++;
                    }
                    s.ok++;
                    s.last_seq = seq;
                    s.t_last = t;
                    if ((s.ok & 31u) == 1u) {
                        s.rssi_sum += get_rssi_sync();
                        s.rssi_n++;
                    }
                }
            }
        } else if (irq) {
            s.other_irq++;
        }
        if (!continuous) set_rx(false);
    }
}

// ── Main loop ───────────────────────────────────────────────────────────────
static void handle_line(void) {
    char* argv[8];
    int argc = 0;
    for (char* tok = strtok(s_line, " "); tok && argc < 8; tok = strtok(NULL, " ")) argv[argc++] = tok;
    if (argc == 0) return;

    if (!strcmp(argv[0], "ping")) {
        printf("PONG status=0x%02x\n", get_status());
    } else if (!strcmp(argv[0], "cfg") && (argc == 5 || argc == 6)) {
        if (argc == 6) s_freq = atoi(argv[5]);
        const bool ok = radio_config(atoi(argv[1]), atoi(argv[2]), atoi(argv[3]), atoi(argv[4]));
        printf(ok ? "OK cfg br=%d cr=%d pwr=%d sync=%d freq=%d status=0x%02x\n" : "ERR cfg\n",
               s_br, s_cr, s_pwr, s_sync, s_freq, get_status());
    } else if (!strcmp(argv[0], "pre") && argc == 2) {
        const int b = atoi(argv[1]);
        if (b >= 8 && b <= 32 && b % 4 == 0) s_pre_bits = b;
        printf("OK pre %d (applies on next cfg)\n", s_pre_bits);
    } else if (!strcmp(argv[0], "rfsw") && argc == 2) {
        s_rfsw = atoi(argv[1]) != 0;
        if (s_rfsw) {
            gpio_config_t sw = {.pin_bit_mask = (1ULL << PIN_RXEN) | (1ULL << PIN_TXEN),
                                .mode = GPIO_MODE_OUTPUT};
            gpio_config(&sw);
            rfsw_rx();
        } else {
            gpio_reset_pin(PIN_RXEN);
            gpio_reset_pin(PIN_TXEN);
        }
        printf("OK rfsw %d\n", s_rfsw ? 1 : 0);
    } else if (!strcmp(argv[0], "gap") && argc == 2) {
        s_gap_us = atoi(argv[1]);
        printf("OK gap %d us\n", s_gap_us);
    } else if (!strcmp(argv[0], "spi") && argc == 2) {
        spi_setup(atoi(argv[1]));
        printf("OK spi %d MHz\n", atoi(argv[1]));
    } else if (!strcmp(argv[0], "tx") && argc == 3) {
        run_tx(atoi(argv[1]), atoi(argv[2]) != 0);
    } else if (!strcmp(argv[0], "rx") && argc == 2) {
        // run_rx returns when a new line arrives; handle it immediately.
        run_rx(strcmp(argv[1], "single") != 0);
        fflush(stdout);
        handle_line();
        return;
    } else {
        printf("ERR unknown\n");
    }
    fflush(stdout);
}

static void test_task(void* arg) {
    (void)arg;
    radio_config(s_br, s_cr, s_pwr, s_sync);
    printf("READY status=0x%02x\n", get_status());
    fflush(stdout);
    for (;;) {
        if (poll_line()) {
            handle_line();
        } else {
            vTaskDelay(1);
        }
    }
}

void app_main(void) {
    usb_serial_jtag_driver_config_t ucfg = {.rx_buffer_size = 1024, .tx_buffer_size = 4096};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&ucfg));
    usb_serial_jtag_vfs_use_driver();

    gpio_config_t out = {.pin_bit_mask = 1ULL << PIN_RST, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&out);
    gpio_config_t in = {.pin_bit_mask = (1ULL << PIN_BUSY) | (1ULL << PIN_DIO1),
                        .mode = GPIO_MODE_INPUT};
    gpio_config(&in);
    gpio_set_level(PIN_RST, 1);

    spi_bus_config_t bus = {
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = PIN_MISO,
        .sclk_io_num = PIN_SCK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 300,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    spi_setup(10);

    xTaskCreatePinnedToCore(test_task, "test", 8192, NULL, 5, NULL, 1);
}
