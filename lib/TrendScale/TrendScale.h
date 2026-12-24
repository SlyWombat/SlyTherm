// TrendScale.h — the numbers behind the System screen's 12-hour trend graph.
//
// The graph draws three lines from tenths of a degree: the house, the target
// and the outside temperature. The house and the target share the left scale;
// the outside temperature has its own scale on the right, so a cold day does
// not flatten the house line. This file works out each scale's top and bottom,
// and tells real readings from the feed's "no data" marker.
//
// Pure C++17, header only, no Arduino deps, host-tested (test/test_trend_scale).
#pragma once

#include <cstddef>

namespace trend_scale {

// A reading from the trend feed, in tenths of a degree. The feed marks a gap
// with 32767 (older feeds: -32768). Anything outside -100..+100 degrees is
// treated as a gap, so one is never drawn as a temperature.
inline bool plausible(long deci) { return deci >= -1000 && deci <= 1000; }

struct Range {
  int  lo = 0;        // tenths of a degree, always a whole degree
  int  hi = 0;
  bool valid = false; // false: no readings, leave the scale alone
};

namespace detail {
inline int floor10(int v) { return v >= 0 ? (v / 10) * 10 : -(((-v) + 9) / 10) * 10; }
inline int ceil10(int v) { return -floor10(-v); }
}  // namespace detail

// Top and bottom of one scale, covering every reading in `a` and `b` (`b` may
// be null). Bounds land on whole degrees, keep at least 0.2 of a degree clear
// of the highest and lowest reading, and span at least `minSpanDeci`.
template <typename T>
Range axisRange(const T* a, const T* b, size_t n, T none, int minSpanDeci) {
  bool any = false;
  int mn = 0, mx = 0;
  const T* series[2] = {a, b};
  for (const T* s : series) {
    if (!s) continue;
    for (size_t i = 0; i < n; ++i) {
      if (s[i] == none || !plausible(static_cast<long>(s[i]))) continue;
      const int v = static_cast<int>(s[i]);
      if (!any) { mn = mx = v; any = true; }
      if (v < mn) mn = v;
      if (v > mx) mx = v;
    }
  }
  Range r;
  if (!any) return r;
  r.valid = true;
  r.lo = detail::floor10(mn);
  r.hi = detail::ceil10(mx);
  if (mn - r.lo < 2) r.lo -= 10;
  if (r.hi - mx < 2) r.hi += 10;
  while (r.hi - r.lo < minSpanDeci) {
    if (mn - r.lo <= r.hi - mx) r.lo -= 10; else r.hi += 10;
  }
  return r;
}

}  // namespace trend_scale
