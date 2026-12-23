#pragma once

// The audio sequence image (T5.4; docs/plans/M5.md T5.4): what the timeline's clip player (pq/engine/clip_player.h)
// plays on each clip slot, as an immutable image built off the audio thread and published like a SequenceImage
// (Timeline::publishAudio). The engine never includes `document`: the app turns doc::lowerAudioTrack's AudioTrackDesc
// into the plain data below (one AudioTrackDesc per clip slot) and hands over the samples the clips read.
//
// ---- Placement (song samples at the engine rate sr; the tempo map the image was built with) ------------------------
// A clip's BODY is [S0, S1) with S0 = ticksToSamples(start), S1 = ticksToSamples(start + length): a clip starts on
// exactly the sample its start tick rounds to, whatever the tempo map (the sample-exact placement criterion).
//   Off      source position (frames, fractional) at song sample s:
//              forward  f(s) = contentStartFrame + (s − S0) · k        k = speed / sr (source frames per output frame)
//              reverse  f(s) = contentStartFrame + (S1 − 1 − s) · k    (the forward frames, mirrored in the sample
//                                                                      domain: at k = 1 exactly the forward frames
//                                                                      backwards; doc::sourceFrameAt's continuous
//                                                                      mirror is within one frame of it)
//            computed in 32.32 fixed point from an anchor and an integer step (no accumulation, so a position depends
//            on s alone: renders are bit-identical whatever the block size).
//            AQ.19, at the file's own speed (speed = the file's rate): the clip plays WHOLE frames of the file at the
//            engine's rate. The file's first frame (reversed: its place past the clip's end) sits on the song sample its
//            instant rounds to, whichever part of the file the clip plays: at most half a sample from f(s), and both
//            halves of a split go on exactly where the other stops, forwards and reversed. A file at the engine's rate is
//            then copied; one at another rate is resampled at these places, or copied once its sample has a copy at
//            the engine's rate (media::SampleAtRate, the same reads made once): ~10 → ≤ 1 ns per frame.
//   RePitch  f(s) = W(clipContentAt(contentStart, loop, o)) with o = samplesToTicks(s) − start (reverse: length − o)
//            and W the warp law content tick → source frame (T6.3: piecewise linear through the clip's WarpSegments,
//            one implied segment through (0, 0) at framesPerTick without markers), evaluated exactly at the ends of a
//            fixed 64-sample grid and linear in between (the rate is constant within a cell: under a tempo ramp the
//            speed is re-anchored each cell, so nothing drifts), cells split where the loop wraps and where the
//            content crosses a segment boundary (both found from the cell's law, never tested per sample).
//   Beats, Tones, Texture (T6.3, time-stretch): the same law f(s) says WHICH source plays at s, but the source is read
//            at its own pitch (× pitchRatio: rate r = pitchRatio · fileRate / sr), so its duration follows the tempo
//            and its pitch does not:
//     Beats  the content is cut into slices at boundaries B_j (the Beats grid `granulation`, or the sample's
//            transients when it is 0; plus every warp marker and the loop's ends); a slice pass starts at the song
//            sample where the content reaches B_j (its warped time) and reads from W(B_j) at rate r. Slices crossfade
//            over 2 ms (equal gain: the next slice fades in from its entry while the previous one plays on and fades
//            out); a slice the next one cuts before (or within the crossfade of) its natural end (W(B_{j+1}) − W(B_j)
//            frames) reads on naturally through its fade-out (seamless at the source's tempo); one that reaches it
//            first stops with a fade (dsp::WarpSliceLoop Off), loops its second half forward (declicked) or back and forth;
//            `envelope` < 100 holds a slice for that % of its gap and fades it to 0 at the next slice. Reverse plays
//            each slice backwards from its end.
//     Tones / Texture  granular overlap-add: grains of N = grainSeconds · sr output frames (even), one every H = N / 2
//            song samples, periodic Hann windows (they sum to 1); grain k covers [bodyStart + (k − 1)·H,
//            bodyStart + (k + 1)·H), is centred at C_k = bodyStart + k·H and reads around P_k = f(C_k) at rate r.
//            Tones moves P_k by the lag (within ±H·r / 2, ≤ 12 ms) whose source best continues grain k − 1
//            (pq/dsp/warp.h warpBestLag, WSOLA), so a MONOPHONIC periodic source keeps its pitch exactly (the lags
//            chain from the voice's first grain). One lag per grain can continue only one period: a chord's partials
//            drift (M6 review M12: a 220 / 277 / 330 Hz triad at 97 BPM, +20 / −0.6 / −5.6 ¢, the 220 Hz partial at
//            0.28 of its level; tests/engine/test_warp.cpp pins it). Chords and mixes: Complex. Texture jitters P_k by ±flux % · H · r (warpJitter, seeded per clip), unaligned.
//     Every slice / grain position is anchored at a song sample that depends on the clip alone (its entry, its grain
//     start), so renders are bit-identical whatever the engine block.
//     Complex / Complex Pro (T6.5): a phase vocoder (signalsmith-stretch, pq/dsp/stretch_pool.h) only stretches
//            time: it reads the source continuously along the law, unfolded through loop wraps (φ(s) = f(s) + folds ·
//            loop span in frames), and its output frame y is the analysis centred on φ(t(y)), t(y) = tA + y / r. The
//            pitch is a resampling of that output at rate r (the windowed sinc; a copy at r = 1): song sample s reads
//            vocoder frame (s − tA) · r, so the pitch is exact (the library's own transpose estimates each peak's
//            frequency and was 2 ¢ off at +3 steps of 31-EDO, 8 ¢ at +7 st). The vocoder runs in chunks of
//            dsp::kComplexChunk of its frames on a grid fixed by the voice's start (each chunk's input up to
//            φ(t(chunk end + outputLatency)) + inputLatency), so the rate follows the warp segments and the tempo per
//            chunk and a render is the same whatever the block. Complex Pro adds formant preservation: the vocoder
//            shifts the formants by pitchRatio^(−formants %), which the resampling brings back, over a spectral
//            envelope of order `formantEnvelope`. No free stretcher: the voice plays as Tones (its grain fields are
//            prepared).
// ---- Clip warp (GR.13; docs/plans/GR.md "GR.13", pq/core/time_warp.h addClipWarps) --------------------------------
// Under its track's groove warp R a clip carries its own warp Rc (written song ticks → played song ticks;
// AudioClipDesc::warp, a range into AudioBuildOptions::warps, copied into the image): the straight-line interpolation
// of R through the clip's ANCHORS — its start, its end, every warp marker occurrence inside it (each loop pass), the
// edges of its crossfade windows and (GL.3) the groove's division points inside it (R's knots; one within 1/8 of a
// division of a marker gives way to it). An anchor a plays at R(a); between two anchors the rate is constant. The app builds it (pq::addClipWarps; setClipWarps
// below does it from a slot's descriptions).
//   The clip MOVES: every placement above (S0, S1, a cut end, fades, crossfade windows) is the sample of Rc(tick), so
//   its body is [Rc(start), Rc(end)) and adjacent clips stay adjacent (both use R at the shared edge; both clips of a
//   crossfade have the window's ticks as anchors, so the window is the same samples and the laws agree over it).
//   RePitch  the clip offset at song sample s is o(s) = Rc⁻¹(samplesToTicks(s)) − start (real-valued on Rc's linear
//            piece), so position and rate follow Rc⁻¹: the rate (and pitch) changes only at an anchor. The 64-sample
//            cells are also cut at Rc's knots (in samples), so a cell is linear and exact.
//   Beats / Tones / Texture / Complex / Complex Pro  slice entries (sampleAtOffset: through Rc), grain centres and the
//            vocoder's φ(s) come from the same o(s) while the source is still read at the clip's pitch rate r: pitch
//            stays, the stretch amount changes only at an anchor.
//   Off      content untouched: the natural rate, the plain law f(s) from the moved S0 = sample of R(start) (bit-equal
//            samples to the unwarped clip, shifted). Its fades keep their seconds. It ends where the groove puts its
//            end (R(end): the next clip's start) if that comes first, else after its own seconds (a gap, never content
//            past its end); into a crossfade it plays on to the window. Rc is not read at RT (Clip::warped false).
// A looped clip needs nothing more: each pass's markers are anchors. A clip whose anchors all sit where R(a) = a has
// the empty range: unwarped (Clip::warped false: the code paths above, bit-identical). A warped clip pays one warp
// seek per RePitch cell / slice / grain / vocoder chunk (integer, no per-sample work); Off pays nothing.
// The clip PLAYS over [P0, P1) ⊇ body: a crossfade with the previous clip (crossfadeIn, centred on the boundary)
// starts it early, one with the next clip lets it play on (the source laws simply continue).
//
// ---- Envelope (one product per output frame, fused into the resampler's output pass) ------------------------------
//   (the law is pq/core/clip_envelope.h, shared with the arrangement's waveform drawing: SX.3)
//   gain                                  linear (0 = silence: the clip renders nothing)
//   × fade in   over [S0, S0 + F_in)      the automation curve law (Q39, pq/core/automation_curve.h) from 0 to 1
//   × fade out  over [S1 − F_out, S1)     the same law from 1 to 0
//   × crossfade in / out                  equal power (sin / cos of π/2 · u over the window; the two clips' windows
//                                         are the same samples, so the gains are exactly complementary in power) for
//                                         unrelated material; equal gain (u / 1 − u: complementary in amplitude) when
//                                         the two clips read the same sample with one continuous source law across the
//                                         window (a split crossfaded back together: the material is identical, so
//                                         equal power would swell by +3 dB; M5 review M7, QUESTIONS Q?-T5.x-fix-a)
//   × loop-wrap declick (RePitch loops)   linear over `declick` frames on both sides of every wrap
// Edge declicks (AudioBuildOptions::edgeDeclick, the plan's "create fades on clip edges", 2 ms): an edge without a
// crossfade whose user fade is shorter than the declick gets a linear declick of that length instead. An edge with a
// crossfade has neither a user fade nor a declick: the crossfade replaces both. Fades are clamped to the body
// (doc::lowerAudioTrack clamps them in ticks already).
//
// ---- Samples ----------------------------------------------------------------------------------------------------
// ClipSample: a pool entry (media::PooledSample: its residency is re-read every block, so a demotion to streaming is
// followed) or a fixed in-memory view (tests, previews), plus an owner the image keeps alive. A clip whose sample is
// missing (or not playable) renders nothing.

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <vector>

#include "pq/core/clip_envelope.h"
#include "pq/core/clip_time.h"
#include "pq/core/result.h"
#include "pq/core/time.h"
#include "pq/core/time_warp.h"
#include "pq/dsp/warp.h"
#include "pq/media/sample_pool.h"
#include "pq/media/stream.h"

namespace pq::engine {

struct ClipSample {
  std::shared_ptr<const media::PooledSample> pooled;  // non-null: read pooled->view() (current residency)
  media::SampleView fixed;                            // pooled null: these frames ([−guard, frames + guard) readable)
  std::shared_ptr<const void> owner;                  // keeps `fixed`'s frames alive
  // The frames to read now (media::SampleCursor's Sample concept). RT-safe: one acquire load for a pool entry.
  const media::SampleView& view() const noexcept { return pooled ? pooled->view() : fixed; }
  // AQ.19: the sample's copy at `rate`, if the pool has made it (media::SampleAtRate), or null. RT-safe: one acquire load.
  const media::SampleView* atRate(double rate) const noexcept {
    const media::SampleAtRate* r = pooled ? pooled->atRate() : nullptr;
    return r != nullptr && static_cast<double>(r->view.sampleRate) == rate ? &r->view : nullptr;
  }
  // The same sample in two images (a swap keeps a playing voice only on the same sample).
  bool sameAs(const ClipSample& o) const noexcept {
    return pooled ? pooled == o.pooled : (!o.pooled && fixed.data[0] == o.fixed.data[0] && fixed.frames == o.fixed.frames);
  }
};

// The warp modes, the slice loop and the stretch settings are dsp::AudioWarp / WarpSliceLoop / WarpSettings
// (pq/dsp/warp.h: one of each for the document, this image and the Sampler).

// T6.3: one piece of a warped clip's law content tick → source frame as the caller describes it: from content tick
// `content0` on (the first segment also before it), frame = frame0 + (content − content0) · framesPerTick (> 0).
// The image keeps them as the law's segments (dsp::WarpSeg, Clip::law).
struct WarpSegment {
  Ticks content0 = 0;
  double frame0 = 0.0;
  double framesPerTick = 0.0;
  friend constexpr bool operator==(const WarpSegment&, const WarpSegment&) noexcept = default;
};

// One clip as the document lowered it (doc::AudioClipDesc, plain data).
struct AudioClipDesc {
  uint32_t id = 0;              // the document's clip id (an image swap keeps a playing clip by id)
  uint32_t sample = 0;          // index into the build's samples (out of range: silent)
  Ticks start = 0;
  Ticks length = 1;
  dsp::AudioWarp warp = dsp::AudioWarp::Off;
  bool reverse = false;
  bool playable = true;         // false: silent (inactive clip, missing sample)
  // Off.
  double contentStartFrame = 0.0;  // the source frame at the clip start (forward)
  double speed = 0.0;              // source frames per second (the file's rate × transpose × detune)
  // Warped (RePitch and the time-stretch modes).
  Ticks contentStart = 0;
  ContentLoop loop;
  double framesPerTick = 0.0;      // source frames per content tick (the implied segment when `segments` is empty)
  std::vector<WarpSegment> segments;  // T6.3: the warp markers' law (by content0; empty: one implied segment)
  dsp::WarpSettings stretch;       // T6.3: Beats / Tones / Texture (pq/dsp/warp.h)
  std::span<const double> transients;  // T6.3: Beats with granulation 0: the sample's onsets (source frames, ascending;
                                       // the caller keeps them alive until build returns; empty: the 1/16 grid)
  // Envelope (ticks; doc::lowerAudioTrack has clamped them).
  float gain = 1.0f;
  Ticks fadeIn = 0, fadeOut = 0;
  float fadeInCurve = 0.0f, fadeOutCurve = 0.0f;
  Ticks crossfadeIn = 0;           // with the previous clip of the slot (adjacent: it ends at `start`)
  Ticks cutEnd = 0;                // > 0: the clip stops sounding here (the next clip's start); content laws keep `length`
  // FZ.2: false: no edge declick at either end (AudioBuildOptions::edgeDeclick), only the clip's own fades. A frozen
  // track's render starts at song sample 0 with whatever sounded there, and must play exactly as rendered.
  bool declick = true;
  // GR.13 ("Clip warp"): the clip's warp Rc in AudioBuildOptions::warps (empty: unwarped).
  WarpRange region;
};

struct AudioTrackDesc {
  uint32_t id = 0;                    // the track (informational)
  std::vector<AudioClipDesc> clips;   // by start
};

struct AudioBuildOptions {
  double sampleRate = 48000.0;  // the engine rate (the timeline's)
  bool edgeDeclick = true;      // linear fades of declickSeconds at clip edges without a longer fade or a crossfade
  double declickSeconds = kClipEdgeDeclickSeconds;  // pq/core/clip_envelope.h (the views draw the same)
  WarpPool warps;               // GR.13: every warp the clips' ranges name (copied into the image)
  // AQ.21: TempoImage::serial() of the tempo image with build's `tempo` (0: none in particular). The timeline takes the
  // image together with that map, never before it (Timeline::publishAudio).
  uint64_t tempoSerial = 0;
};

// GR.13: sets every clip's warp of a slot under its track's groove warp `r` (pq::addClipWarps into `pool`, which
// becomes AudioBuildOptions::warps), the markers being the content ticks its `segments` start at. Tests, benches and
// callers without the document's markers (the app passes doc::audioClipWarps' ranges: every marker). `r` must not
// be a view of `pool`. Off-thread.
void setClipWarps(AudioTrackDesc& slot, const TimeWarp& r, WarpPool& pool);

class AudioSequenceImage {
public:
  static constexpr uint32_t kNoSample = 0xFFFFFFFFu;

  // One clip, everything the player needs in song samples (see the file comment).
  struct Clip {
    uint32_t id = 0;
    uint32_t sample = kNoSample;     // index into samples(); kNoSample: silent (never started)
    dsp::AudioWarp warp = dsp::AudioWarp::Off;
    bool reverse = false;
    bool looped = false;             // RePitch with an active loop
    SampleTime bodyStart = 0, bodyEnd = 0;
    SampleTime playStart = 0, playEnd = 0;
    // Envelope: fade in over [bodyStart, inEnd) (curve inCurve; 0 = linear), fade out over [outStart, bodyEnd),
    // crossfade windows [xinStart, xinEnd) (in) and [xoutStart, xoutEnd) (out; empty: none), equal power unless
    // xinLinear / xoutLinear (equal gain: the two clips continue one source law).
    bool xinLinear = false, xoutLinear = false;
    float gain = 1.0f;
    float inCurve = 0.0f, outCurve = 0.0f;
    SampleTime inEnd = 0, outStart = 0;
    SampleTime xinStart = 0, xinEnd = 0, xoutStart = 0, xoutEnd = 0;
    SampleTime flatStart = 0, flatEnd = 0;  // the static envelope is exactly `gain` on [flatStart, flatEnd)
    // Off: f(s) = anchor + (s − bodyStart) · step in 32.32 (reverse: step < 0, anchor = f(bodyStart)).
    int64_t anchor = 0;
    int64_t step = 0;
    // AQ.19: at the file's own speed: the frame at bodyStart of the file at the engine's rate; frame whole ± (s − bodyStart)
    // plays at s, and f(s) is its place in the file.
    bool natural = false;
    int64_t whole = 0;
    // Warped (RePitch and the time-stretch modes).
    Ticks start = 0, length = 1, contentStart = 0;
    ContentLoop loop;
    double framesPerTick = 0.0;      // the first segment's (informational)
    uint32_t segFirst = 0, segCount = 0;  // segments() (≥ 1 for a warped clip)
    // SM.15: the warp law W of a warped clip (pq/dsp/warp.h WarpLaw over segments(), with the content loop): content
    // tick → source frame (frameAt), its inverse (contentAt), fold / folds / unfoldedFrameAt. Built with the image.
    dsp::WarpLaw law;
    double maxRate = 1.0;            // the largest |rate| the clip can read at (its stretch tables are prepared)
    double peakRate = 1.0;           // the same without the tables' margin (T5.x-perf-audio: which mips it needs)
    // T6.3, the time-stretch modes.
    int64_t pitchStep = 0;           // 32.32 source frames per output frame (r > 0; the direction is `reverse`)
    double pitchRate = 1.0;          // r
    uint32_t grain = 0, hop = 0;     // Tones / Texture: N, H = N / 2 (output frames)
    uint32_t winFirst = 0;           // window(): the Hann window of `grain` frames
    uint32_t alignLags = 0;          // Tones: ±alignLags source frames searched per grain (0: no alignment)
    uint32_t alignLen = 0;           // Tones: source frames compared
    double jitter = 0.0;             // Texture: grain position jitter in source frames at most (flux % · H · r)
    uint32_t seed = 0;
    uint32_t sliceFirst = 0, sliceCount = 0;  // Beats: sliceContent() / sliceFrame()
    dsp::WarpSliceLoop sliceLoop = dsp::WarpSliceLoop::Off;
    float envelope = 100.0f;
    // Complex / Complex Pro at the source's own tempo and pitch over all it plays (the law within half a frame of a
    // straight read): a voice that starts on it reads the file as a Warp Off clip does (anchor, step, natural and whole
    // above are set), without a stretcher.
    bool plain = false;
    // T6.5 Complex / Complex Pro (the stretcher's settings, pq/dsp/stretch_pool.h StretchParams; the grain fields
    // above are Tones', the fallback when no stretcher is free).
    double formantFactor = 1.0;    // the vocoder's formant shift: pitchRatio^(−formants) (the resampling adds pitchRatio)
    double formantBase = 0.0;      // cycles per sample (1 / formantEnvelope); 0 without formant processing
    // GR.13 (see "Clip warp"): the clip's warp Rc (warped modes); warped false: unwarped, or Warp Off (Rc placed the
    // clip at build and is not read again). warpKey: a hash of Rc's pieces over the clip's play range (0 unwarped; a
    // swap keeps a voice only on the same key).
    TimeWarp region;
    bool warped = false;
    uint64_t warpKey = 0;
  };

  // Not RT-safe. `slots[k]` = clip slot k's clips; `samples` are shared by every slot. Prepares every resampler table
  // the clips can need (pq/dsp/resample.h), reading the sample itself or, above rate 2, a mip level (rate / 2^L for
  // every level up to the one the rate wants: the player uses whatever levels the sample has). Errors: a clip with a
  // non-positive length or speed.
  static Result<std::unique_ptr<AudioSequenceImage>> build(std::span<const AudioTrackDesc> slots,
                                                            std::vector<ClipSample> samples, const TempoMap& tempo,
                                                            const AudioBuildOptions& options);

  uint32_t numSlots() const noexcept { return static_cast<uint32_t>(slotFirst_.size()) - 1; }  // RT-safe
  std::span<const Clip> clips(uint32_t slot) const noexcept {  // RT-safe; by playStart
    if (slot >= numSlots()) return {};
    return {clips_.data() + slotFirst_[slot], clips_.data() + slotFirst_[slot + 1]};
  }
  const ClipSample& sample(uint32_t i) const noexcept { return samples_[i]; }  // RT-safe
  uint32_t numSamples() const noexcept { return static_cast<uint32_t>(samples_.size()); }
  const TempoMap& tempo() const noexcept { return tempo_; }
  uint64_t tempoSerial() const noexcept { return tempoSerial_; }  // AudioBuildOptions::tempoSerial. RT-safe
  double sampleRate() const noexcept { return sr_; }
  uint32_t declickFrames() const noexcept { return declick_; }
  size_t totalClips() const noexcept { return clips_.size(); }
  // T6.3 (RT-safe).
  std::span<const dsp::WarpSeg> segments(const Clip& c) const noexcept { return {segments_.data() + c.segFirst, c.segCount}; }
  const float* window(const Clip& c) const noexcept { return windows_.data() + c.winFirst; }
  std::span<const double> sliceContent(const Clip& c) const noexcept {
    return {sliceContent_.data() + c.sliceFirst, c.sliceCount};
  }
  std::span<const double> sliceFrame(const Clip& c) const noexcept { return {sliceFrame_.data() + c.sliceFirst, c.sliceCount}; }
  uint32_t sliceFadeFrames() const noexcept { return sliceFade_; }  // Beats' slice crossfade (2 ms)
  // A warped clip's forward-time content position at song sample s, unfolded: contentStart + o (reverse:
  // contentStart + length − o), o = samplesToTicks(s) − start. RT-safe.
  double contentAt(const Clip& c, SampleTime s) const noexcept;
  // W(fold(contentAt(s))): the source frame the law puts at s (any s; the clip's range is not checked). RT-safe.
  double warpFrame(const Clip& c, SampleTime s) const noexcept;
  // The first song sample at or after clip offset o (fractional ticks from its start). RT-safe.
  SampleTime sampleAtOffset(const Clip& c, double o) const noexcept;

  // The source position (fractional frames) clip `c` reads at song sample s (the player's law, without the block
  // linearisation of RePitch; for the time-stretch modes the law f(s), not the slice / grain read positions);
  // nullopt outside [playStart, playEnd). Not RT-safe (tests, prefetch).
  std::optional<double> sourceFrame(const Clip& c, SampleTime s) const;
  // Warped: the clip offset o (fractional ticks from its start) at song sample s, on this image's tempo map (GR.13:
  // through Rc⁻¹). RT-safe.
  double repitchOffset(const Clip& c, SampleTime s) const noexcept;
  // GR.13 (warped clips; identity otherwise): Rc⁻¹ / Rc real-valued at a fractional song tick (exact on Rc's linear
  // piece).
  double writtenTick(const Clip& c, double y) const noexcept;  // RT-safe
  double playedTick(const Clip& c, double x) const noexcept;   // RT-safe
  // GR.13: the song samples [*lo, *hi) whose ticks lie on the same linear piece of Rc as sample t's (lo ≤ t < hi; a
  // piece's ends rounded up to samples: sample s is on the piece holding floor(samplesToTicks(s))). RT-safe.
  void warpPieceSamples(const Clip& c, SampleTime t, SampleTime* lo, SampleTime* hi) const noexcept;

  static constexpr size_t kMaxSlices = size_t{1} << 20;  // Beats: slice boundaries per clip at most

private:
  AudioSequenceImage() = default;
  static bool playsPlain(const Clip& c, const TempoMap& tempo, double sr, Ticks from, Ticks to, double k);
  static void stretchClip(AudioSequenceImage& img, Clip& c, const AudioClipDesc& d, double sr, std::set<uint32_t>& qs);
  std::vector<Clip> clips_;
  std::vector<uint32_t> slotFirst_;   // numSlots + 1
  std::vector<ClipSample> samples_;
  std::vector<dsp::WarpSeg> segments_;
  std::vector<float> windows_;
  std::vector<double> sliceContent_, sliceFrame_;
  std::vector<std::pair<uint32_t, uint32_t>> windowAt_;  // grain size → windows_ offset (build only)
  WarpPool warps_;                                       // GR.13
  uint32_t sliceFade_ = 96;
  TempoMap tempo_;
  uint64_t tempoSerial_ = 0;
  double sr_ = 48000.0;
  uint32_t declick_ = 0;
};

}  // namespace pq::engine
