#pragma once
// MD.1 (docs/plans/MD.md; SPEC §15 2026-12-05; model.h "Modulation wires"): the DEPTH law's normalisation. A Depth
// cable adds depth · n(source) to its knob's position, where n maps the source's DECLARED RANGE to 0 … 1 (unipolar) or
// −1 … 1 (bipolar). Every output declares its natural range where it can:
//   a meta module's output     meta::OutputSpec lo / hi (the Envelope 0 … 1, the Sampler's gate 0 … 1; waves and audio ±1)
//   a note source's output     gate, velocity 0 … 1; Hz a PITCH (below)
//   an instrument group's In   BR.AL: the note's Hz (lower.h "Modulation wires": into a knob it reads the note's Hz),
//                              a PITCH.
//   any other group's In       BR22.C: what its one main cable brings, followed (the Hz into a VCA is a PITCH out of it;
//                              its gain moves the pitch: half the Hz is an octave down)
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
// BR.AL: a PITCH source (a frequency: the notes' Hz) is normalised by its pitch, not its Hz — n is linear in cents
// across kPitchOctaves below and above middle C (lo … hi in Hz: C−1 … C9 at 12-EDO's middle C = 261.6 Hz, outside
// clamped by the knob's own clamp), naturally bipolar (middle C = the knob). The lowering takes the cents first
// (hz_to_cents(max(hz, kPitchFloorHz), kPitchCentreHz): one op per sample where the source is per sample), then the
// same muladd as any Depth cable (BR22.C: a control outside the voices takes the newest note's pitch, holds it while no
// note plays, and reads middle C before the first): depth · (scale · cents + offset). So a bipolar depth d moves the knob d / 5 of its
// travel per octave — keytracking on any knob (a release, a cutoff on its log curve, a drive).

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "pq/core/id_map.h"
#include "pq/document/model.h"

namespace pq::doc {

inline constexpr double kPitchCentreHz = 261.6255653005986;  // middle C (12-EDO, A = 440)
inline constexpr double kPitchOctaves = 5.0;                  // each side of it
inline constexpr double kPitchFloorHz = 1.0;                  // below: read as 1 Hz (no note: 0 Hz has no pitch)

struct SourceRange {
  double lo = -1.0, hi = 1.0;
  bool pitch = false;  // BR.AL: a frequency (lo … hi in Hz), normalised by its pitch (above)
  bool bipolar() const noexcept { return pitch || lo < 0.0; }
  friend bool operator==(const SourceRange&, const SourceRange&) = default;
};
// The pitch range: middle C ± kPitchOctaves, in Hz.
SourceRange pitchRange() noexcept;

// The declared range of what wire `w` carries (its source end; `w`'s target is not read).
SourceRange declaredRange(const Project& p, const Wire& w, const IdMap<const Device*>* byId = nullptr);  // (`byId`: every block of `p`, if at hand)

// BR25.E (edit_paths.h "Sound stays"): what block `d` gives at its main output while SOUND (−1 … 1) reaches its main input;
// `voices`: it runs per voice there. As the declared range, but for what an engine declares about its inputs: one its main
// input multiplies (InputDefault::One: the Envelope's `in`) gives that times its range, and one whose gate is the voice's
// (InputDefault::VoiceGate) gives 0 where there is no voice and nothing is wired to it. Nullopt: the document cannot tell.
// `asked` (optional): set when `voices` mattered; left alone, the answer is the same with either.
std::optional<SourceRange> rangeFromSound(const Project& p, DeviceId d, bool voices, bool* asked = nullptr);

// n(s) = scale · s + offset for one unit of depth: unipolar maps [lo, hi] to [0, 1], bipolar to [−1, 1]. A degenerate
// range (hi ≤ lo, or not finite) is treated as ±1. A pitch range: s is the source in CENTS from kPitchCentreHz.
struct DepthMap {
  double scale = 1.0, offset = 0.0;
};
DepthMap depthMap(const SourceRange& r, bool bipolar) noexcept;

// Whether wire `w` ends on a KNOB as far as the document can tell: a value block's `value`, a meta module's param (not
// one of its inputs), a patch's or a plugin's param; not a main input, a group terminal, an atom block's input, a mixer
// or an Audio In. (A user patch's input is not told apart here: a Depth cable into it adds raw in the lowering.)
bool knobTarget(const Project& p, const Wire& w);

// BR20.B: whether wire `w` carries a note's Hz as far as the document can tell: a pitch note output, an instrument
// group's In, or what groups (main input → In → … → Out → main output) and atom blocks pass on of one, followed
// upstream (a Matrix, Lanes or a Math module fed by the In). Not through knobs, engines or plugins.
bool carriesNoteHz(const Project& p, const Wire& w);

// Wires by the device id at one end, each device's in the order given: SS.8b: one list and one table of ranges, not a list per device
// (a song of 78,000 cables was 40,000 of them, several times per edit of its structure). Points at the wires, which outlive it. An end
// that is no device (a mixer's, a note source's) is under id 0.
class WiresByEnd {
public:
  WiresByEnd() = default;
  WiresByEnd(std::span<const Wire* const> wires, DeviceId Wire::*end);
  WiresByEnd(const WireList& wires, DeviceId Wire::*end);
  std::span<const Wire* const> of(DeviceId d) const noexcept {
    const auto it = at_.find(d.value);
    return it != at_.end() ? std::span<const Wire* const>(wires_).subspan(it->second.first, it->second.count) : std::span<const Wire* const>();
  }

private:
  struct Range {
    uint32_t first = 0, count = 0;
  };
  template <class Each>
  void make(size_t n, DeviceId Wire::*end, Each&& each);
  std::vector<const Wire*> wires_;
  IdMap<Range> at_;
};

// AQ.11: whether what wire `w` carries is a CONTROL signal as far as the document can tell: it moves by steps and ramps
// (knobs, macros, automation, notes, envelopes), never at audio rate. Followed upstream; everything on the way must be
// one of
//   a MIDI track's notes or a note device; a value block; a group (its terminals pass on what reaches them)
//   a meta module's output declared so (meta::OutputSpec::control: the Envelope's), when all that reaches the module is
//   an atom block that makes no frequencies of its own (arithmetic, smoothing, lane and voice picks: a VCA's ×)
// A block switched off, a plugin, a mixer output, an oscillator, a phase: no. `into`: the project's wires by target
// device id, when the caller has them (else each block visited is one walk of the wire list).
using WiresByTarget = WiresByEnd;
bool carriesControl(const Project& p, const Wire& w, const WiresByTarget* into = nullptr);

// The law, polarity and depth a NEW cable `w` takes (ops::connect and the other wire builders): Depth with depth
// kDefaultWireAmount and its source's natural polarity into a knobTarget, else Raw. BR20.B: a cable that carriesNoteHz
// but whose source is not declared a pitch starts at depth 0, bipolar (normalised as ±1, any depth would throw the knob
// to its end); a declared pitch keeps the keytracking law above.
void defaultLaw(const Project& p, Wire& w);

}  // namespace pq::doc
