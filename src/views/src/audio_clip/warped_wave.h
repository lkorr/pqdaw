#pragma once

// ZW.8: where the waveform of a warped clip comes from in the sample view (SampleDisplay). The view's axis is the clip's
// CONTENT, in ticks: the ruler, the warp markers, the transients and the clip's ends lie on it, and the sample goes on past what
// the clip plays. What it does play is drawn from the clip's rendered audio, the very render its track draws (pq/views/waveforms.h
// "RENDERED waveforms"): a place of the content sounds at one song tick of a pass over it, so in one frame of the render.
//
//   Now    the clip's render: whole, or the parts of it that have arrived
//   Last   until then its render before, stretched to the clip as it is now (a marker or a knob is being dragged): the source
//          frame under a place now, where the older clip had that frame, and what played there
//   File   the sample through the warp law: what the clip does not play, and what no render holds
//
// Pure (no view, no cache): SampleDisplay looks the renders up and draws the pieces. UI thread.

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "pq/core/time.h"
#include "pq/document/model.h"
#include "pq/views/waveforms.h"

namespace pq::views::audio_clip {

// One pass of a clip over its content: ticks c0 … c1 of it, c0 heard at song tick `song`, from there forwards (dir 1) or, in
// a reversed clip, backwards (−1).
struct PlayedPass {
  double c0 = 0.0, c1 = 0.0;
  double song = 0.0, dir = 1.0;
  double songAt(double content) const noexcept { return song + dir * (content - c0); }
  double contentAt(double tick) const noexcept { return c0 + dir * (tick - song); }
};
struct PlayedPasses {
  std::array<PlayedPass, 2> pass{};
  uint32_t count = 0;
  std::span<const PlayedPass> view() const noexcept { return {pass.data(), count}; }
};
// The content a warped clip plays from `offset` ticks into its window on (0: all of it), each place where it is played first, in
// the order of the content: at most two passes, whatever the loop.
PlayedPasses playedPasses(const doc::AudioClip& c, Ticks offset = 0) noexcept;

enum class WaveFrom : uint8_t { File, Last, Now };
inline constexpr size_t kWaveFroms = 3;
// Content ticks c0 … c1 show frames f0 … f1 of `from` (f1 < f0: backwards), linear between.
struct WavePiece {
  double c0 = 0.0, c1 = 0.0;
  double f0 = 0.0, f1 = 0.0;
  WaveFrom from = WaveFrom::File;
};
struct WaveSources {
  const RenderedWave* now = nullptr;     // this clip's whole render
  const PartialWave* parts = nullptr;    // without one: what arrived of it
  const RenderedWave* last = nullptr;    // and the render before (RenderedWave::clip: the clip it was made of, of the same sample)
};
// The pieces of content ticks [c0, c1), in order and without a gap, into `out` (cleared). `rate`: the sample's; `tempo`: the
// song's; `played`: in the order of the content; `step`: a render's pieces are at most this long where the tempo changes.
void wavePieces(const doc::AudioClip& clip, double rate, const TempoMap& tempo, std::span<const PlayedPass> played,
                const WaveSources& src, double c0, double c1, double step, std::vector<WavePiece>& out);

}  // namespace pq::views::audio_clip
