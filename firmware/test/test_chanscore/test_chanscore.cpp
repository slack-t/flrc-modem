#include <unity.h>
#include "chanlist.h"
#include "chanscore.h"

static uint64_t chan_bit_mask(uint16_t mhz) { return 1ULL << chan_bit(mhz); }

void setUp() {}
void tearDown() {}

namespace {
constexpr int64_t kS = 1000000;

void survey_all(ChanScores& c, int end, int step, int8_t dbm, int64_t now) {
    for (uint16_t f = 2402; f <= 2480; f += 2) c.on_survey(f, end, step, dbm, dbm, now);
}
}  // namespace

static void test_interference_penalty_decays_half_life_5min() {
    ChanScores c(2460);
    survey_all(c, 0, 0, -100, 0);
    survey_all(c, 1, 0, -100, 0);
    float base = c.score(2420, 0, 0);
    c.on_interference(2420, 0);
    TEST_ASSERT_FLOAT_WITHIN(0.1f, base + 10, c.score(2420, 0, 0));
    TEST_ASSERT_FLOAT_WITHIN(0.2f, base + 5, c.score(2420, 0, 300 * kS));
    TEST_ASSERT_FLOAT_WITHIN(0.2f, base, c.score(2420, 0, 1800 * kS));
}

static void test_worse_end_counts() {
    ChanScores c(2460);
    c.on_survey(2420, 0, 0, -100, -100, 0);
    c.on_survey(2420, 1, 0, -80, -80, 0);      // A: quiet here, loud at the far end
    c.on_survey(2440, 0, 0, -95, -95, 0);
    c.on_survey(2440, 1, 0, -95, -95, 0);      // B: medium at both
    TEST_ASSERT_TRUE(c.score(2440, 0, 0) < c.score(2420, 0, 0));
}

static void test_busy_channel_scores_worse() {
    ChanScores c(2460);
    for (int i = 0; i < 5; i++) {
        c.on_survey(2420, 0, 0, -70, -100, 0);  // bursty: peaks far above the average
        c.on_survey(2420, 1, 0, -70, -100, 0);
        c.on_survey(2440, 0, 0, -99, -99, 0);
        c.on_survey(2440, 1, 0, -99, -99, 0);
    }
    TEST_ASSERT_TRUE(c.score(2440, 0, 0) < c.score(2420, 0, 0));
}

static void test_noise_raised_compares_same_step_only() {
    ChanScores c(2460);
    for (int i = 0; i < 5; i++) c.on_survey(2420, 1, 0, -100, -100, 0);
    TEST_ASSERT_FALSE(c.noise_raised(2420, 1, 3, -97, 0));    // no step-3 history
    TEST_ASSERT_FALSE(c.noise_raised(2420, 1, 0, -97, 0));    // +3 dB: not raised
    TEST_ASSERT_TRUE(c.noise_raised(2420, 1, 0, -90, 0));     // +10 dB
    TEST_ASSERT_TRUE(c.noise_raised(2420, 1, 0, -100, 80));   // busy 31 % over a quiet history
    TEST_ASSERT_FALSE(c.noise_raised(2420, 0, 0, -90, 0));    // other end has no history
}

static void test_score_converts_between_steps() {
    ChanScores c(2460);
    c.on_survey(2420, 0, 3, -111, -111, 0);    // measured at step 3 (0.3 MHz)
    c.on_survey(2420, 1, 3, -111, -111, 0);
    c.on_survey(2440, 0, 0, -101, -101, 0);    // measured at step 0
    c.on_survey(2440, 1, 0, -101, -101, 0);
    // At step 0, 2420 reads -102 (-111 + 9): quieter than 2440 by 1 dB.
    TEST_ASSERT_FLOAT_WITHIN(0.1f, -102, c.score(2420, 0, 0));
    TEST_ASSERT_TRUE(c.score(2420, 0, 0) < c.score(2440, 0, 0));
}

static void test_best_needs_3db_gain_and_prefers_distance() {
    ChanScores c(2460);
    survey_all(c, 0, 0, -98, 0);
    survey_all(c, 1, 0, -98, 0);
    uint16_t to = 0;
    TEST_ASSERT_EQUAL(0, c.best(0, 0, 2420, to));             // all equal: no move
    c.on_survey(2424, 0, 0, -102, -102, 0);
    c.on_survey(2424, 1, 0, -102, -102, 0);
    TEST_ASSERT_EQUAL(0, c.best(0, 0, 2420, to));             // one sample at -102: smoothed to -99, only 1 dB better
    for (int i = 0; i < 10; i++) {
        c.on_survey(2424, 0, 0, -110, -110, 0);
        c.on_survey(2424, 1, 0, -110, -110, 0);
        c.on_survey(2470, 0, 0, -110, -110, 0);
        c.on_survey(2470, 1, 0, -110, -110, 0);
    }
    TEST_ASSERT_EQUAL(1, c.best(0, 0, 2420, to));
    TEST_ASSERT_EQUAL_UINT16(2470, to);                        // equal score, farther away
}

static void test_boot_seed_is_used_until_surveyed() {
    ChanScores c(2460);
    c.seed_boot(2420, -100);
    c.seed_boot(2440, -80);
    TEST_ASSERT_TRUE(c.score(2420, 0, 0) < c.score(2440, 0, 0));
    uint16_t to = 0;
    TEST_ASSERT_EQUAL(1, c.best(0, 0, 2440, to));
    TEST_ASSERT_EQUAL_UINT16(2420, to);
}

static void test_display_noise_takes_worse_end() {
    ChanScores c(2460);
    c.on_survey(2420, 0, 0, -100, -100, 0);
    c.on_survey(2420, 1, 0, -90, -90, 0);
    int8_t v = 0;
    TEST_ASSERT_TRUE(c.display_noise(2420, 0, v));
    TEST_ASSERT_EQUAL_INT(-90, v);
}

static void test_display_noise_converts_step() {
    ChanScores c(2460);
    c.on_survey(2420, 0, 0, -100, -100, 0);
    int8_t v = 0;
    TEST_ASSERT_TRUE(c.display_noise(2420, 3, v));
    TEST_ASSERT_EQUAL_INT(-109, v);
}

static void test_display_noise_unknown() {
    ChanScores c(2460);
    int8_t v = 0;
    TEST_ASSERT_FALSE(c.display_noise(2430, 0, v));
}

static void test_best_skips_disallowed() {
    ChanScores c(2460);
    survey_all(c, 0, 0, -60, 0);
    survey_all(c, 1, 0, -60, 0);
    c.on_survey(2440, 0, 0, -100, -100, 0);          // quiet, but not allowed
    c.on_survey(2440, 1, 0, -100, -100, 0);
    c.set_allowed(chan_bit_mask(2460) | chan_bit_mask(2470));
    TEST_ASSERT_FALSE(c.allowed(2440));
    TEST_ASSERT_TRUE(c.allowed(2470));
    uint16_t to = 0;
    TEST_ASSERT_EQUAL_INT(0, c.best(0, 0, 2460, to));   // 2470 is no better than 2460
    c.on_survey(2470, 0, 0, -100, -100, 0);
    c.on_survey(2470, 1, 0, -100, -100, 0);
    TEST_ASSERT_EQUAL_INT(1, c.best(0, 0, 2460, to));
    TEST_ASSERT_EQUAL_UINT16(2470, to);
}

static void test_single_channel_never_moves() {
    ChanScores c(2460);
    survey_all(c, 0, 0, -100, 0);
    survey_all(c, 1, 0, -100, 0);
    c.on_interference(2460, 0);
    c.set_allowed(1ULL << 29);
    uint16_t to = 0;
    TEST_ASSERT_EQUAL_INT(0, c.best(0, 0, 2460, to));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_best_skips_disallowed);
    RUN_TEST(test_single_channel_never_moves);
    RUN_TEST(test_interference_penalty_decays_half_life_5min);
    RUN_TEST(test_worse_end_counts);
    RUN_TEST(test_busy_channel_scores_worse);
    RUN_TEST(test_noise_raised_compares_same_step_only);
    RUN_TEST(test_score_converts_between_steps);
    RUN_TEST(test_best_needs_3db_gain_and_prefers_distance);
    RUN_TEST(test_boot_seed_is_used_until_surveyed);
    RUN_TEST(test_display_noise_takes_worse_end);
    RUN_TEST(test_display_noise_converts_step);
    RUN_TEST(test_display_noise_unknown);
    return UNITY_END();
}
