#pragma once
#include <cstdint>
#include "mac.h"

// The link-wide rate ladder: FLRC, coding rate 3/4 on every step. Step 0 is the
// fastest; the slowest step is used for rendezvous and after a lost link.
// Sensitivities: SX1280 DS rev 3.3, Table 6-5 (PER 1 %). Airtimes, noise offsets and
// req_snr are bench-measured (phy_step.cpp).
struct PhyStep {
    uint8_t mod_param1;       // SetModulationParams byte 1 (FLRC_BR_x_BW_y)
    uint16_t raw_kbaud;
    uint16_t coded_kbps;
    int8_t sens_dbm;
    int8_t req_snr_db;        // signal above the chip's noise reading needed for ~1 % PER
    int8_t noise_off_db;      // noise reading at this step relative to step 0
    uint16_t rx_bw_khz;
    uint32_t data_pkt_us, ctrl_pkt_us, frame_us;
};

constexpr int kStepCount = 4;
constexpr int kSlowestStep = kStepCount - 1;

// Out-of-range steps give the slowest step.
const PhyStep& phy_step(int step);
// MAC timing for a step: the frame grows as the rate falls so it carries the same
// number of data packets; timeouts scale with the frame.
MacTiming timing_for_step(int step, uint32_t prop_us);
