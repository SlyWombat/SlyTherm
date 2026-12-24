// RoomsView.cpp — see RoomsView.h.
#include "RoomsView.h"

#include <cmath>
#include <cstdio>

namespace rooms_view {

float round1(float v) { return std::round(v * 10.0f) / 10.0f; }

float delta(float tempC, float targetC) { return round1(round1(tempC) - round1(targetC)); }

Tone tone(float deltaC) {
  // Compare in tenths so 1.0 is "near" whatever the float thinks 1.0 is.
  const long t = std::lround(deltaC * 10.0f);
  const long band = std::lround(kNearBandC * 10.0f);
  if (t < -band) return Tone::kBelow;
  if (t > band) return Tone::kAbove;
  return Tone::kNear;
}

Summary summarize(const Room* rooms, size_t n) {
  Summary s;
  if (rooms == nullptr) return s;
  if (n > 127) n = 127;
  int8_t lo = -1, hi = -1;
  float loC = 0.0f, hiC = 0.0f;
  for (size_t i = 0; i < n; ++i) {
    if (!rooms[i].fresh || !std::isfinite(rooms[i].tempC)) continue;
    const float t = round1(rooms[i].tempC);
    ++s.fresh;
    if (lo < 0 || t < loC) { lo = static_cast<int8_t>(i); loC = t; }
    if (hi < 0 || t > hiC) { hi = static_cast<int8_t>(i); hiC = t; }
  }
  if (s.fresh >= 2) {
    s.hasSpread = true;
    s.coldest = lo; s.coldestC = loC;
    s.warmest = hi; s.warmestC = hiC;
    s.spreadC = round1(hiC - loC);
  }
  return s;
}

float pickTarget(float lowC, float highC, float houseC, bool houseValid) {
  if (!houseValid || !std::isfinite(houseC)) return lowC;
  return std::fabs(houseC - lowC) <= std::fabs(houseC - highC) ? lowC : highC;
}

namespace {
std::string num1(float v) {
  char b[24];
  snprintf(b, sizeof(b), "%.1f", static_cast<double>(v));
  return b;
}
std::string quoted(const char* s) {
  std::string out = "\"";
  for (const char* p = s ? s : ""; *p; ++p) {
    if (*p == '"' || *p == '\\') out.push_back('\\');
    if (static_cast<unsigned char>(*p) >= 0x20) out.push_back(*p);
  }
  out.push_back('"');
  return out;
}
}  // namespace

std::string stateJson(const Room* rooms, size_t n, bool hasTarget, float targetC) {
  const Summary s = summarize(rooms, n);
  std::string j = "{\"n\":" + std::to_string(static_cast<unsigned>(s.fresh));
  if (s.hasSpread) {
    j += ",\"spread\":" + num1(s.spreadC);
    j += ",\"coldest\":" + quoted(rooms[s.coldest].name) + ",\"coldestC\":" + num1(s.coldestC);
    j += ",\"warmest\":" + quoted(rooms[s.warmest].name) + ",\"warmestC\":" + num1(s.warmestC);
  } else {
    j += ",\"spread\":null,\"coldest\":null,\"coldestC\":null,\"warmest\":null,\"warmestC\":null";
  }
  j += ",\"targetC\":" + (hasTarget ? num1(round1(targetC)) : std::string("null")) + "}";
  return j;
}

}  // namespace rooms_view
