#pragma once

// CD.1: a place in the signal path for blocks put down in the circuit (ops::placeInSeries, edit_devices.h).

#include <cstdint>

#include "pq/document/ids.h"

namespace pq::doc::ops {

// Several blocks go as one: the one of them whose main input none of the others feeds (`in`) and the one whose main output
// feeds none of the others (`out`).
struct SeriesEnds {
  DeviceId in, out;
};
struct SeriesPlace {
  // IntoWire: between the ends of `wire`. Before / After: at `block`'s main input / main output (Before with `mixer`: at that
  // track's mixer), taking over every cable there.
  enum class Kind : uint8_t { IntoWire, Before, After } kind = Kind::IntoWire;
  WireId wire;
  DeviceId block;
  TrackId mixer;
  bool guessed = false;  // IntoWire: a cable nearby, not one pointed at (ops::placeInSeries)
  friend bool operator==(const SeriesPlace&, const SeriesPlace&) = default;
};

}  // namespace pq::doc::ops
