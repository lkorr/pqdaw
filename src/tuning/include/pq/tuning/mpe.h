#pragma once

// VP.5 (docs/plans/VP.md D2): MPE's lower zone as pqdaw sends it, shared by MIDI export (pq/document/midi_export.h, a
// file) and a plugin's pitch out (pq/plugins/pitch_out.h, live): members 2–16 (0-based channels 1 … 15) at ±48
// semitones (RPN 0 on each member, MCM = RPN 6 = 15 on channel 1), every note on a member channel of its own with the
// bend to its exact pitch before its note-on: 14 bits at ±48 st are steps of 0.586 ¢ (error ≤ 0.293 ¢).
//
// MpeChannels: the member allocation both use. A note takes a free member, round-robin from after the last one taken;
// with all 15 busy it takes the member whose note started first (the caller ends that note there: `stole`). Fixed size,
// no allocation: RT-safe.

#include <cmath>
#include <cstdint>

namespace pq::tuning {

inline constexpr uint8_t kMpeMembers = 15;        // lower zone: channels 2–16 (0-based 1 … 15)
inline constexpr uint8_t kMpeBendSemitones = 48;  // the MPE default member range, sent as RPN 0
inline constexpr uint16_t kMpeBendCentre = 8192;

// The 14-bit bend (0 … 16383) of `semitones` above the key at ±48 st, clamped. RT-safe.
inline uint16_t mpeBend(double semitones) noexcept {
  const double v = std::round(8192.0 + semitones * 8192.0 / kMpeBendSemitones);
  return static_cast<uint16_t>(v < 0.0 ? 0.0 : (v > 16383.0 ? 16383.0 : v));
}
// The semitones a 14-bit bend plays at ±48 st. RT-safe.
inline double mpeBendSemitones(uint16_t bend) noexcept {
  return (static_cast<double>(bend) - 8192.0) * (static_cast<double>(kMpeBendSemitones) / 8192.0);
}

class MpeChannels {
public:
  struct Take {
    uint8_t member = 0;  // 0 … 14 (MIDI channel index member + 1)
    bool stole = false;  // the member's note (started first of all 15) must end here
  };
  void reset() noexcept {  // RT-safe
    for (uint8_t m = 0; m < kMpeMembers; ++m) busy_[m] = false;
    next_ = 0;
  }
  // A note starting; `order` grows with every note (its start order). RT-safe.
  Take take(uint64_t order) noexcept {
    Take t;
    int chosen = -1;
    for (uint8_t k = 0; k < kMpeMembers; ++k) {
      const uint8_t m = static_cast<uint8_t>((next_ + k) % kMpeMembers);
      if (!busy_[m]) {
        chosen = m;
        break;
      }
    }
    if (chosen < 0) {
      chosen = 0;
      for (uint8_t m = 1; m < kMpeMembers; ++m)
        if (started_[m] < started_[chosen]) chosen = m;
      t.stole = true;
    }
    t.member = static_cast<uint8_t>(chosen);
    busy_[chosen] = true;
    started_[chosen] = order;
    next_ = static_cast<uint8_t>((chosen + 1) % kMpeMembers);
    return t;
  }
  void release(uint8_t member) noexcept {  // RT-safe
    if (member < kMpeMembers) busy_[member] = false;
  }
  bool busy(uint8_t member) const noexcept { return member < kMpeMembers && busy_[member]; }

private:
  uint64_t started_[kMpeMembers] = {};
  bool busy_[kMpeMembers] = {};
  uint8_t next_ = 0;
};

}  // namespace pq::tuning
