// Unit tests for RoomsView (#235): the Rooms screen's numbers.
#include <unity.h>

#include <cmath>

#include "RoomsView.h"

using namespace rooms_view;

void setUp() {}
void tearDown() {}

static Room room(const char* name, float t, bool fresh = true) {
  Room r; r.name = name; r.tempC = t; r.fresh = fresh; return r;
}

// The reference house's averages since 2026-12-16.
static void test_reference_house() {
  const Room rooms[] = {room("living", 20.4f), room("basement", 20.0f),
                        room("dining", 19.7f), room("bedroom", 17.7f)};
  const Summary s = summarize(rooms, 4);
  TEST_ASSERT_EQUAL_UINT8(4, s.fresh);
  TEST_ASSERT_TRUE(s.hasSpread);
  TEST_ASSERT_EQUAL_FLOAT(2.7f, s.spreadC);
  TEST_ASSERT_EQUAL_INT8(3, s.coldest);
  TEST_ASSERT_EQUAL_INT8(0, s.warmest);
  TEST_ASSERT_EQUAL_FLOAT(17.7f, s.coldestC);
  TEST_ASSERT_EQUAL_FLOAT(20.4f, s.warmestC);
}

static void test_no_rooms_and_one_room() {
  Summary s = summarize(nullptr, 0);
  TEST_ASSERT_EQUAL_UINT8(0, s.fresh);
  TEST_ASSERT_FALSE(s.hasSpread);
  const Room one[] = {room("living", 20.4f)};
  s = summarize(one, 1);
  TEST_ASSERT_EQUAL_UINT8(1, s.fresh);
  TEST_ASSERT_FALSE(s.hasSpread);          // a spread needs two rooms
  TEST_ASSERT_EQUAL_INT8(-1, s.coldest);
  TEST_ASSERT_EQUAL_INT8(-1, s.warmest);
}

static void test_stale_and_broken_rooms_are_left_out() {
  const Room rooms[] = {room("living", 20.4f), room("garage", 3.0f, /*fresh=*/false),
                        room("dining", 19.7f), room("attic", NAN)};
  const Summary s = summarize(rooms, 4);
  TEST_ASSERT_EQUAL_UINT8(2, s.fresh);
  TEST_ASSERT_EQUAL_FLOAT(0.7f, s.spreadC);
  TEST_ASSERT_EQUAL_INT8(2, s.coldest);
  TEST_ASSERT_EQUAL_INT8(0, s.warmest);
  // one fresh room among stale ones: no spread
  const Room lone[] = {room("living", 20.4f), room("garage", 3.0f, false)};
  TEST_ASSERT_FALSE(summarize(lone, 2).hasSpread);
}

static void test_ties_go_to_the_first_room() {
  const Room rooms[] = {room("a", 20.0f), room("b", 20.04f), room("c", 19.96f)};
  const Summary s = summarize(rooms, 3);       // all display as 20.0
  TEST_ASSERT_TRUE(s.hasSpread);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, s.spreadC);
  TEST_ASSERT_EQUAL_INT8(0, s.coldest);
  TEST_ASSERT_EQUAL_INT8(0, s.warmest);
}

// The difference is taken from the values as displayed, so a room showing
// 17.7 against a target showing 20.0 reads -2.3, never -2.2 or -2.4.
static void test_delta_matches_the_displayed_numbers() {
  TEST_ASSERT_EQUAL_FLOAT(-2.3f, delta(17.74f, 20.0f));
  TEST_ASSERT_EQUAL_FLOAT(-2.3f, delta(17.65f, 20.04f));
  TEST_ASSERT_EQUAL_FLOAT(0.4f, delta(20.44f, 20.0f));
  TEST_ASSERT_EQUAL_FLOAT(0.0f, delta(20.04f, 19.96f));
  TEST_ASSERT_EQUAL_FLOAT(-0.5f, delta(20.0f, 20.5f));
}

static void test_tone_band_is_one_degree() {
  TEST_ASSERT_EQUAL(static_cast<int>(Tone::kNear), static_cast<int>(tone(0.0f)));
  TEST_ASSERT_EQUAL(static_cast<int>(Tone::kNear), static_cast<int>(tone(-1.0f)));
  TEST_ASSERT_EQUAL(static_cast<int>(Tone::kNear), static_cast<int>(tone(1.0f)));
  TEST_ASSERT_EQUAL(static_cast<int>(Tone::kBelow), static_cast<int>(tone(-1.1f)));
  TEST_ASSERT_EQUAL(static_cast<int>(Tone::kAbove), static_cast<int>(tone(1.1f)));
  TEST_ASSERT_EQUAL(static_cast<int>(Tone::kBelow), static_cast<int>(tone(delta(17.7f, 20.0f))));
}

static void test_two_setpoint_target() {
  TEST_ASSERT_EQUAL_FLOAT(20.0f, pickTarget(20.0f, 24.0f, 20.5f, true));
  TEST_ASSERT_EQUAL_FLOAT(24.0f, pickTarget(20.0f, 24.0f, 23.0f, true));
  TEST_ASSERT_EQUAL_FLOAT(20.0f, pickTarget(20.0f, 24.0f, 22.0f, true));   // exactly between: heat
  TEST_ASSERT_EQUAL_FLOAT(20.0f, pickTarget(20.0f, 24.0f, 0.0f, false));   // no house temperature
  TEST_ASSERT_EQUAL_FLOAT(20.0f, pickTarget(20.0f, 24.0f, NAN, true));
}

static void test_state_json() {
  const Room rooms[] = {room("living", 20.4f), room("basement", 20.0f),
                        room("dining", 19.7f), room("bedroom", 17.7f)};
  TEST_ASSERT_EQUAL_STRING(
      "{\"n\":4,\"spread\":2.7,\"coldest\":\"bedroom\",\"coldestC\":17.7,"
      "\"warmest\":\"living\",\"warmestC\":20.4,\"targetC\":20.0}",
      stateJson(rooms, 4, true, 20.0f).c_str());
  const Room one[] = {room("living", 20.4f)};
  TEST_ASSERT_EQUAL_STRING(
      "{\"n\":1,\"spread\":null,\"coldest\":null,\"coldestC\":null,"
      "\"warmest\":null,\"warmestC\":null,\"targetC\":null}",
      stateJson(one, 1, false, 0.0f).c_str());
  // a name cannot break the JSON
  const Room odd[] = {room("up\"stairs", 20.0f), room("back\\room", 21.0f)};
  TEST_ASSERT_EQUAL_STRING(
      "{\"n\":2,\"spread\":1.0,\"coldest\":\"up\\\"stairs\",\"coldestC\":20.0,"
      "\"warmest\":\"back\\\\room\",\"warmestC\":21.0,\"targetC\":21.5}",
      stateJson(odd, 2, true, 21.5f).c_str());
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_reference_house);
  RUN_TEST(test_no_rooms_and_one_room);
  RUN_TEST(test_stale_and_broken_rooms_are_left_out);
  RUN_TEST(test_ties_go_to_the_first_room);
  RUN_TEST(test_delta_matches_the_displayed_numbers);
  RUN_TEST(test_tone_band_is_one_degree);
  RUN_TEST(test_two_setpoint_target);
  RUN_TEST(test_state_json);
  return UNITY_END();
}
