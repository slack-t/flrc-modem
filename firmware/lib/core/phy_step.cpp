#include "phy_step.h"

namespace {
const PhyStep kSteps[kStepCount] = {
    {0x45, 1300, 975, -100, 10, 0, 1200, 1360, 650, 20000},
    {0x86, 650, 488, -103, 10, -3, 600, 2720, 1300, 40000},
    {0xAA, 520, 390, -104, 10, -3, 600, 3400, 1625, 50000},
    {0xC7, 325, 244, -106, 10, -6, 300, 5440, 2600, 80000},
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
