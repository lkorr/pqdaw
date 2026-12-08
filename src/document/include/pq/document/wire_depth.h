#pragma once
// MD.1 (docs/plans/MD.md; SPEC §15 2026-12-05; model.h "Modulation wires"): the DEPTH law's normalisation. A Depth
// cable adds depth · n(source) to its knob's position, where n maps the source's DECLARED RANGE to 0 … 1 (unipolar) or
// −1 … 1 (bipolar). Every output declares its natural range where it can:
//   a meta module's output     meta::OutputSpec lo / hi (the Envelope 0 … 1, the Sampler's gate 0 … 1; waves and audio ±1)
//   a note source's output     gate, velocity 0 … 1; Hz is a physical unit (`units`: a new cable from it starts Raw)
//   a value block              its curve's range (a macro: 0 … 1)
//   a group's main output / Out what reaches its Out terminal, when exactly one cable does (followed through nested groups)
//   an atom block              MD.5: where the atom bounds its output — phasor, frac, gate_to_real, TD.1 transient
//                              0 … 1; abs ≥ 0; neg,
//                              mul, add, sub, min, max from their inputs' ranges (one Raw cable per input, followed);
//                              clip between two constants or knobs: lo … hi (EF.1: the Envelope Follower's Env);
//                              a signal times a knob (a value block: a level) keeps the signal's range — the Phase
//                              Accumulator's Out, Amplitude · frac(phasor + Phase), is 0 … 1
//   anything else              ±1 (other atom blocks, plugins, audio, a track's own signal, a group's In terminal)
// The Envelope module's `out` is declared 0 … 1 although it is envelope × `in`: as a modulation source it is the
// envelope (its `in` unwired or fed by a note's In, which gives it nothing: lower.h); with audio on `in` it is an audio
// signal, and a cable from it into a knob is then normalised as 0 … 1 (accepted, MD.5 #18: whether `in` carries
// anything is decided by the lowering, not here).
// A range below 0 is naturally bipolar: a new cable takes that polarity.

#include <cstdint>

#include "pq/document/model.h"

namespace pq::doc {

struct SourceRange {
  double lo = -1.0, hi = 1.0;
  bool units = false;  // a physical unit (Hz): no natural 0 … 1; a new cable adds Raw
  bool bipolar() const noexcept { return lo < 0.0; }
  friend bool operator==(const SourceRange&, const SourceRange&) = default;
};

// The declared range of what wire `w` carries (its source end; `w`'s target is not read).
SourceRange declaredRange(const Project& p, const Wire& w);

// n(s) = scale · s + offset for one unit of depth: unipolar maps [lo, hi] to [0, 1], bipolar to [−1, 1]. A degenerate
// range (hi ≤ lo, or not finite) is treated as ±1.
struct DepthMap {
  double scale = 1.0, offset = 0.0;
};
DepthMap depthMap(const SourceRange& r, bool bipolar) noexcept;

// Whether wire `w` ends on a KNOB as far as the document can tell: a value block's `value`, a meta module's param (not
// one of its inputs), a patch's or a plugin's param; not a main input, a group terminal, an atom block's input, a mixer
// or an Audio In. (A user patch's input is not told apart here: a Depth cable into it adds raw in the lowering.)
bool knobTarget(const Project& p, const Wire& w);

// The law, polarity and depth a NEW cable `w` takes (ops::connect and the other wire builders): Depth with depth
// kDefaultWireAmount and its source's natural polarity into a knobTarget, else Raw (and Raw from a source declared in
// units: keytracking Hz).
void defaultLaw(const Project& p, Wire& w);

}  // namespace pq::doc
