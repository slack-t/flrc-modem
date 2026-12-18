#include "arq_tx.h"
#include <algorithm>
#include <cstring>
#include "crc32.h"

void ArqTx::reset(uint16_t first_seq) {
    base_ = next_new_ = wseg_ = first_seq;
    woff_ = 0;
    peer_stalled_ = false;
    memset(segs_, 0, sizeof segs_);
    wopen_ = false;
}

// A slot is (re)initialised when the first byte is written into its segment, not
// when the write position reaches it: at that moment it may still hold the base.
void ArqTx::ensure_open() {
    if (!wopen_) { open_segment(wseg_); wopen_ = true; }
}

void ArqTx::open_segment(uint32_t k) {
    Seg& s = seg(k);
    s = Seg{};
    s.first_rec = kSduOffNone;
    memset(buf_ + (k % kSegments) * kDataPayload, 0, kDataPayload);
}

size_t ArqTx::free_bytes() const {
    size_t used = (size_t)(wseg_ - base_) * kDataPayload + woff_;
    return kSegments * kDataPayload - used;
}

void ArqTx::put_byte(uint8_t b) {
    ensure_open();
    buf_[(wseg_ % kSegments) * kDataPayload + woff_] = b;
    if (++woff_ == kDataPayload) {
        woff_ = 0;
        wseg_++;
        wopen_ = false;
    }
}

bool ArqTx::push_sdu(const uint8_t* d, uint16_t n) {
    if (n == 0 || n > 2048) { stats_.sdu_rejected_len++; return false; }
    size_t need = (size_t)n + 6 + (woff_ == kDataPayload - 1 ? 1 : 0);
    if (need > free_bytes()) return false;
    if (woff_ == kDataPayload - 1) put_byte(0);      // keep len from straddling segments
    ensure_open();
    if (seg(wseg_).first_rec == kSduOffNone) seg(wseg_).first_rec = (uint8_t)woff_;
    seg(wseg_).rec_starts++;
    const uint32_t c = crc32(d, n);
    put_byte((uint8_t)n);
    put_byte((uint8_t)(n >> 8));
    for (uint16_t i = 0; i < n; i++) put_byte(d[i]);
    for (int i = 0; i < 4; i++) put_byte((uint8_t)(c >> (8 * i)));
    return true;
}

void ArqTx::emit(uint32_t k, uint8_t* out) {
    DataHdr h{false, (uint16_t)k, seg(k).first_rec};
    encode_data(h, buf_ + (k % kSegments) * kDataPayload, out);
}

void ArqTx::advance_base() {
    while (base_ != next_new_ && seg(base_).acked) base_++;
}

bool ArqTx::next_packet(int64_t now_us, uint32_t frame, uint8_t* out) {
    // Give up on the oldest segment once it is hopeless (never while held: the peer
    // is stalled or not heard, so its failures say nothing about the segment).
    while (!held() && base_ != next_new_) {
        Seg& b = seg(base_);
        bool due = b.needs_retx || frame - b.last_tx_frame >= kRetxFrames;
        if (!((b.tx_count >= kMaxTx && due) || now_us - b.first_tx_us > max_age_us_)) break;
        b.acked = true;
        stats_.abandoned++;
        advance_base();
    }
    // Retransmission: lowest segment that is known lost or unconfirmed for too long.
    for (uint32_t k = base_; k != next_new_; k++) {
        Seg& s = seg(k);
        if (s.acked) continue;
        if (!s.needs_retx && frame - s.last_tx_frame < kRetxFrames) continue;
        emit(k, out);
        s.needs_retx = false;
        s.last_tx_frame = frame;
        if (!held() && s.tx_count < 255) s.tx_count++;
        stats_.tx_retx++;
        return true;
    }
    if (peer_stalled_ || next_new_ - base_ >= kWindow) return false;
    if (next_new_ == wseg_) {
        if (woff_ == 0) return false;                  // nothing queued
        while (woff_ != 0) put_byte(0);                // seal the partial segment
    }
    Seg& s = seg(next_new_);
    emit(next_new_, out);
    s.tx_count = 1;
    s.first_tx_us = now_us;
    s.last_tx_frame = frame;
    next_new_++;
    stats_.tx_new++;
    return true;
}

void ArqTx::on_ack(uint16_t ack_base, const uint8_t sack[16], uint32_t frame) {
    // Map the 16-bit ack onto the absolute segment counter; ignore it if it lies
    // outside what we have sent.
    uint32_t ack = base_ + (uint16_t)(ack_base - (uint16_t)base_);
    if (ack - base_ > next_new_ - base_) return;
    for (uint32_t k = base_; k != ack; k++) {
        if (!seg(k).acked) stats_.seg_acked++;
        seg(k).acked = true;
    }
    uint32_t highest = ack;   // one past the highest segment the peer reports
    for (int i = 0; i < 128; i++) {
        if (!(sack[i / 8] & (1u << (i % 8)))) continue;
        uint32_t k = ack + 1 + (uint32_t)i;
        if (k - base_ >= next_new_ - base_) break;
        if (!seg(k).acked) stats_.seg_acked++;
        seg(k).acked = true;
        highest = k + 1;
    }
    for (uint32_t k = ack; k != highest; k++) {
        Seg& s = seg(k);
        if (!s.acked && s.last_tx_frame <= frame) s.needs_retx = true;
    }
    advance_base();
}

void ArqTx::set_peer_stalled(bool stalled, int64_t now_us) {
    hold(stalled, peer_heard_, switching_, now_us);
}

void ArqTx::set_peer_heard(bool heard, int64_t now_us) { hold(peer_stalled_, heard, switching_, now_us); }

void ArqTx::set_switching(bool on, int64_t now_us) { hold(peer_stalled_, peer_heard_, on, now_us); }

void ArqTx::hold(bool stalled, bool heard, bool switching, int64_t now_us) {
    const bool was_held = held();
    peer_stalled_ = stalled;
    peer_heard_ = heard;
    switching_ = switching;
    if (was_held && !held()) {
        // Released: the limits restart now, attempts made into the void do not count.
        for (uint32_t k = base_; k != next_new_; k++) {
            seg(k).first_tx_us = now_us;
            if (seg(k).tx_count > 1) seg(k).tx_count = 1;
        }
    }
}

uint16_t ArqTx::queue_pkts(uint32_t frame) const {
    uint32_t n = 0;
    for (uint32_t k = base_; k != next_new_; k++) {
        const Seg& s = segs_[k % kSegments];
        if (s.acked) continue;
        // While held (peer stalled or not heard), resending on the timer only burns airtime.
        if (s.needs_retx || (!held() && frame - s.last_tx_frame >= kRetxFrames)) n++;
    }
    n += (wseg_ - next_new_) + (woff_ ? 1 : 0);
    return (uint16_t)(n > 0xFFFF ? 0xFFFF : n);
}

// Byte 0 of the base segment continues a record that started in an acked segment.
bool ArqTx::base_is_orphan_tail() const {
    if (base_ == wseg_ && woff_ == 0) return false;          // buffer empty
    if (base_ == wseg_ && !wopen_) return false;
    return segs_[base_ % kSegments].first_rec != 0;
}

uint32_t ArqTx::queued_sdus() const {
    uint32_t n = base_is_orphan_tail() ? 1 : 0;
    for (uint32_t k = base_; k != wseg_; k++) n += segs_[k % kSegments].rec_starts;
    if (wopen_) n += segs_[wseg_ % kSegments].rec_starts;
    return n;
}

uint32_t ArqTx::rebase(uint16_t first_seq) {
    const uint32_t lost = base_is_orphan_tail() ? 1 : 0;
    // Rotate the ring so the slot of base_ becomes the slot of first_seq; bytes and
    // record offsets stay, only the sequence numbers change.
    const uint32_t r = (base_ - first_seq) % kSegments;
    std::rotate(segs_, segs_ + r, segs_ + kSegments);
    std::rotate(buf_, buf_ + r * kDataPayload, buf_ + sizeof buf_);
    wseg_ = first_seq + (wseg_ - base_);
    base_ = next_new_ = first_seq;
    for (uint32_t k = base_; k != wseg_ + 1; k++) {
        Seg& s = seg(k);
        s.tx_count = 0;
        s.acked = s.needs_retx = false;
        s.last_tx_frame = 0;
        s.first_tx_us = 0;
    }
    peer_stalled_ = false;
    return lost;
}

void ArqTx::set_frame_us(uint32_t frame_us) {
    const int64_t scaled = kMaxAgeUs * (int64_t)frame_us / 20000;
    max_age_us_ = scaled > kMaxAgeUs ? scaled : kMaxAgeUs;
}
