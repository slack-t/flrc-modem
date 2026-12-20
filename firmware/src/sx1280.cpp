#include "sx1280.h"
#include <cstring>
#include "driver/gpio.h"
#include "esp_timer.h"
#include "host_task.h"
#include "phy_step.h"

namespace {
constexpr int PIN_SCK = 5, PIN_MISO = 3, PIN_MOSI = 6, PIN_NSS = 7, PIN_RST = 8, PIN_BUSY = 36,
              PIN_DIO1 = 9, PIN_RXEN = 21, PIN_TXEN = 10;
constexpr int SPI_HZ = 10 * 1000 * 1000;
constexpr uint32_t BUSY_TIMEOUT_US = 5000;

enum : uint8_t {
    OP_GET_STATUS = 0xC0, OP_WRITE_REG = 0x18, OP_WRITE_BUF = 0x1A, OP_READ_BUF = 0x1B,
    OP_SET_STANDBY = 0x80, OP_SET_TX = 0x83, OP_SET_RX = 0x82, OP_SET_PKT_TYPE = 0x8A,
    OP_SET_RF_FREQ = 0x86, OP_SET_TX_PARAMS = 0x8E, OP_SET_BUF_BASE = 0x8F,
    OP_SET_MOD_PARAMS = 0x8B, OP_SET_PKT_PARAMS = 0x8C, OP_GET_RX_BUF_STATUS = 0x17,
    OP_GET_PKT_STATUS = 0x1D, OP_GET_RSSI_INST = 0x1F, OP_SET_DIO_IRQ = 0x8D, OP_GET_IRQ = 0x15,
    OP_CLR_IRQ = 0x97, OP_SET_REGULATOR = 0x96, OP_SET_AUTO_FS = 0x9E,
};
enum : uint16_t {
    IRQ_TX_DONE = 0x0001, IRQ_RX_DONE = 0x0002, IRQ_SYNC_ERR = 0x0008, IRQ_HDR_ERR = 0x0020,
    IRQ_CRC_ERR = 0x0040, IRQ_TIMEOUT = 0x4000, IRQ_ALL = 0xFFFF,
};
constexpr uint8_t kMaxLen = 127;

// FLRC runs with the radio's whitening off, and long runs of equal bits (zero-filled
// control fields, padding) fail the CRC on air. Every payload byte is XORed with a
// fixed PN9 sequence (x^9 + x^5 + 1, seed 0x1FF) before TX and after RX.
struct Whitening {
    uint8_t seq[kMaxLen];
    constexpr Whitening() : seq() {
        uint16_t lfsr = 0x1FF;
        for (size_t i = 0; i < kMaxLen; i++) {
            uint8_t b = 0;
            for (int k = 0; k < 8; k++) {
                b |= (uint8_t)((lfsr & 1) << k);
                uint16_t fb = (uint16_t)(((lfsr >> 0) ^ (lfsr >> 5)) & 1);
                lfsr = (uint16_t)((lfsr >> 1) | (fb << 8));
            }
            seq[i] = b;
        }
    }
};
constexpr Whitening kWhite;
}  // namespace

void IRAM_ATTR Sx1280::dio1_isr(void* arg) {
    auto* self = static_cast<Sx1280*>(arg);
    BaseType_t woken = pdFALSE;
    if (self->irq_task_) vTaskNotifyGiveFromISR(self->irq_task_, &woken);
    if (woken) portYIELD_FROM_ISR();
}

bool Sx1280::init() {
    gpio_config_t out = {};
    out.pin_bit_mask = 1ULL << PIN_RST;
    out.mode = GPIO_MODE_OUTPUT;
    gpio_config(&out);
    gpio_set_level((gpio_num_t)PIN_RST, 1);
    gpio_config_t in = {};
    in.pin_bit_mask = 1ULL << PIN_BUSY;
    in.mode = GPIO_MODE_INPUT;
    gpio_config(&in);
    gpio_config_t irq = {};
    irq.pin_bit_mask = 1ULL << PIN_DIO1;
    irq.mode = GPIO_MODE_INPUT;
    irq.intr_type = GPIO_INTR_POSEDGE;
    gpio_config(&irq);
    gpio_install_isr_service(0);
    gpio_isr_handler_add((gpio_num_t)PIN_DIO1, dio1_isr, this);

    spi_bus_config_t bus = {};
    bus.mosi_io_num = PIN_MOSI;
    bus.miso_io_num = PIN_MISO;
    bus.sclk_io_num = PIN_SCK;
    bus.quadwp_io_num = -1;
    bus.quadhd_io_num = -1;
    bus.max_transfer_sz = sizeof txb_;
    if (spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) return false;
    spi_device_interface_config_t dev = {};
    dev.clock_speed_hz = SPI_HZ;
    dev.mode = 0;
    dev.spics_io_num = PIN_NSS;
    dev.queue_size = 1;
    return spi_bus_add_device(SPI2_HOST, &dev, &spi_) == ESP_OK;
}

bool Sx1280::wait_busy(uint32_t timeout_us) {
    const int64_t t0 = esp_timer_get_time();
    while (gpio_get_level((gpio_num_t)PIN_BUSY)) {
        if (esp_timer_get_time() - t0 > timeout_us) {
            g_stats.radio_busy_to++;
            busy_fault_ = true;
            return false;
        }
    }
    return true;
}

void Sx1280::xfer(size_t n, bool want_rx) {
    if (!wait_busy(BUSY_TIMEOUT_US)) return;   // caller sees busy_fault_ and recovers
    spi_transaction_t t = {};
    t.length = n * 8;
    t.tx_buffer = txb_;
    t.rx_buffer = want_rx ? rxb_ : nullptr;
    spi_device_polling_transmit(spi_, &t);
}

void Sx1280::cmd(uint8_t op, const uint8_t* p, size_t n) {
    txb_[0] = op;
    if (n) memcpy(txb_ + 1, p, n);
    xfer(n + 1, false);
}

uint16_t Sx1280::get_irq() {
    memset(txb_, 0, 4);
    txb_[0] = OP_GET_IRQ;
    xfer(4, true);
    return (uint16_t)((rxb_[2] << 8) | rxb_[3]);
}

void Sx1280::clr_irq(uint16_t m) {
    const uint8_t p[2] = {(uint8_t)(m >> 8), (uint8_t)m};
    cmd(OP_CLR_IRQ, p, 2);
}

void Sx1280::set_buf_base(uint8_t tx, uint8_t rx) {
    const uint8_t p[2] = {tx, rx};
    cmd(OP_SET_BUF_BASE, p, 2);
}

// In variable-length FLRC the TX length is the PayloadLength packet parameter,
// so it must be rewritten whenever the next packet has a different length.
void Sx1280::set_payload_len(uint8_t len) {
    if (len == pkt_len_) return;
    const uint8_t pp[7] = {
        0x30,        // AGC preamble 16 bits
        0x04,        // 32-bit sync word
        0x10,        // match sync word 1
        0x20,        // variable length
        len,
        0x30,        // CRC 4 bytes
        0x08,        // whitening off
    };
    cmd(OP_SET_PKT_PARAMS, pp, 7);
    pkt_len_ = len;
}

void Sx1280::write_buf(uint8_t off, const uint8_t* d, size_t n) {
    txb_[0] = OP_WRITE_BUF;
    txb_[1] = off;
    for (size_t i = 0; i < n; i++) txb_[2 + i] = d[i] ^ kWhite.seq[i];
    xfer(n + 2, false);
}

uint8_t Sx1280::status() {
    txb_[0] = OP_GET_STATUS;
    xfer(1, true);
    return rxb_[0];
}

void Sx1280::hw_reset() {
    switch_off();
    gpio_set_level((gpio_num_t)PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(2));
    gpio_set_level((gpio_num_t)PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    busy_fault_ = false;
    wait_busy(100000);
}

static uint8_t cr_code(uint8_t cr) {
    switch (cr) {
        case 12: return 0x00;
        case 34: return 0x02;
        case 11: return 0x04;
        default: return 0xFF;
    }
}

bool Sx1280::configure(const RadioConfig& c) {
    if (cr_code(c.cr) == 0xFF || c.power_dbm < -18 || c.power_dbm > 13 || c.freq_mhz < 2400 ||
        c.freq_mhz > 2500)
        return false;
    cfg_ = c;
    return apply_config();
}

bool Sx1280::apply_config() {
    hw_reset();
    standby();       // STDBY_RC
    cmd1(OP_SET_REGULATOR, 0x01);     // DC-DC
    cmd1(OP_SET_PKT_TYPE, 0x03);      // FLRC
    set_freq(cfg_.freq_mhz);
    set_buf_base(0x00, 0x00);
    const uint8_t mp[3] = {phy_step(step_).mod_param1, cr_code(cfg_.cr), 0x20 /* BT 0.5 */};
    cmd(OP_SET_MOD_PARAMS, mp, 3);
    pkt_len_ = 0;
    set_payload_len(kMaxLen);
    // Sync word chosen to avoid erratum 16.4 patterns for CR 1/2 and 3/4.
    const uint8_t sw[4] = {0x7E, 0xC5, 0xA2, 0x3D};
    txb_[0] = OP_WRITE_REG;
    txb_[1] = 0x09;
    txb_[2] = 0xCF;
    memcpy(txb_ + 3, sw, 4);
    xfer(7, false);
    const uint8_t tp[2] = {(uint8_t)(cfg_.power_dbm + 18), 0x00 /* 2 us ramp */};
    cmd(OP_SET_TX_PARAMS, tp, 2);
    const uint16_t m = IRQ_TX_DONE | IRQ_RX_DONE | IRQ_CRC_ERR | IRQ_HDR_ERR | IRQ_SYNC_ERR |
                       IRQ_TIMEOUT;
    const uint8_t ip[8] = {(uint8_t)(m >> 8), (uint8_t)m, (uint8_t)(m >> 8), (uint8_t)m, 0, 0, 0, 0};
    cmd(OP_SET_DIO_IRQ, ip, 8);
    cmd1(OP_SET_AUTO_FS, 0x01);
    clr_irq(IRQ_ALL);
    return !busy_fault_;
}

void Sx1280::set_step(int step) {
    step_ = step < 0 || step >= kStepCount ? kSlowestStep : step;
    standby();
    const uint8_t mp[3] = {phy_step(step_).mod_param1, cr_code(cfg_.cr), 0x20 /* BT 0.5 */};
    cmd(OP_SET_MOD_PARAMS, mp, 3);
    start_rx();
}

void Sx1280::recover() {
    if (in_recover_) return;
    in_recover_ = true;
    g_stats.radio_reset++;
    apply_config();
    start_rx();
    in_recover_ = false;
}

void Sx1280::set_power(int8_t dbm) {
    cfg_.power_dbm = dbm;
    standby();
    const uint8_t tp[2] = {(uint8_t)(dbm + 18), 0x00 /* 2 us ramp */};
    cmd(OP_SET_TX_PARAMS, tp, 2);
    start_rx();
}

void Sx1280::set_freq(uint16_t mhz) {
    cfg_.freq_mhz = mhz;
    const uint32_t f = (uint32_t)((uint64_t)mhz * 1000000ULL * 262144ULL / 52000000ULL);
    const uint8_t fp[3] = {(uint8_t)(f >> 16), (uint8_t)(f >> 8), (uint8_t)f};
    standby();
    cmd(OP_SET_RF_FREQ, fp, 3);
}

// STDBY_RC; on a PA board both switch pins go low, as the board expects when idle.
void Sx1280::standby() {
    cmd1(OP_SET_STANDBY, 0x00);
    switch_off();
}

void Sx1280::switch_off() {
    if (!pa_) return;
    gpio_set_level((gpio_num_t)PIN_RXEN, 0);
    gpio_set_level((gpio_num_t)PIN_TXEN, 0);
}

void Sx1280::set_pa(bool on) {
    if (!on) {
        if (pa_) {                                  // was a PA board: release the pins
            gpio_reset_pin((gpio_num_t)PIN_RXEN);
            gpio_reset_pin((gpio_num_t)PIN_TXEN);
        }
        pa_ = false;
        return;
    }
    pa_ = true;
    gpio_config_t out = {};
    out.pin_bit_mask = (1ULL << PIN_RXEN) | (1ULL << PIN_TXEN);
    out.mode = GPIO_MODE_OUTPUT;
    gpio_config(&out);
    switch_off();                                   // start_rx/tx_burst raise the right one
}

void Sx1280::start_rx() {
    if (pa_) {
        gpio_set_level((gpio_num_t)PIN_TXEN, 0);
        gpio_set_level((gpio_num_t)PIN_RXEN, 1);
    }
    set_payload_len(kMaxLen);
    set_buf_base(0x00, 0x00);
    clr_irq(IRQ_ALL);
    const uint8_t p[3] = {0x02, 0xFF, 0xFF};  // continuous
    cmd(OP_SET_RX, p, 3);
    busy_since_ = 0;
    if (busy_fault_ && !in_recover_) recover();
}

size_t Sx1280::tx_burst(const uint8_t* const* pkts, const uint8_t* lens, size_t n) {
    if (n == 0) return 0;
    standby();  // leave continuous RX
    if (pa_) {
        gpio_set_level((gpio_num_t)PIN_RXEN, 0);
        gpio_set_level((gpio_num_t)PIN_TXEN, 1);
    }
    clr_irq(IRQ_ALL);
    uint8_t cur = 0x00;
    write_buf(cur, pkts[0], lens[0]);
    size_t sent = 0;
    for (size_t i = 0; i < n && !busy_fault_; i++) {
        set_payload_len(lens[i]);
        set_buf_base(cur, 0x00);
        const uint8_t tp[3] = {0x02, 0x00, 20};  // 20 ms safety timeout
        cmd(OP_SET_TX, tp, 3);
        // Write the next packet into the other half while this one is on air.
        if (i + 1 < n) write_buf(cur ^ 0x80, pkts[i + 1], lens[i + 1]);
        const int64_t t0 = esp_timer_get_time();
        while (!gpio_get_level((gpio_num_t)PIN_DIO1)) {
            if (esp_timer_get_time() - t0 > 25000) break;
        }
        uint16_t irq = get_irq();
        clr_irq(IRQ_ALL);
        if (!(irq & IRQ_TX_DONE)) {
            // The chip did not send: it has lost its configuration (silent reset,
            // sleep) or hung. BUSY may look fine, so this is the only sign.
            g_stats.radio_txfail++;
            recover();
            return sent;
        }
        sent++;
        g_stats.radio_tx++;
        cur ^= 0x80;
    }
    start_rx();
    return sent;
}

bool Sx1280::read_rx(RxPacket& out) {
    if (busy_fault_) { recover(); return false; }
    // Erratum 16.1: BUSY can stick high in continuous RX under heavy traffic.
    if (gpio_get_level((gpio_num_t)PIN_BUSY)) {
        int64_t now = esp_timer_get_time();
        if (!busy_since_) busy_since_ = now;
        else if (now - busy_since_ > BUSY_TIMEOUT_US) { g_stats.radio_busy_to++; recover(); }
        return false;
    }
    busy_since_ = 0;
    if (!gpio_get_level((gpio_num_t)PIN_DIO1)) {
        // Idle: make sure the chip is still in RX (status bits 7:5 = 0x5). A chip that
        // reset itself sits in STDBY_RC with BUSY low and never raises DIO1 again.
        int64_t now = esp_timer_get_time();
        if (now - last_mode_check_ > kModeCheckUs) {
            last_mode_check_ = now;
            if (((status() >> 5) & 0x7) != 0x5) {
                g_stats.radio_mode_err++;
                recover();
            }
        }
        return false;
    }
    out.t_us = esp_timer_get_time();
    uint16_t irq = get_irq();
    clr_irq(IRQ_ALL);
    if (!(irq & IRQ_RX_DONE)) return false;
    if (irq & (IRQ_CRC_ERR | IRQ_HDR_ERR)) {      // erratum 16.3: RxDone also on bad CRC
        g_stats.radio_crc++;
        out.len = 0;
        out.crc_ok = false;
        out.rssi = pkt_rssi();                     // a strong corrupted packet points to interference
        return true;
    }
    memset(txb_, 0, 4);
    txb_[0] = OP_GET_RX_BUF_STATUS;
    xfer(4, true);
    uint8_t len = rxb_[2], start = rxb_[3];
    if (len > kMaxLen) len = kMaxLen;
    memset(txb_, 0, len + 3);
    txb_[0] = OP_READ_BUF;
    txb_[1] = start;
    xfer(len + 3, true);
    for (uint8_t i = 0; i < len; i++) out.data[i] = rxb_[3 + i] ^ kWhite.seq[i];
    out.len = len;
    out.crc_ok = true;
    out.rssi = pkt_rssi();
    g_stats.radio_rx++;
    return !busy_fault_;
}

int8_t Sx1280::offset_rssi(int raw) const {
    const int v = raw - rssi_offset_.load();
    return (int8_t)(v < -127 ? -127 : (v > 0 ? 0 : v));
}

int8_t Sx1280::pkt_rssi() {
    memset(txb_, 0, 7);
    txb_[0] = OP_GET_PKT_STATUS;
    xfer(7, true);
    return offset_rssi(-(int)rxb_[3] / 2);
}

int8_t Sx1280::noise_rssi() {
    memset(txb_, 0, 3);
    txb_[0] = OP_GET_RSSI_INST;
    xfer(3, true);
    return offset_rssi(-(int)rxb_[2] / 2);
}
