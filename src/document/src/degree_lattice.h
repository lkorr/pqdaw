#pragma once

// The degree lattice of a tuning: where its degrees lie, the next one up or down, the nearest to a pitch. Private to
// pq_doc: note steps and conversions (edit_notes.cpp), notes through a tuning change (tuning_notes.cpp, TW.1).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

#include "pq/tuning/tuning.h"

namespace pq::doc::detail {

inline constexpr double kOnLineCents = 1e-6;

inline int64_t floorDiv(int64_t a, int64_t b) {
  const int64_t q = a / b;
  return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

inline bool fitsI32(int64_t v) {
  return v >= std::numeric_limits<int32_t>::min() && v <= std::numeric_limits<int32_t>::max();
}

// The degree lattice of a tuning (or of an EDO display grid): degree d of equave e sits at pitch(d) + e·equave
// cents (stretch included for MOS). It points into the tuning it is of.
struct DegreeLattice {
  const tuning::Edo* edo = nullptr;
  const tuning::Mos* mos = nullptr;
  const tuning::Scale* scale = nullptr;
  int32_t size = 0;
  double equave = 0.0;

  static DegreeLattice of(const tuning::Tuning& t) {
    DegreeLattice l;
    if (const tuning::Edo* e = t.edo()) return ofEdo(*e);
    if ((l.mos = t.mos()) != nullptr) {
      l.size = l.mos->size();
      l.equave = l.mos->centsOf(0, 1) - l.mos->centsOf(0, 0);
    } else if ((l.scale = t.scale()) != nullptr) {
      l.size = l.scale->size();
      l.equave = l.scale->equaveCents();
    }
    return l;
  }
  static DegreeLattice ofEdo(const tuning::Edo& e) {
    DegreeLattice l;
    l.edo = &e;
    l.size = static_cast<int32_t>(e.n());
    l.equave = e.equaveCents();
    return l;
  }
  // Cents of degree d (0 ≤ d < size) in equave 0.
  double pitch(int32_t d) const {
    if (edo) return edo->centsOfStep(d);
    if (mos) return mos->centsOf(d, 0);
    return scale->centsOf(d, 0);
  }
  double centsOf(int64_t absDegree) const {
    const int64_t e = floorDiv(absDegree, size);
    return pitch(static_cast<int32_t>(absDegree - e * size)) + static_cast<double>(e) * equave;
  }
  // The next lattice line strictly above (up) / below c (lines within kOnLineCents of c count as c).
  double next(double c, bool up) const {
    double best = up ? std::numeric_limits<double>::infinity() : -std::numeric_limits<double>::infinity();
    for (int32_t d = 0; d < size; ++d) {
      const double p = pitch(d);
      if (up) {
        const double k = std::floor((c + kOnLineCents - p) / equave) + 1.0;
        best = std::min(best, p + k * equave);
      } else {
        const double k = std::ceil((c - kOnLineCents - p) / equave) - 1.0;
        best = std::max(best, p + k * equave);
      }
    }
    return best;
  }
  // The absolute degree nearest to c; of two as near (within kOnLineCents) the lower pitch, of two at one pitch the
  // lower number. Any scale: its pitches in any order and beyond the equave, an equave that descends or is 1/1.
  int64_t nearest(double c) const {
    const bool repeats = equave != 0.0;
    int64_t bestDeg = 0;
    double bestDist = std::numeric_limits<double>::infinity(), bestPitch = 0.0;
    for (int32_t d = 0; d < size; ++d) {
      const double p = pitch(d);
      const double k0 = repeats ? std::floor((c - p) / equave) : 0.0;
      for (int j = 0; j < (repeats ? 2 : 1); ++j) {  // the two of this degree that c lies between
        const double k = k0 + j;
        const double at = p + k * equave;
        const double dist = std::abs(at - c);
        if (dist > bestDist + kOnLineCents) continue;
        const int64_t deg = static_cast<int64_t>(k) * size + d;
        if (dist < bestDist - kOnLineCents || at < bestPitch - kOnLineCents ||
            (at < bestPitch + kOnLineCents && deg < bestDeg)) {
          bestDist = dist;
          bestPitch = at;
          bestDeg = deg;
        }
      }
    }
    return bestDeg;
  }
  bool usable() const { return size > 0 && equave > 0.0 && std::isfinite(equave); }
};

}  // namespace pq::doc::detail
