#pragma once

// VS.53: how far a painted EQ goes over the song: at each place of a response display's axis the least and the most |H| that the
// whole EQ has at any time (all of its bands together: not a sum of what each of them does at a time of its own).
//   moments   where a lane of a moving band bends, and between two such places as many as what it does there asks for: how far it goes
//             (in parts of what its sharpest resonance is wide), its gain and its Q changing on the way; where it goes unevenly (a bent
//             segment, a filter's lowest octaves) it is cut in two until even parts do; kBetween at most from one cut to the next
//   work      in small steps, one a frame: a song full of strokes keeps no frame waiting. What was worked out before is there until the
//             new one is whole
//   none      an EQ without a moving band; one with a band that is not what its controls say (PaintBand::known; a dynamic one is taken
//             at its Gain, the most it does); one whose curve stays within kSame
//
// UI thread. Costs: tests/views/test_eq_displays.cpp "VS.53 reach perf".

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/document/paint_eq.h"

namespace pq::views::panel {

class StrokeReach {
public:
  static constexpr uint32_t kPlaces = 384;  // even on the axis (eq_plot.h), from its left end to its right one
  static constexpr uint32_t kBetween = 4 * kPlaces;
  static constexpr double kSame = 0.05;  // dB

  // The EQ as it is now (null: none), at that rate; what was being worked out for another one is given up. True: something is to be worked out, or what there was is gone.
  bool set(std::shared_ptr<const doc::PaintEq> eq, double sampleRate);
  // Some of the work, about `us` microseconds. True: a new reach is there.
  bool work(double us);
  bool busy() const noexcept { return busy_; }

  // dB, kPlaces each; empty: none.
  const std::vector<float>& low() const noexcept { return low_; }
  const std::vector<float>& high() const noexcept { return high_; }
  uint64_t version() const noexcept { return version_; }  // another one whenever low() and high() are
  uint64_t moments() const noexcept { return worked_; }   // tests: how many the curve was worked out at so far

private:
  struct Moving {
    uint32_t band = 0;               // in eq_
    double from = 0.0, to = 0.0;     // where it does anything
  };
  struct Values {  // of a moving band at a moment
    double hz = 0.0, q = 0.0, db = 0.0;
    friend bool operator==(const Values&, const Values&) noexcept = default;
  };
  void begin();
  void bendsOf(const Moving& m);
  std::optional<double> nextMoment();  // none: all were given
  void pass(double hz0, double hz1) noexcept;
  uint32_t moment(double tick);  // what it cost: sections worked out
  void finish();
  uint32_t times(const doc::PaintBand& b, const Values& v, float* power) noexcept;  // its sections
  void clear();

  std::shared_ptr<const doc::PaintEq> eq_;  // what is worked on, or was
  double rate_ = 0.0;
  bool busy_ = false;
  std::vector<Moving> moving_;
  // The moments are found on the way, band by band: the next band (in moving_), where the one before it bends, the next bend; what is still
  // to come before that one where it is cut, the last one first (empty: the band is through); the next of the parts between from_ and to_.
  size_t band_ = 0, bend_ = 0;
  std::vector<double> bends_, cuts_;
  double from_ = 0.0, to_ = 0.0;
  uint32_t part_ = 0, parts_ = 0;
  std::vector<Values> at_, last_;
  AlignedBuffer<float> still_{kPlaces}, power_{kPlaces}, least_{kPlaces}, most_{kPlaces};
  AlignedBuffer<float> turns_{4 * size_t{kPlaces}};  // u = e^jω − 1 and u² at each place (svf_design.h svfSectionPoly)
  double turnsRate_ = 0.0;
  std::vector<float> low_, high_;
  uint64_t version_ = 0, worked_ = 0;
};

}  // namespace pq::views::panel
