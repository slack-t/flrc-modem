#include <unity.h>
#include "board.h"

void setUp() {}
void tearDown() {}

static void test_ranges() {
    int lo, hi;
    power_range(Board::STD, lo, hi);
    TEST_ASSERT_EQUAL_INT(-18, lo);
    TEST_ASSERT_EQUAL_INT(13, hi);
    power_range(Board::PA, lo, hi);   // measured 26 dB gain; output capped at +20
    TEST_ASSERT_EQUAL_INT(8, lo);
    TEST_ASSERT_EQUAL_INT(20, hi);
    power_range(Board::UNSET, lo, hi);   // safe on a PA board: same chip ceiling as pa
    TEST_ASSERT_EQUAL_INT(-18, lo);
    TEST_ASSERT_EQUAL_INT(-6, hi);
}

static void test_chip_mapping() {
    TEST_ASSERT_EQUAL_INT(13, chip_dbm(Board::STD, 13));
    TEST_ASSERT_EQUAL_INT(-6, chip_dbm(Board::PA, 20));
    TEST_ASSERT_EQUAL_INT(-18, chip_dbm(Board::PA, 8));
    TEST_ASSERT_EQUAL_INT(-12, chip_dbm(Board::PA, 14));
    TEST_ASSERT_EQUAL_INT(-6, chip_dbm(Board::UNSET, 3));
}

static void test_never_over_pa_limit() {
    for (int out = -30; out <= 30; out++) {
        TEST_ASSERT_TRUE(chip_dbm(Board::PA, out) <= kPaChipMaxDbm);
        TEST_ASSERT_TRUE(chip_dbm(Board::UNSET, out) <= kPaChipMaxDbm);
        TEST_ASSERT_TRUE(chip_dbm(Board::PA, out) >= -18);
        TEST_ASSERT_TRUE(chip_dbm(Board::UNSET, out) >= -18);
        TEST_ASSERT_TRUE(chip_dbm(Board::STD, out) >= -18 && chip_dbm(Board::STD, out) <= 13);
    }
}

static void test_clamp() {
    TEST_ASSERT_EQUAL_INT(13, clamp_power(Board::STD, 20));
    TEST_ASSERT_EQUAL_INT(8, clamp_power(Board::PA, -1));
    TEST_ASSERT_EQUAL_INT(20, clamp_power(Board::PA, 29));
    TEST_ASSERT_EQUAL_INT(-6, clamp_power(Board::UNSET, 13));
    TEST_ASSERT_EQUAL_INT(10, clamp_power(Board::PA, 10));
}

static void test_parse_board() {
    Board b = Board::UNSET;
    TEST_ASSERT_TRUE(parse_board("std", b));
    TEST_ASSERT_TRUE(b == Board::STD);
    TEST_ASSERT_TRUE(parse_board("pa", b));
    TEST_ASSERT_TRUE(b == Board::PA);
    TEST_ASSERT_FALSE(parse_board("unset", b));
    TEST_ASSERT_FALSE(parse_board("PA", b));
    TEST_ASSERT_FALSE(parse_board("", b));
    TEST_ASSERT_FALSE(parse_board(nullptr, b));
    TEST_ASSERT_TRUE(b == Board::PA);
    TEST_ASSERT_EQUAL_STRING("unset", board_name(Board::UNSET));
    TEST_ASSERT_EQUAL_STRING("std", board_name(Board::STD));
    TEST_ASSERT_EQUAL_STRING("pa", board_name(Board::PA));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_ranges);
    RUN_TEST(test_chip_mapping);
    RUN_TEST(test_never_over_pa_limit);
    RUN_TEST(test_clamp);
    RUN_TEST(test_parse_board);
    return UNITY_END();
}
