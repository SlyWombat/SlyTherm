// RoomsView.h — "how is the house doing against the target?" (design: #235).
//
// Turns the room readings and the thermostat's target into what the Rooms
// screen shows: the spread, the coldest and warmest room, and each room's
// difference from the target. Display only: nothing here raises an alarm or
// moves a setpoint (that is phase 4 of #233, and starts in shadow).
//
// Pure C++17, no Arduino deps, host-tested (test/test_rooms_view). The same
// code runs on the hub and on every Remote, so two panels cannot disagree.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace rooms_view {

struct Room {
  const char* name = "";   // display name on a panel, wire id on the hub
  float tempC = 0.0f;
  bool  fresh = false;     // has a current reading (not stale, not failed)
};

struct Summary {
  uint8_t fresh = 0;         // rooms with a current reading
  bool    hasSpread = false; // needs two or more fresh rooms
  float   spreadC = 0.0f;    // warmest - coldest, from the displayed values
  int8_t  coldest = -1;      // index into the input, -1 when !hasSpread
  int8_t  warmest = -1;
  float   coldestC = 0.0f;
  float   warmestC = 0.0f;
};

// Temperatures are compared as displayed (one decimal), so the numbers on the
// screen always add up. Ties go to the room that comes first.
Summary summarize(const Room* rooms, size_t n);

float round1(float v);                      // to one decimal, half away from zero
float delta(float tempC, float targetC);    // round1(temp) - round1(target)

// Colour band for a difference: near the target, below it, above it.
constexpr float kNearBandC = 1.0f;
enum class Tone : uint8_t { kNear, kBelow, kAbove };
Tone tone(float deltaC);

// A thermostat in a two-setpoint mode has no single target. The room is
// measured against the setpoint the house is nearer to; with no valid house
// temperature, the heat setpoint.
float pickTarget(float lowC, float highC, float houseC, bool houseValid);

// Retained payload for slytherm/state/rooms:
//   {"n":4,"spread":2.7,"coldest":"bedroom","coldestC":17.7,
//    "warmest":"living","warmestC":20.4,"targetC":20.0}
// spread/coldest/warmest are null with fewer than two fresh rooms; targetC is
// null when the system has no target (off).
std::string stateJson(const Room* rooms, size_t n, bool hasTarget, float targetC);

}  // namespace rooms_view
