#include "arq_rx.h"
#include <cstring>
#include "crc32.h"

void ArqRx::reset() {
    for (auto& s : slots_) { s.present = false; s.skipped = false; }
    deliver_ = ack_ = poff_ = 0;
    synced_ = in_record_ = pending_ = false;
    rec_len_ = 0;
    rec_got_ = 0;
}

void ArqRx::on_data(const DataHdr& h, const uint8_t* payload) {
    int16_t d = (int16_t)(uint16_t)(h.seq - (uint16_t)ack_);
    if (d < 0) { stats_.rx_dup++; return; }
    uint32_t k = ack_ + (uint32_t)d;
    if ((uint32_t)d >= kWindow || k - deliver_ >= kSlots) { stats_.rx_out_of_window++; return; }
    Slot& s = slot(k);
    if (s.present) { stats_.rx_dup++; return; }
    s.present = true;
    s.skipped = false;
    s.sdu_off = h.sdu_off;
    memcpy(s.data, payload, kDataPayload);
    stats_.rx_seg++;
    while (ack_ - deliver_ < kSlots && slot(ack_).present) ack_++;
}

void ArqRx::on_discard_to(uint16_t seq) {
    int16_t d = (int16_t)(uint16_t)(seq - (uint16_t)ack_);
    if (d <= 0 || (uint32_t)d > kWindow) return;
    uint32_t to = ack_ + (uint32_t)d;
    // Everything before `to` is given up by the sender: missing segments become gaps.
    while (ack_ != to && ack_ - deliver_ < kSlots) {
        Slot& s = slot(ack_);
        if (!s.present) { s.present = true; s.skipped = true; }
        ack_++;
    }
    while (ack_ - deliver_ < kSlots && slot(ack_).present) ack_++;
}

void ArqRx::fill_ack(uint16_t& ack_base, uint8_t sack[16]) const {
    ack_base = (uint16_t)ack_;
    memset(sack, 0, 16);
    for (uint32_t i = 0; i < 128; i++) {
        uint32_t k = ack_ + 1 + i;
        if (k - deliver_ >= kSlots) break;
        const Slot& s = slot(k);
        if (s.present && !s.skipped) sack[i / 8] |= (uint8_t)(1u << (i % 8));
    }
}

void ArqRx::lose_sync(bool count) {
    if (count) stats_.resync++;
    synced_ = false;
    in_record_ = false;
}

void ArqRx::free_segment() {
    Slot& s = slot(deliver_);
    s.present = false;
    s.skipped = false;
    deliver_++;
    poff_ = 0;
}

void ArqRx::pump() {
    for (;;) {
        if (pending_) {
            if (!sink_(ctx_, rec_, rec_len_)) return;
            pending_ = false;
            stats_.sdu_delivered++;
            stats_.bytes_delivered += rec_len_;
        }
        if (deliver_ == ack_) return;               // next segment not here yet
        Slot& s = slot(deliver_);
        if (s.skipped) {                             // abandoned by the sender
            lose_sync(in_record_ || synced_);
            free_segment();
            continue;
        }
        if (!synced_) {
            if (s.sdu_off == kSduOffNone || s.sdu_off >= kDataPayload) { free_segment(); continue; }
            if (poff_ < s.sdu_off) poff_ = s.sdu_off;
            synced_ = true;
            in_record_ = false;
        }
        while (poff_ < kDataPayload && !pending_) {
            if (!in_record_) {
                if (kDataPayload - poff_ < 2) { poff_ = kDataPayload; break; }   // pad byte
                uint16_t len = (uint16_t)(s.data[poff_] | s.data[poff_ + 1] << 8);
                if (len == 0) { poff_ = kDataPayload; break; }                  // padding
                if (len > 2048) { lose_sync(true); poff_ = kDataPayload; break; }
                rec_len_ = len;
                rec_got_ = 0;
                in_record_ = true;
                poff_ += 2;
                continue;
            }
            uint32_t want = rec_len_ + 4u - rec_got_;
            uint32_t have = kDataPayload - poff_;
            uint32_t n = want < have ? want : have;
            memcpy(rec_ + rec_got_, s.data + poff_, n);
            rec_got_ += n;
            poff_ += n;
            if (rec_got_ == rec_len_ + 4u) {
                in_record_ = false;
                uint32_t c = (uint32_t)rec_[rec_len_] | (uint32_t)rec_[rec_len_ + 1] << 8 |
                             (uint32_t)rec_[rec_len_ + 2] << 16 | (uint32_t)rec_[rec_len_ + 3] << 24;
                if (crc32(rec_, rec_len_) != c) {
                    stats_.sdu_crc_fail++;
                    lose_sync(true);
                    poff_ = kDataPayload;
                } else {
                    pending_ = true;
                }
            }
        }
        if (pending_) continue;                      // deliver before leaving this segment
        if (poff_ >= kDataPayload) free_segment();
    }
}

uint32_t ArqRx::restart() {
    pump();
    const SduSink real = sink_;
    void* const real_ctx = ctx_;
    const uint32_t delivered = stats_.sdu_delivered;
    const uint64_t delivered_bytes = stats_.bytes_delivered;
    uint32_t dropped = 0;
    sink_ = [](void* c, const uint8_t*, uint16_t) { ++*static_cast<uint32_t*>(c); return true; };
    ctx_ = &dropped;
    pump();
    stats_.sdu_delivered = delivered;
    stats_.bytes_delivered = delivered_bytes;
    sink_ = real;
    ctx_ = real_ctx;
    reset();
    return dropped;
}
