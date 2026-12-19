#include "phy_step.h"

namespace {
const PhyStep kSteps[kStepCount] = {
    // Bench 2026-12-18 (hil/results/2026-12-18-rate.md): airtimes are the measured
    // rtest period + 5 % (step 0 keeps its long-validated 1360/750); noise offsets are
    // the measured quiet readings relative to step 0. A quiet channel reads at about
    // the sensitivity, so req_snr is 0: the margin only shrinks when noise rises.
    // Control airtimes (53 B measured) gained 2 B of packet CRC on 2026-12-19, estimated
    // from the measured per-byte slope (data − control) / 74 B; not re-measured.
    {0x45, 1300, 975, -100, 0, 0, 1200, 1360, 770, 20000},
    {0x86, 650, 488, -103, 0, -5, 600, 2633, 1191, 40000},
    {0xAA, 520, 390, -104, 0, -6, 600, 3238, 1436, 50000},
    {0xC7, 325, 244, -106, 0, -9, 300, 5054, 2171, 80000},
};
uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
}  // namespace

const PhyStep& phy_step(int step) {
    if (step < 0 || step >= kStepCount) step = kSlowestStep;
    return kSteps[step];
}

MacTiming timing_for_step(int step, uint32_t prop_us) {
    const PhyStep& s = phy_step(step);
    MacTiming t;
    t.data_pkt_us = s.data_pkt_us;
    t.ctrl_pkt_us = s.ctrl_pkt_us;
    t.max_frame_us = s.frame_us;
    t.idle_cadence_us = max_u32(50000, 2 * s.frame_us);
    t.slave_sync_timeout_us = 10 * s.frame_us;
    t.peer_heard_us = 3 * t.idle_cadence_us;
    t.link_down_us = max_u32(1000000, t.slave_sync_timeout_us * 5 / 2);
    t.rendezvous_after_us = max_u32(3000000, t.link_down_us + 1000000);
    t.prop_us = prop_us;
    return t;
}
