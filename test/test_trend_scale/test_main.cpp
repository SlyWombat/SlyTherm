// Unit tests for TrendScale: the System screen trend graph's two scales.
#include <unity.h>

#include <cstdint>

#include "TrendScale.h"

using namespace trend_scale;

void setUp() {}
void tearDown() {}

static const int16_t kNone = INT16_MAX;   // LV_CHART_POINT_NONE on the panels

static void test_no_readings_leaves_the_scale_alone() {
  const int16_t a[] = {kNone, kNone, kNone};
  TEST_ASSERT_FALSE(axisRange<int16_t>(a, nullptr, 3, kNone, 20).valid);
}

// The reference house on 2026-12-24: 19.6 to 20.3 in the rooms, target 19.0.
static void test_house_and_target_share_a_tight_scale() {
  const int16_t house[] = {203, 201, 198, 196, 196};
  const int16_t target[] = {kNone, kNone, 190, 190, 190};
  const Range r = axisRange<int16_t>(house, target, 5, kNone, 20);
  TEST_ASSERT_TRUE(r.valid);
  TEST_ASSERT_EQUAL_INT(180, r.lo);   // the 19.0 target line is not drawn on the edge
  TEST_ASSERT_EQUAL_INT(210, r.hi);
}

static void test_flat_line_still_gets_a_span() {
  const int16_t house[] = {200, 200, 200};
  const Range r = axisRange<int16_t>(house, nullptr, 3, kNone, 20);
  TEST_ASSERT_EQUAL_INT(190, r.lo);
  TEST_ASSERT_EQUAL_INT(210, r.hi);
}

static void test_outside_scale_around_freezing() {
  const int16_t oat[] = {9, 5, 0, -1, -4};
  const Range r = axisRange<int16_t>(oat, nullptr, 5, kNone, 40);
  TEST_ASSERT_TRUE(r.lo <= -10);
  TEST_ASSERT_TRUE(r.hi >= 10);
  TEST_ASSERT_EQUAL_INT(40, r.hi - r.lo);
  TEST_ASSERT_EQUAL_INT(0, r.lo % 10);
  TEST_ASSERT_EQUAL_INT(0, r.hi % 10);
}

static void test_negative_readings_round_outwards() {
  const int16_t oat[] = {-155, -123};
  const Range r = axisRange<int16_t>(oat, nullptr, 2, kNone, 20);
  TEST_ASSERT_EQUAL_INT(-160, r.lo);
  TEST_ASSERT_EQUAL_INT(-120, r.hi);
}

// An older feed marked a gap with -32768. It must never set the scale (the
// fault that left the graph empty on 2026-12-24) or be drawn as a temperature.
static void test_feed_gap_marker_is_not_a_reading() {
  TEST_ASSERT_FALSE(plausible(-32768));
  TEST_ASSERT_FALSE(plausible(32767));
  TEST_ASSERT_TRUE(plausible(-400));
  TEST_ASSERT_TRUE(plausible(196));
  const int16_t house[] = {197, 197, INT16_MIN, INT16_MIN};
  const Range r = axisRange<int16_t>(house, nullptr, 4, kNone, 20);
  TEST_ASSERT_EQUAL_INT(190, r.lo);
  TEST_ASSERT_EQUAL_INT(210, r.hi);
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_no_readings_leaves_the_scale_alone);
  RUN_TEST(test_house_and_target_share_a_tight_scale);
  RUN_TEST(test_flat_line_still_gets_a_span);
  RUN_TEST(test_outside_scale_around_freezing);
  RUN_TEST(test_negative_readings_round_outwards);
  RUN_TEST(test_feed_gap_marker_is_not_a_reading);
  return UNITY_END();
}
