#pragma once

// VS.46: whether an atom does to a SOUND at one of its inputs what a filter or a gain does: twice the sound gives twice the
// output, two sounds give the sum of what each gives, and a few milliseconds after it has ended nothing of it comes out any more.
// A property of the atom, whatever its other inputs are; that these move no faster than a hand on a knob is for the caller to see to.
// What is made of such atoms alone can change places with an EQ that treats all channels alike, automated or not
// (pq/document/paint_eq.h): before a stereo imager it does what it does behind it.
// An atom that is not in the table (linear_rule.cpp) is none: a new one has to say that it is, and one that was forgotten costs an EQ
// too many, not a wrong sound. A delay line is linear, but it keeps the sound: automation before it is heard late behind it.
// Not the response rules (response_rule.h): those know a tanh's slope at 0, and an svf's while a sound moves its cutoff.

#include <cstdint>
#include <span>

#include "pq/graph/atoms.h"
#include "pq/graph/patch.h"

namespace pq::graph {

struct LinearRule {
  uint32_t sums = 0;      // bit i: input i takes a sound, at several of them at once if need be
  uint32_t product = 0;   // two inputs that are multiplied: a sound at one of them, never at both
  bool response = false;  // it keeps a sound as long as its impulse response is (`convolve`): the caller knows which one that is
  bool takes(const AtomSignature& s, uint32_t input) const noexcept;  // a variadic atom's last input goes for its repeats
};
// Null: not one of these. O(1), no lock.
const LinearRule* linearRule(AtomId atom) noexcept;

// How late a sound comes out of atom `s` by what it reports (AtomSignature::latency), in frames at 48 kHz. `constants`: what its inputs
// are, NaN where one is no constant: then NaN, if it reports anything.
double lateFrames(const AtomSignature& s, std::span<const double> constants) noexcept;

// What a sound at input node `in` of `p` meets on its ways to output node `out`.
struct SoundPath {
  bool linear = false;    // nothing but such atoms, no loop, and what else reaches them is made of the inputs, params and constants
                          // of `p` alone: no oscillator, no sample, no transport. All ways are equally late. (No way there at all: false.)
  bool response = false;  // … with one of the `response` kind among them
  double late = 0.0;      // … how late: lateFrames, summed
};
SoundPath soundPath(const Patch& p, NodeIndex in, NodeIndex out);

}  // namespace pq::graph
