#pragma once

// GL.6 (docs/plans/BR14.md "GL.6", D1): ADDITIVE GROUPINGS — how a count of pulses is heard as groups ("7 = 2+2+3").
// The groove's bar layer cuts a bar into N beats and its beat layer cuts each beat into n sub-beats (pq/document/
// groove.h "Layers"); a count that is not a run of equal groups (5, 7, 9, 11 …) is not played as a flat tuplet but as
// one of the conventional groupings below, at both levels: the bar's N beats (where kick and snare anchor) and the n
// sub-beats inside a beat (where the hats accent). The Drum Sequencer reads it (pq/engine/drum_seq.h "Grouping"), the
// groove views label with it ("7 × 3 · 2+2+3").
//
// The table: per count, its groupings in order — item 0 is the conventional default (the Grouping control's Auto),
// `inner` the default inside a beat (the jati convention, where it differs). Sources:
//   Balkan aksak (Bulgarian / Macedonian dance metres): paidushko 5 = 2+3, rachenitsa 7 = 2+2+3, lesnoto / kalamatianos
//     7 = 3+2+2, daychovo 9 = 2+2+2+3, kopanitsa 11 = 2+2+3+2+2, 13 = 2+2+3+2+2+2, buchimish 15 = 2+2+2+2+3+2+2;
//     Turkish karşılama 9 = 2+2+2+3 (T. Rice, "Music in Bulgaria", 2004; B. Bartók's "Bulgarian rhythm" essays).
//   Karnatak jati (the count of a beat's sub-beats) and chapu talas: khanda 5 = 3+2 / 2+3 (konnakol phrases it both
//     ways: "ta ki ta | ta ka", "ta ka | ta ki ta"), misra 7 = 3+2+2 (misra chapu, "ta ki ta | ta ka | di mi"),
//     sankirna 9 = 4+5 = 2+2+2+3 (R. Sankaran / D. Nelson, "Solkattu Manual", 2008).
//   Hindustani talas (the vibhag divisions of the cycle): rupak 7 = 3+2+2, jhaptal 10 = 2+3+2+3, deepchandi 14 =
//     3+4+3+4, pancham sawari 15 = 3+4+4+4, teental 16 = 4+4+4+4 (M. Clayton, "Time in Indian Music", 2000).
//   Western additive: 3+3+2 (the tresillo), Brubeck's "Take Five" 5 = 3+2 and "Blue Rondo à la Turk" 9 = 2+2+2+3.
// A count the table does not list (1, or above 16) is cut into as few groups as hold it (twos, a three last when it is
// odd; above 32 the groups grow so there are at most kMaxMeterGroups).
// Everything here is constexpr / RT-safe (no allocation): the Drum Sequencer reads it once per bar.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace pq {

inline constexpr int32_t kMaxMeterGroups = 16;     // groups of one grouping
inline constexpr int32_t kMaxGroupingChoices = 4;  // groupings listed per count

// The groups of a count, in order; their sizes add up to the count.
struct MeterGrouping {
  int32_t count = 0;
  std::array<uint8_t, kMaxMeterGroups> size{};
  // Every group the same size (2+2, 3+3+3): what the beat grid already says. An UNEQUAL grouping is an additive metre.
  constexpr bool equal() const noexcept {
    for (int32_t i = 1; i < count; ++i)
      if (size[static_cast<size_t>(i)] != size[0]) return false;
    return true;
  }
  constexpr int32_t total() const noexcept {
    int32_t t = 0;
    for (int32_t i = 0; i < count; ++i) t += size[static_cast<size_t>(i)];
    return t;
  }
  friend constexpr bool operator==(const MeterGrouping&, const MeterGrouping&) = default;
};

namespace detail {
struct GroupingRow {
  int32_t n;
  int32_t inner;  // the default inside a beat (an index into items)
  std::array<std::string_view, kMaxGroupingChoices> items;
};
inline constexpr GroupingRow kGroupingTable[] = {
    {2, 0, {"2"}},
    {3, 0, {"3"}},
    {4, 0, {"2+2"}},
    {5, 0, {"3+2", "2+3"}},
    {6, 1, {"2+2+2", "3+3"}},  // (6/4 in twos; 6/8, dadra and a beat of 6 in threes)
    {7, 1, {"2+2+3", "3+2+2", "2+3+2"}},
    {8, 0, {"2+2+2+2", "3+3+2", "3+2+3", "2+3+3"}},
    {9, 0, {"2+2+2+3", "3+3+3", "2+3+2+2", "3+2+2+2"}},
    {10, 0, {"2+3+2+3", "3+3+2+2", "2+2+3+3", "3+2+3+2"}},
    {11, 0, {"2+2+3+2+2", "3+3+3+2", "2+2+2+2+3", "3+2+2+2+2"}},
    {12, 0, {"2+2+2+2+2+2", "3+3+3+3", "3+3+2+2+2", "2+2+3+2+3"}},
    {13, 0, {"2+2+3+2+2+2", "3+3+3+2+2", "2+2+2+2+2+3"}},
    {14, 0, {"2+2+3+2+2+3", "3+4+3+4", "3+2+2+3+2+2"}},
    {15, 0, {"2+2+2+2+3+2+2", "3+3+3+3+3", "3+4+4+4"}},
    {16, 0, {"2+2+2+2+2+2+2+2", "4+4+4+4", "3+3+2+3+3+2"}},
};
constexpr const GroupingRow* groupingRow(int32_t n) noexcept {
  for (const GroupingRow& r : kGroupingTable)
    if (r.n == n) return &r;
  return nullptr;
}
constexpr MeterGrouping parseGrouping(std::string_view s) noexcept {
  MeterGrouping g;
  int32_t v = 0;
  for (size_t i = 0; i <= s.size(); ++i) {
    if (i == s.size() || s[i] == '+') {
      if (g.count < kMaxMeterGroups && v > 0) g.size[static_cast<size_t>(g.count++)] = static_cast<uint8_t>(v);
      v = 0;
    } else {
      v = v * 10 + (s[i] - '0');
    }
  }
  return g;
}
}  // namespace detail

// How many groupings the table lists for `n` (1 for a count it does not list: the fallback). RT-safe.
constexpr int32_t groupingCount(int32_t n) noexcept {
  const detail::GroupingRow* r = detail::groupingRow(n);
  if (r == nullptr) return 1;
  int32_t c = 0;
  for (const std::string_view s : r->items) c += s.empty() ? 0 : 1;
  return c;
}

// Grouping `index` of `n` (index outside [0, groupingCount(n)): item 0). n < 1: none (count 0). RT-safe.
constexpr MeterGrouping grouping(int32_t n, int32_t index = 0) noexcept {
  if (n < 1) return {};
  if (const detail::GroupingRow* r = detail::groupingRow(n)) {
    const int32_t c = groupingCount(n);
    return detail::parseGrouping(r->items[static_cast<size_t>(index >= 0 && index < c ? index : 0)]);
  }
  MeterGrouping g;
  if (n <= 3) {
    g.count = 1;
    g.size[0] = static_cast<uint8_t>(n);
    return g;
  }
  // Twos, a three last when odd; more than kMaxMeterGroups groups: equal-as-can-be groups, the longer ones last.
  const int32_t groups = n / 2 <= kMaxMeterGroups ? n / 2 : kMaxMeterGroups;
  const int32_t base = n / groups, extra = n % groups;
  g.count = groups;
  for (int32_t i = 0; i < groups; ++i) g.size[static_cast<size_t>(i)] = static_cast<uint8_t>(base + (i >= groups - extra ? 1 : 0));
  return g;
}

// The default index of `n`: inside a beat (`inner`) the jati convention, else item 0 — `compound` (a bar of x/8 with x
// a multiple of 3) the all-threes grouping when the table lists one. RT-safe.
constexpr int32_t groupingDefault(int32_t n, bool inner, bool compound = false) noexcept {
  const detail::GroupingRow* r = detail::groupingRow(n);
  if (r == nullptr) return 0;
  if (inner) return r->inner;
  if (compound)
    for (int32_t i = 0; i < groupingCount(n); ++i) {
      const MeterGrouping g = grouping(n, i);
      if (g.equal() && g.size[0] == 3) return i;
    }
  return 0;
}

// "2+2+3" into `out` (not NUL-terminated); the length written, 0 if it does not fit. RT-safe.
constexpr size_t formatGrouping(const MeterGrouping& g, std::span<char> out) noexcept {
  size_t w = 0;
  for (int32_t i = 0; i < g.count; ++i) {
    char digits[4] = {};
    int32_t d = 0;
    for (int32_t v = g.size[static_cast<size_t>(i)]; v > 0 || d == 0; v /= 10) digits[d++] = static_cast<char>('0' + v % 10);
    if (w + static_cast<size_t>(d) + (i > 0 ? 1u : 0u) > out.size()) return 0;
    if (i > 0) out[w++] = '+';
    while (d > 0) out[w++] = digits[--d];
  }
  return w;
}

static_assert(grouping(7).total() == 7 && grouping(7).size[2] == 3, "7 = 2+2+3");
static_assert(grouping(23).total() == 23 && grouping(64).total() == 64 && grouping(64).count == kMaxMeterGroups);
static_assert(groupingDefault(7, true) == 1 && groupingDefault(9, false, true) == 1);

}  // namespace pq
