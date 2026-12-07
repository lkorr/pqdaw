#pragma once

// The Convolution Reverb's BUILT-IN IMPULSE RESPONSES and what its face shows of an IR (CV.2; docs/plans/CV.md,
// pq/dsp/convolve.h). No binary assets: every built-in is generated, deterministically (fixed seeds, double arithmetic),
// off the audio thread on the link's IR prep path, then prepared like a sample (prepareIr: trim, reverse, stretch,
// decay, normalise).
//
// ---- The set ----------------------------------------------------------------------------------------------------------
// Each is stereo (an independent noise per channel) and BAND-SPLIT: white noise split by a Linkwitz–Riley tree (24 dB /
// octave, crossovers at 250 Hz, 4 kHz and 10 kHz) into four bands, each under its own exponential decay (its RT60: the
// mid band's is the IR's nominal RT60, the low band's longer, the highs' shorter, as air and walls absorb), a build-up
// ramp, then summed. On top:
//   Room     0.55 s — dense EARLY REFLECTIONS (2 … 28 ms, ±, falling with distance), a quick build-up
//   Hall     2.6 s  — sparse early reflections (12 … 70 ms), a slow 60 ms build-up, dark highs
//   Plate    2.0 s  — no reflections, dense from the first ms, bright and even across the bands (a steel plate)
//   Chamber  1.25 s — early reflections 4 … 45 ms, a mid-forward decay (hard walls)
//   Spring   2.1 s  — a DISPERSIVE CHIRP TRAIN: every round trip of the spring (L 31 ms, R 37 ms) returns a chirp falling
//                     from 4.5 kHz to 180 Hz that is longer each trip (dispersion grows with the distance travelled),
//                     the trips decaying at the RT60, over a quiet diffuse tail; band-limited 120 Hz … 5 kHz
// RT60 here: T30 of the 500 Hz … 2 kHz band (measureRt60), the usual mid-frequency figure. Each built-in's measured
// RT60 is within 10 % of its nominal one (tests/dsp/test_convolve.cpp, tests/app/test_convolution.cpp).
//
// ---- What the face shows (ConvIrSummary) --------------------------------------------------------------------------------
// The link summarises every IR it prepares (summariseIr): the SOURCE's envelope (the whole IR before Start / Length /
// Reverse: the face dims the trimmed parts and mirrors the kept one), its length, and the PREPARED IR's measured RT60.
// The views read it through ViewContext::convolverIr — never the audio thread's engine.
//
// Threads: all of it allocates (non-RT); any thread.

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

#include "pq/dsp/convolve.h"

namespace pq::dsp {

enum class ConvBuiltin : uint8_t { Room = 1, Hall, Plate, Chamber, Spring };
inline constexpr uint32_t kConvBuiltinCount = 5;
inline constexpr ConvBuiltin kConvDefaultBuiltin = ConvBuiltin::Hall;
struct ConvBuiltinInfo {
  std::string_view name;
  double rt60 = 0.0;  // nominal (seconds): the mid band's decay
};
// `k` outside 1 … kConvBuiltinCount: the default's.
const ConvBuiltinInfo& convBuiltinInfo(ConvBuiltin k) noexcept;
ConvBuiltin convBuiltinOf(double v) noexcept;  // a stored number → a built-in (invalid: the default)

// Non-RT, deterministic: built-in `k` at `rate`, energy-normalised (kConvEnergy per channel), stereo.
ConvIr builtinIr(ConvBuiltin k, double rate);

// Non-RT: the RT60 of `ir` (seconds): T30 — the Schroeder backward-integrated energy of its 500 Hz … 2 kHz band (both
// channels summed), a least-squares line through −5 … −35 dB, extrapolated to −60 dB; T20 (−5 … −25 dB) when the decay
// does not reach −35 dB. 0: too short or too flat to tell.
double measureRt60(const ConvIr& ir);

// The face's view of one IR (see above).
inline constexpr uint32_t kConvEnvelopeBins = 256;
struct ConvIrSummary {
  std::array<float, kConvEnvelopeBins> peak{};  // the source's |x| peak per bin (both channels), 1 = the loudest bin
  double seconds = 0.0;                         // the source's length
  double rt60 = 0.0;                            // the prepared IR's (measureRt60; 0: none)
  double preparedSeconds = 0.0;                 // the prepared IR's length
  uint64_t key = 0;                             // what it was made from (pq/meta/convolver.h convolverIrKey)
};
// The source's part of a summary: its envelope and length (independent of the prep params: the link keeps it per
// source, so a prep edit does not rescan the source).
struct ConvIrEnvelope {
  std::array<float, kConvEnvelopeBins> peak{};
  double seconds = 0.0;
};
// Non-RT: `in` = `channels` (1 or 2) pointers to the source's `frames` frames at `rate` (one pass, no division per frame).
ConvIrEnvelope convIrEnvelope(const float* const* in, uint32_t channels, uint32_t frames, double rate);
// Non-RT: the summary of `prepared` (what prepareIr made of the source whose envelope is `source`).
ConvIrSummary summariseIr(const ConvIrEnvelope& source, const ConvIr& prepared, uint64_t key);

}  // namespace pq::dsp
