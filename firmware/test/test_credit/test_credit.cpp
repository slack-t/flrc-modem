#include <unity.h>
#include "credit.h"

void setUp() {}
void tearDown() {}

namespace {
// Pool state as the receive task sees it, with one DATA frame it handles in one go:
// take a buffer, then spend one of the host's credits.
struct Pool {
    int free_bufs, granted;
    void rx_frame() { free_bufs--; granted--; }
};

// The grant must never exceed what is really free beyond the host's credits,
// whichever of its two reads the receive task lands after.
void check_with_frame_after_read(int which) {
    Pool p{4, 3};
    int reads = 0;
    auto hook = [&] { if (++reads == which) p.rx_frame(); };
    const int give = credits_to_grant([&] { int g = p.granted; hook(); return g; },
                                      [&] { int f = p.free_bufs; hook(); return f; });
    TEST_ASSERT_LESS_OR_EQUAL_INT(p.free_bufs - p.granted, give);
}
}  // namespace

static void test_frame_after_first_read() { check_with_frame_after_read(1); }
static void test_frame_after_second_read() { check_with_frame_after_read(2); }

static void test_quiet_pool() {
    TEST_ASSERT_EQUAL_INT(3, credits_to_grant([] { return 5; }, [] { return 8; }));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_frame_after_first_read);
    RUN_TEST(test_frame_after_second_read);
    RUN_TEST(test_quiet_pool);
    return UNITY_END();
}
