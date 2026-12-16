#pragma once
#include <cstdint>

// kbps of a growing byte counter, recomputed once per full second of samples.
// A counter that goes backwards (its owner was rebuilt) restarts the window.
class RateMeter {
public:
    void sample(uint64_t total, int64_t now_us) {
        if (!started_ || total < base_) {
            if (started_) kbps_ = 0;
            started_ = true;
            base_ = total;
            t0_ = now_us;
            return;
        }
        const int64_t dt = now_us - t0_;
        if (dt < 1000000) return;
        kbps_ = (uint32_t)((total - base_) * 8ull * 1000ull / (uint64_t)dt);
        base_ = total;
        t0_ = now_us;
    }
    uint32_t kbps() const { return kbps_; }

private:
    bool started_ = false;
    uint64_t base_ = 0;
    int64_t t0_ = 0;
    uint32_t kbps_ = 0;
};
