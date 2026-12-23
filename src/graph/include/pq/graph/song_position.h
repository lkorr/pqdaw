#pragma once

// AF.1 (docs/plans/AF.md): does what a compiled unit writes to an output depend on the SONG POSITION only? Auto-flatten
// may play a render in place of a track only then: what the render holds must be what the live circuit would play, however
// often the song was started, looped or stopped before. Decided from the typed, optimised patch (engine::CompiledUnit::
// typed) by walking back from the output — from atoms, never from a list of modules. Compiler / UI thread, not RT.
//
// ---- What is followed --------------------------------------------------------------------------------------------------
// Every input of every node on the way back, except those that cannot pass a value for the KNOWN values: literals, params
// the caller gives a value (no lane, no cable), and what is computed from them (partial evaluation: 0 · x = 0, false ∧ x,
// a select / mux / lerp with a known selector is the chosen side). transport.playing is known: true — a render only stands
// for a playing song. So a synced LFO's free phasor, which its switch shuts out, does not count.
//
// ---- What each node means ------------------------------------------------------------------------------------------------
//   song sources   literals, params (known or not: a lane is part of the song, a knob edit is a new song), transport.*,
//                  voice.*, clipPlayer; stateless atoms
//   fades          state that forgets: filters, delay lines, followers, windows, converters, convolution, one-shots: the
//                  same input gives the same output after a while. Fine if the inputs are.
//   per voice      any state of a voice (its lane restarts at its note's onset; infer() resets free phases there). Fine.
//   random         noise, noise_step; granular unless its sprays are known 0 and it is not in Cloud mode (its draws hang
//                  on the lane a note got): Noise — anywhere, also per voice (SongObstacle::voice tells them apart)
//   free phase     phasor, sine_hz, pulse, global sample players: FreePhase, unless their reset provably fires (below)
//   held           latch, samplehold, srff, dff, counter, schmitt: HeldState, unless what makes them forget provably
//                  fires; tff and clockdiv always (they count on)
//   plugin         Plugin: neither VST3 nor CLAP lets a plugin say that its output repeats
//   live input     trackInput, track.in, sidechain.in: LiveInput
//   a cycle        a global feedback loop: Feedback, unless it provably fades (loop gain below 1: see SongPosition::settle)
//   anything else  a solve block with global state, an atom not named here: Unknown
// PROVABLY FIRES: at every note (voice.trigger, through reducers, or, known switches) or at every bar line (the rising edge
// of transport.barPhase < k, 0 < k < 1). In a loop such a state repeats per lap only if a note / bar line lies inside it:
// needsNote / needsBar tell the caller to check that. (Before the first note / bar line after a start such a state is
// still what the last run left: live playback itself is not defined there; a change-over waits for the event.) A gate or an audio level crossing a threshold proves nothing.
//
// The answer is conservative: an obstacle is "not proven", an empty list is a proof (up to rounding).

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "pq/graph/infer.h"

namespace pq::graph {

enum class SongObstacleKind : uint8_t { Noise, FreePhase, HeldState, Feedback, Plugin, LiveInput, Unknown, Count };
std::string_view toText(SongObstacleKind k) noexcept;

struct SongObstacle {
  SongObstacleKind kind = SongObstacleKind::Unknown;
  NodeIndex node = kNone;  // in the typed patch
  bool voice = false;      // the node runs per voice
};

struct SongPosition {
  std::vector<SongObstacle> obstacles;  // every one on the way (each node once), in the order found
  std::vector<NodeIndex> inputs;        // the root `in`s reached: what they carry must pass the same question
  bool needsNote = false, needsBar = false;  // see above
  bool clips = false;                        // an audio clip player on the way
  bool convolves = false;                    // a convolve on the way: it settles in its impulse response's length
  // Seconds until the feedback loops on the way have faded by 60 dB (0: none).
  double settle = 0.0;
  bool ok() const noexcept { return obstacles.empty(); }
};

struct SongPositionOptions {
  double sampleRate = 48000.0;
  // The value of Param node n while nothing but an edit moves it; nullopt: it moves (a lane) or must not decide.
  std::function<std::optional<float>(NodeIndex n)> param;
};

// `ends`: root `out` / `export` nodes (or any node: its inputs are what is asked about).
SongPosition songPosition(const TypedPatch& typed, std::span<const NodeIndex> ends, const SongPositionOptions& options = {});

}  // namespace pq::graph
