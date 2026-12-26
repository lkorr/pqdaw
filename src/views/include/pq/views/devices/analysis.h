#pragma once

// The analysis side of the signal displays (SPEC §11.1; T4.6, TX.spectrum): one worker thread per analysed tap reads
// the TapRing the audio thread fills (pq/core/tap_ring.h), runs the analysers the visible displays ask for and
// publishes snapshots; the UI copies the newest one when it draws.
//
// Tap layouts: a 2-channel tap is a device's OUTPUT (L, R: the stand-alone device preview); a 4-channel tap is the
// signal_tap layout (pq/dsp/atoms.h: input L, R, output L, R: an analysed stock device in the project, the Spectrum
// meta module). What a feed can compute:
//   Output     dsp::SpectrumAnalyzer on (L + R) / 2 of the output (levels and peak hold): always
//   Input      the same on the input (4-channel taps)
//   Response   dsp::TransferAnalyzer from input mid to output mid (4-channel taps): |H| per point and its confidence
//              (no curve on silence or where the output does not follow the input)
// A consumer acquires with the analyses it draws (kWant*); the worker runs only those somebody wants.
//   Scope      TX.scope: the tap's history, kept as it arrives (no analysis: an oscilloscope face reads windows of it
//              with scopeRead and runs its own trigger, pq/dsp/scope.h). Channels as the tap's: a 4-channel tap's four
//              (the Oscilloscope module taps the transport's beat, the lowest voice's pitch, its L and R; pq/meta/
//              oscilloscope.h), a 2-channel tap's two. At most kScopeFrames frames (5.5 s at 48 kHz). A consumer that wants
//              only the scope costs no spectrum analysis. MX.7a: a wide tap (> 4 channels: a trace_tap's, the beat and
//              one signal per channel) keeps all of them, kWideScopeFrames each.
//   Spectrogram TX.spectrogram: finished columns of PQ Meter's reassigned spectrogram (pq/dsp/spectrogram.h: three
//              FFTs per hop, the low chain, the leakage mask, consensus, the tent splat) on the channel the consumer asks
//              for, at the hop its span and width ask for (setSpectrogram), kept in a ring of kGramRing columns with
//              each column's centre and the tapped beat there (a 4-channel tap's channel 0: the Spectrogram module taps
//              the transport's beat, for its Loop playhead). The UI reads only the columns it has not seen (gramRead),
//              colours and uploads them. A consumer that wants only the spectrogram costs no spectrum analysis; it
//              settles once as many silent columns as its display shows have passed.
//   Loudness   VZ.4: the loudness front end (pq/dsp/loudness.h, ported from PQ Meter) on the tap's L and R: levels,
//              BS.1770 loudness, true peak, the 100 ms history — the parts the consumer's request asks for (setLoudness;
//              the newest request decides: every display of one instance shows the same options). The worker publishes
//              its readings and copies the new history points into a ring of dsp::LoudnessMeter::kHistory; the UI reads
//              them (loudnessRead). Chosen over the raw scope history (kWantScope) by cost: a scope consumer copies
//              every frame into a 4-channel ring and re-reads it on the UI thread, and the integrated measurement needs
//              every frame since the reset, which a 5.5 s history cannot replay; this stage reads the tap once on the
//              worker (≈ 0.3 – 0.4 ms of a core per second of stereo, tests/dsp/test_loudness.cpp) and hands the UI one
//              small struct. A consumer that wants only the loudness costs no spectrum analysis; it settles when the
//              meter is at rest (dsp::LoudnessMeter::atRest).
//   Stereo     VZ.5: the cross-spectrum of the tap's L and R (pq/dsp/stereo.h, PQ Meter's Stereo Image / Phase Scope
//              analysis) with the consumer's configuration (setStereo; the newest decides). The worker owns the analyser
//              and publishes the per-point state (pan, width, level, coherence, mono gain, phase), the glow grid and the
//              particle pool after each step that analysed a frame (stereoRead copies them when newer). A stereo-only
//              consumer computes no spectrum; it settles when the analyser rests (everything drawn under its floor).
//              (The Stereo Field reads the raw history, kWantScope, and runs its goniometer state on the UI thread over
//              only the new frames.)
//   Bands/Wave VZ.6: Band Levels (pq/dsp/band_levels.h: the LR split, each band's RMS columns) and the Waveform's
//              capture (pq/dsp/waveform.h: 128-frame bins of L / R / M / S, the loop slots on the tap's beat) — each a
//              stage object made on the UI thread by the first request or acquire (setBands / setWave) and fed by the
//              worker; the UI reads only what is new through the object's own lock (columns, bins, the loop slots written
//              since its stamp). A bands / wave-only consumer costs no spectrum; they settle when every band rests /
//              when the display's window has been silent.
//   Waterfall  VZ.7: dsp::WaterfallAnalyzer (VZ.2's spectrum analysis on the channel asked for, slices committed at the
//              span's pitch) with the consumer's configuration (setWaterfall); the worker copies the new slices into a
//              ring of WaterfallAnalyzer::kHeldSlices and publishes the live curve and the stream position (waterfallRead,
//              waterfallSlices). Settles when the curve rests at the floor and the history is silence.
//   Cloud      VZ.7: dsp::StereoCloud (PQ's reassigned stereo STFT: points (time, Hz, pan, power), ≤ 64 a hop, and a ribbon
//              slice a hop) with the consumer's configuration (setCloud); the worker appends the hop's points to a ring of
//              kCloudRing and the slices to a ring of kCloudSlices (cloudRead, cloudPoints, cloudSlices); the UI keeps its
//              own cloud of the span. Settles once the input has been silent for the span.
//
// Costs nothing while hidden: with no consumer the worker blocks on a condition variable and the tap has no reader, so
// the audio thread's write is one relaxed load. Shown: the worker runs at the display's rate (60 Hz) while the levels
// move. Settled (every level below the display floor and nothing new to analyse) the UI stops asking for frames;
// the worker then
//   - for a feed nobody watches (setWatch false) blocks too, and the display releases the feed;
//   - for a WATCHED feed (setWatch: the project's taps, whose source is any audio the engine runs) keeps the reader
//     and looks at the tap every 100 ms (an atomic load, and a scan of what arrived for a non-silent sample); new sound
//     wakes the displays through the wake post (setWakePost: posts to the UI thread, which runs the wakers the
//     displays registered). A unit the engine has put to sleep writes nothing.
// AnalysisHub (below) makes the project's feeds: one per analysed device, watched, waking through the UI poster.
//
// Threads: acquire / release / snapshot / wakers on the UI thread; the worker its own.

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#include "pq/core/tap_ring.h"
#include "pq/document/ids.h"
#include "pq/dsp/band_levels.h"
#include "pq/dsp/loudness.h"
#include "pq/dsp/spectrogram.h"
#include "pq/dsp/spectrum.h"
#include "pq/dsp/stereo.h"
#include "pq/dsp/stereo_cloud.h"
#include "pq/dsp/waterfall.h"
#include "pq/dsp/transfer.h"
#include "pq/dsp/waveform.h"

namespace pq::views::devices {

// What a consumer of a feed draws (acquire's flags).
inline constexpr uint32_t kWantOutput = 1u, kWantInput = 2u, kWantResponse = 4u, kWantScope = 8u, kWantSpectrogram = 16u,
                          kWantLoudness = 32u,  // VZ.4
                          kWantStereo = 64u;    // VZ.5
inline constexpr uint32_t kWantBands = 1u << 8, kWantWave = 1u << 9;  // VZ.6
inline constexpr uint32_t kWantWaterfall = 1u << 10, kWantCloud = 1u << 11;  // VZ.7
// With kWantScope: the history goes on while the feed rests. Else the silence a settled feed is given is left out of it, and what
// came before a rest lies next to what comes after: right for a display, wrong for who looks up another moment of the tap by its
// distance in frames (visualizer/band_history.h: the beat, a latency back). It costs a copy of what a resting feed looks at anyway.
inline constexpr uint32_t kWantSteady = 1u << 12;

// VZ.1: the output spectrum's analysis a display may tune (the Spectrum face's ANALYSIS tab; setTuning). The point
// count, the hop and the sample rate stay the feed's. VZ.2: the axis (scale, fMin, fMax: the points lie evenly on it)
// and the average line. The window, low window, tilt, smoothing and axis remake the analysers — BR.P: on the same axis
// they go on from the levels shown (SpectrumAnalyzer::carryFrom: a drag of Tilt or Smoothing no longer dips the curve
// to the floor at every step), only a new axis starts from silence; the ballistics, the peak hold's times and the
// average's are changed in place (SpectrumAnalyzer::setLive), and so is the channel.
struct SpectrumTuning {
  uint32_t fftSize = 2048;
  bool sharpLows = true;        // the 4x window below 500 Hz
  float tiltDbPerOct = 4.5f;
  float smoothingOct = 0.0f;    // 0: off
  float attackMs = 25.0f, releaseMs = 350.0f;
  float holdSeconds = 1.5f, fallDbPerSecond = 12.0f;
  dsp::FreqScale scale = dsp::FreqScale::Log;
  float fMin = 10.0f, fMax = 22000.0f;
  bool average = false;         // the long-term average (SpectrumSnapshot::average)
  float averageSeconds = 8.0f;
  uint32_t channel = 0;         // BR.P: what the output spectrum analyses — 0 mid (L + R) / 2, 1 L, 2 R, 3 side (L − R) / 2
  bool operator==(const SpectrumTuning&) const = default;
  // Whether going from this to `o` needs new analysers (else setLive).
  bool structural(const SpectrumTuning& o) const noexcept {
    return fftSize != o.fftSize || sharpLows != o.sharpLows || tiltDbPerOct != o.tiltDbPerOct ||
           smoothingOct != o.smoothingOct || scale != o.scale || fMin != o.fMin || fMax != o.fMax;
  }
};

// TX.spectrogram: what a spectrogram consumer asks the feed to compute (setSpectrogram).
struct SpectrogramRequest {
  dsp::SpectrogramConfig config;  // its sampleRate is replaced by the feed's
  uint32_t channel = 0;           // 0 mid (L + R) / 2, 1 L, 2 R, 3 side (L − R) / 2
  uint32_t columns = 512;         // the columns the display shows (silent this long: settled)
  bool operator==(const SpectrogramRequest&) const = default;
};
// One column of the ring: its centre (the analysis stream's sample), the tapped beat there (NaN: none) and its peak.
struct GramColumn {
  double centre = 0.0;
  float beat = 0.0f;
  float peak = 0.0f;
};
// What the ring holds now (gramState).
struct GramState {
  uint64_t end = 0, oldest = 0;  // columns [oldest, end) are held
  double position = 0.0;         // the scroll position in columns (dsp::Spectrogram::position)
  uint32_t mapping = 0;          // bumps when the rows map other frequencies (the display clears)
  uint32_t hop = 0, fft = 0, lowFft = 0;
  float fMin = 0.0f, fMax = 0.0f;
  bool settled = true, running = false;  // running: a spectrogram is computed
};

// VZ.7: the published state of the waterfall analysis (waterfallRead) and of the stereo cloud (cloudRead).
struct WaterfallState {
  dsp::WaterfallConfig config;
  uint64_t slices = 0;        // committed so far (free-running; waterfallSlices copies the held ones)
  uint32_t generation = 0;    // bumps at a restart (the slices before it are gone)
  uint32_t pitch = 1024;      // samples per slice
  double position = 0.0;      // VS.0: samples analysed (the slices' stamps are positions of this)
};
struct CloudState {
  dsp::StereoCloudConfig config;
  uint64_t points = 0, slices = 0;  // appended so far (free-running)
  double head = -1.0;               // the newest frame's centre (stream samples)
  uint32_t generation = 0, hop = 256;
};

// VZ.5: one published state of the cross-spectrum (stereoRead).
struct StereoSnapshot {
  dsp::CrossSpectrumConfig config;            // what it was computed with
  std::vector<dsp::StereoPoint> points;       // config.points, low frequency first
  std::vector<float> heat;                    // points x CrossSpectrum::kHeatCols (empty: no glow / particles)
  std::vector<dsp::StereoParticle> particles; // (empty: no particles)
  uint64_t frames = 0;                        // frames analysed so far
};

// One published state of a feed (per point of the analyser's axis).
struct SpectrumSnapshot {
  dsp::FreqAxis axis;                  // the axis the points lie on (evenly; VZ.2: a tuning may change it)
  std::vector<float> out, peaks;       // the output's levels and peak hold (dB, after tilt and ballistics)
  std::vector<float> average;          // the output's long-term average (dB; empty: not computed)
  std::vector<float> in;               // the input's (empty: not computed)
  std::vector<float> response, confidence;  // |H| dB and 0 … 1 (empty: not computed)
  double playedTo = -1.0;              // BR22.F: the stream time (s) play() filled it for
};

// BR22.F: the moment of the analysed stream a display shows. Spectra arrive in bursts (a hop is 10.7 ms, an audio
// buffer brings none, one or several, the worker looks every 1/60 s), so "the newest one" repeats on some frames and
// jumps two or three hops on others. The playhead runs on the display's own clock instead, a little behind the newest
// hop (half the burst seen lately + kMargin: enough that the next hop is there when it is needed), pulled gently toward
// that distance; SpectrumFeed::play interpolates between the two hops around it.
class SpectrumPlayhead {
public:
  // `now` s; `newest`: the stream time (s) of the newest hop. Returns the stream time to show (≤ newest, never back).
  double advance(double now, double newest) noexcept;
  double delay() const noexcept;                 // s behind the newest hop it aims at
  void reset() noexcept { *this = {}; }
  static constexpr double kMargin = 0.008, kMaxBurst = 0.060, kSnap = 0.100;

private:
  bool started_ = false, holding_ = false;
  double pos_ = 0.0, newest_ = 0.0, burst_ = 0.0;
  double now_ = 0.0, moved_ = 0.0, heldAt_ = 0.0;  // the last call, the last call that saw a new hop, when a hold began
};

class SpectrumFeed {
public:
  // `tap` must outlive the feed (or be held by `owner`). The first acquire starts the worker; once nobody has shown the
  // feed for kEndSeconds the worker frees what it analysed with, the hops and the scope's history, and ends (a hidden
  // display cost a thread and megabytes for as long as its tap lived); the next acquire starts it again. The feed itself
  // stays: a display that let go still has its address and may ask it for its config or tune it. The spectrogram,
  // loudness, stereo, band, wave, waterfall and cloud stages stay too: their displays go on from the counts they read.
  SpectrumFeed(TapRing& tap, const dsp::SpectrumConfig& config);
  SpectrumFeed(std::shared_ptr<TapRing> owner, const dsp::SpectrumConfig& config);
  ~SpectrumFeed();
  SpectrumFeed(const SpectrumFeed&) = delete;
  SpectrumFeed& operator=(const SpectrumFeed&) = delete;

  const dsp::SpectrumConfig& config() const noexcept { return cfg_; }
  // Unique per feed made in this process (never reused, unlike an address): a display tells a new feed from the one it
  // had even when the new one was allocated where the old one was freed.
  uint64_t serial() const noexcept { return serial_; }
  // VZ.1: tunes the output (and input) spectrum: the analysers are remade with it at the worker's next step and start
  // from silence. The newest call decides (every display of an instance shows the same options). UI thread.
  void setTuning(const SpectrumTuning& t);
  SpectrumTuning tuning() const;
  // The configured axis' point p (before any tuning; a snapshot carries the axis it is on).
  float pointHz(uint32_t p) const noexcept { return pointHz_[p]; }
  // Whether the tap carries the device's input (4 channels): Input and Response can be computed.
  bool hasInput() const noexcept { return tap_.channels() >= 4; }
  const TapRing& tap() const noexcept { return tap_; }

  // Visible consumers (UI thread). The first acquire registers as the tap's reader and wakes the worker; the last
  // release unregisters and lets it block. `wants`: kWant* flags (what this consumer draws). `frames`: with kWantScope, how
  // far back from scopeEnd() it ever reads. The history is as long as the longest reader so far asked for (scopeFrames() at
  // most); one that grows keeps what it holds.
  void acquire(uint32_t wants = kWantOutput, uint32_t frames = kScopeFrames);
  void release(uint32_t wants = kWantOutput);
  // UI thread: nobody has shown it for `seconds`: gives back the scope's history (historyBytes: up to 1 MB a channel), which the
  // next scope consumer allocates again, empty. The feed stays: what asked for it may hold its address.
  bool trim(double now, double seconds);
  size_t historyBytes() const;  // (tests: the scope's history)
  bool analysersMade() const noexcept { return made_.load(std::memory_order_relaxed); }  // (tests)
  static constexpr double kEndSeconds = 20.0;
  void setEndAfter(double seconds) noexcept { endAfter_ = seconds; }  // (tests) before the first acquire
  bool running() const;  // UI thread: it has a worker thread
  uint32_t consumers() const noexcept { return consumers_.load(std::memory_order_relaxed); }
  // A display of it has something to follow: somebody holds it and it has not settled (what a display's host asks to go on
  // polling). AQ.9: until then a flag its source was to set, which none did: the EQ's and the Multiband's spectrum, the
  // level and reduction meters stood still unless something else on screen kept their host polling.
  bool live() const noexcept {
    look();
    return consumers_.load(std::memory_order_relaxed) > 0 && !settled_.load(std::memory_order_relaxed);
  }
  // BR22.F: a display of this feed is on screen (pq/core/tap_activity.h). Every read below says so, and live(): hosts poll
  // and paint visible faces only. A face whose consumer outlives its place on screen says nothing: the engine may sleep.
  void look() const noexcept;
  // A watched feed keeps its reader while settled and wakes its displays when sound arrives (see the file comment).
  void setWatch(bool watch) noexcept { watch_.store(watch, std::memory_order_relaxed); }
  bool watching() const noexcept { return watch_.load(std::memory_order_relaxed); }
  // Called on the WORKER thread when a settled watched feed sees sound again: it must post to the UI thread, which then
  // calls runWakers(). Set before the first acquire.
  void setWakePost(std::function<void()> post) { wakePost_ = std::move(post); }
  // TB.4: paused (its project is in the background): the worker blocks whatever is shown or watched. UI thread.
  void setPaused(bool paused);
  // UI thread: wake callbacks (a display requests a frame), by key.
  void addWaker(const void* key, std::function<void()> wake);
  void removeWaker(const void* key);
  void runWakers();

  // UI thread: copies the newest levels (dB, one per analyser point) when they are newer than `seq`; returns the
  // snapshot's sequence (unchanged when nothing new). `settled`: the worker has nothing more to show (blocked, or the
  // levels are at the floor and nothing new arrives).
  uint64_t snapshot(uint64_t seq, std::vector<float>& levels, bool& settled) const;
  uint64_t snapshot(uint64_t seq, SpectrumSnapshot& out, bool& settled) const;
  // BR22.F: the levels at the playhead's moment (advanced to `now`), interpolated between the two hops around it: what
  // a display draws each frame. `out` is left alone when neither the hops nor the moment moved. Returns the sequence as
  // snapshot does. The last kHops hops are kept (170 ms at 48 kHz).
  static constexpr uint32_t kHops = 16;
  uint64_t play(SpectrumPlayhead& head, double now, uint64_t seq, SpectrumSnapshot& out, bool& settled) const;

  // ---- TX.scope: the history (kWantScope) ----
  // MX.7a: a WIDE tap (more than 4 channels: a trace_tap's ring — the beat, then one signal per channel; pq/document/
  // panel.h "Trace taps") keeps every channel, kWideScopeFrames of each (1.4 s at 48 kHz: more than a trace window
  // reads; 27 signals at kScopeFrames would be 29 MB a tap). Its only analysis is this history.
  static constexpr uint32_t kScopeFrames = 1u << 18, kWideScopeFrames = 1u << 16, kMaxScopeChannels = 32;
  uint32_t scopeChannels() const noexcept { return std::min<uint32_t>(kMaxScopeChannels, tap_.channels()); }
  uint32_t scopeFrames() const noexcept { return wide() ? kWideScopeFrames : kScopeFrames; }  // the history's length at most
  // UI thread: frames appended so far (free-running; the history holds the newest of them: acquire) and whether the
  // worker has nothing new to show (settled: the last 2.2 s appended were silent, or nothing is wanted).
  uint64_t scopeEnd(bool& settled) const;
  // Copies frames [from, from + n) of the history into out[c] (c < scopeChannels(): `out` has that many entries; a null
  // out[c] is skipped); frames no longer (or not yet) held read as 0 (NaN in channels 0 and 1 of a 4-channel tap: "no
  // clock, no note"; in channel 0 of a wide tap). Returns the frames that were held.
  uint32_t scopeRead(uint64_t from, uint32_t n, float* const* out) const;

  // ---- TX.spectrogram: the column ring (kWantSpectrogram) ----
  // BR.P: the ring outlasts the widest picture (1024 columns across a span, pq/views/meta spectrogram_face.cpp), so a
  // display that changes its resolution re-reads its whole history.
  static constexpr uint32_t kGramRing = 1280;
  static constexpr uint32_t kGramRows = dsp::Spectrogram::kRows;
  // UI thread: a consumer's request (by key; the one asking for the most columns decides the analysis, so two displays
  // of one instance at different sizes share one), and its removal (with its release).
  void setSpectrogram(const void* key, const SpectrogramRequest& request);
  void clearSpectrogram(const void* key);
  GramState gramState() const;
  // Copies columns [from, from + n) ∩ the held ones into rows (n · kGramRows floats, row 0 = fMax; null: skipped) and
  // info (null: skipped), from its start; returns the columns copied (from < oldest copies nothing).
  uint32_t gramRead(uint64_t from, uint32_t n, float* rows, GramColumn* info) const;

  // ---- VZ.4: the loudness (kWantLoudness) ----
  static constexpr uint32_t kLoudRing = dsp::LoudnessMeter::kHistory;
  // UI thread: the analysis a loudness display asks for (its sampleRate is replaced by the feed's; an unchanged request
  // is ignored). The newest call decides.
  void setLoudness(const dsp::LoudnessConfig& c);
  dsp::LoudnessConfig loudnessRequest() const;  // the newest request (tests)
  // UI thread: the readings and the history points [from, from + n) ∩ the held ones into out (null: none; from its
  // start); returns the sequence of the readings (bumps at each publish) and sets `copied`. settled: as scopeEnd's.
  uint64_t loudnessRead(dsp::LoudnessReadings& r, bool& settled, uint64_t from = 0, uint32_t n = 0, dsp::LoudnessPoint* out = nullptr,
                        uint32_t* copied = nullptr) const;
  // UI thread: the measurement (integrated, LRA, peaks, maxima, history) / the clip lamps and holds start again at the
  // worker's next step (it is woken).
  void resetLoudness();
  void resetClips();

  // ---- VZ.5: the cross-spectrum (kWantStereo) ----
  // UI thread: the analysis a stereo display asks for (its sampleRate is replaced by the feed's; an unchanged one is
  // ignored). The newest call decides.
  void setStereo(const dsp::CrossSpectrumConfig& c);
  // UI thread: copies the newest state into out when it is newer than `seq`; returns its sequence. settled: as scopeEnd's.
  uint64_t stereoRead(uint64_t seq, StereoSnapshot& out, bool& settled) const;

  // ---- VZ.6: Band Levels (kWantBands) and the Waveform's capture (kWantWave) ----
  // UI thread: what a display asks for (its sampleRate is replaced by the feed's; the newest call decides). The stage
  // is made by the first call or acquire (never on the worker) and lives as long as the feed; `restSeconds`: the
  // waveform settles once this long has been silent (its window).
  void setBands(const dsp::BandLevelsConfig& c);
  void setWave(const dsp::WaveConfig& c, float restSeconds);
  // The stages (null until made). Their reads are thread-safe (each holds its own lock).
  const dsp::BandLevels* bands() const noexcept { return bands_.load(std::memory_order_acquire); }
  const dsp::WaveCapture* wave() const noexcept { return wave_.load(std::memory_order_acquire); }
  // Whether the worker has nothing more to show (as scopeEnd's `settled`). Any thread.
  bool settled() const;
  // ---- VZ.7: the waterfall (kWantWaterfall) and the stereo cloud (kWantCloud) ----
  static constexpr uint32_t kCloudRing = 1u << 17, kCloudSlices = 1024;
  void setWaterfall(const dsp::WaterfallConfig& c);  // UI thread; the newest decides (sampleRate is the feed's)
  // UI thread: the state and the live curve (WaterfallAnalyzer::kPoints) when newer than `seq`; returns its sequence.
  uint64_t waterfallRead(uint64_t seq, WaterfallState& st, std::vector<float>& live, bool& settled) const;
  // Slices [from, from + n) ∩ the held ones into out (kPoints each, from its start); returns the slices copied.
  uint32_t waterfallSlices(uint64_t from, uint32_t n, float* out, double* at = nullptr) const;  // `at`: their stamps
  void setCloud(const dsp::StereoCloudConfig& c);
  uint64_t cloudRead(uint64_t seq, CloudState& st, bool& settled) const;
  uint32_t cloudPoints(uint64_t from, uint32_t n, dsp::CloudPoint* out) const;
  uint32_t cloudSlices(uint64_t from, uint32_t n, dsp::StereoCloud::RibSlice* out) const;

  // Tests: runs the worker's step synchronously instead of the thread (the thread is not started).
  struct Manual {};
  SpectrumFeed(TapRing& tap, const dsp::SpectrumConfig& config, Manual);
  // One worker iteration (reads the tap, analyses, publishes). Returns the hops analysed. Manual feeds only.
  uint32_t step(double now);
  // No more snapshots will come (a manual feed in a scene or test): the displays may stop animating.
  void hold();
  // Stats (tests, the bench): hops analysed, wake-ups of the worker, wake posts.
  uint64_t hopsAnalysed() const noexcept { return hops_.load(std::memory_order_relaxed); }
  uint64_t wakeups() const noexcept { return wakeups_.load(std::memory_order_relaxed); }
  uint64_t wakePosts() const noexcept { return posts_.load(std::memory_order_relaxed); }

private:
  void run();
  void end(std::unique_lock<std::mutex> lock);  // the worker's last act (lock: mutex_)
  void makeBuffers();                           // the worker's chunk buffers
  SpectrumTuning baseTuning() const;            // the tuning cfg_ stands for
  uint32_t work(double now);  // one iteration; the analysers are the worker's
  bool peekSound();           // a settled watched feed: anything non-silent arrived (advances pos_)
  uint32_t wants() const noexcept;
  void scopeAppend(const float* const* ch, uint32_t n, bool quiet);  // the worker
  void gramPush(const float* mono, const float* beat, uint32_t n);  // the worker (beat: null = none)
  void pickGram();  // gramMutex_ held: the deciding request
  struct GramSink;

  std::shared_ptr<TapRing> owner_;
  TapRing& tap_;
  dsp::SpectrumConfig cfg_;
  // Worker thread, made by the first consumer that wants a spectrum (makeAnalysers), remade by a new tuning: about 0.4 MB
  // and a millisecond each, and a scope's feed never reads them.
  std::unique_ptr<dsp::SpectrumAnalyzer> out_;
  std::unique_ptr<dsp::SpectrumAnalyzer> in_;  // (4-channel taps)
  std::atomic<bool> made_{false};
  void makeAnalysers();
  double idleSince_ = 0.0;  // when the last consumer let go (written by the UI thread under mutex_)
  double endAfter_ = kEndSeconds;
  bool threaded_ = false;   // (a manual feed never has a worker)
  bool shown_ = false;      // mutex_: consumed, or about to be: the worker does not end
  bool ended_ = false;      // mutex_: the worker has ended or is about to return, nothing but freeing before it
  SpectrumTuning tuning_;        // mutex_: the newest tuning asked for
  bool tuningDirty_ = false;     // mutex_: not applied yet
  SpectrumTuning ranTuning_;     // worker: the tuning in force
  uint32_t runFft_ = 0;          // worker: the FFT size in force
  std::vector<float> pointHz_;   // the configured axis' points, for the UI's mapping
  std::unique_ptr<dsp::TransferAnalyzer> transfer_;  // worker thread (4-channel taps)
  std::array<std::vector<float>, kMaxScopeChannels> ch_;  // (a wide tap: all of its channels; else at most four)
  std::vector<float> mono_, monoIn_, spec_;  // spec_: the output spectrum's channel when it is not the mid
  uint64_t pos_ = 0;
  double lastData_ = 0.0, lastSilence_ = 0.0;
  bool decaying_ = false;
  uint32_t ranWants_ = 0;  // what the worker computed last (a new want restarts its analyser)
  std::atomic<uint32_t> consumers_{0}, wantIn_{0}, wantResp_{0}, wantScope_{0}, wantGram_{0}, wantLoud_{0}, wantStereo_{0}, noOutput_{0};
  std::atomic<uint32_t> wantBands_{0}, wantWave_{0};  // VZ.6
  std::atomic<uint32_t> wantWf_{0}, wantCloud_{0};  // VZ.7
  std::atomic<uint32_t> wantSteady_{0};
  std::atomic<bool> watch_{false};
  bool paused_ = false;  // mutex_
  std::atomic<uint64_t> hops_{0}, wakeups_{0}, posts_{0};
  uint64_t serial_ = 0;
  std::function<void()> wakePost_;
  std::map<const void*, std::function<void()>> wakers_;  // UI thread
  mutable std::mutex mutex_;  // snap_, seq_, settled_; and the worker's sleep
  std::condition_variable cv_;
  SpectrumSnapshot snap_;
  uint64_t seq_ = 0;
  // BR22.F: the newest hops (mutex_; the arrays keep their storage), oldest first from hopFirst_; streamed_: samples
  // the output analyser was given (worker), the hops' clock. Cleared when the axis or the analysis starts again.
  struct Hop {
    double at = 0.0;  // s of the stream
    std::vector<float> out, peaks, average, in, response, confidence;
  };
  std::array<Hop, kHops> ring_;
  uint32_t hopFirst_ = 0, hopCount_ = 0;
  uint64_t streamed_ = 0;
  void keepHop(uint32_t want);  // the worker, after an analysis (takes mutex_)
  std::atomic<bool> settled_{true};  // (written under mutex_, the worker's wait looks at it there; live() reads it anywhere)
  // TX.scope: the history (scopeMutex_; allocated by the first scope consumer, a power of two, all channels alike).
  mutable std::mutex scopeMutex_;
  std::array<std::vector<float>, kMaxScopeChannels> scope_;
  bool wide() const noexcept { return tap_.channels() > 4; }
  // What a frame that is not held reads in channel c.
  float scopeNone(uint32_t c) const noexcept {
    return (wide() ? c == 0 : c < 2 && tap_.channels() >= 4) ? std::numeric_limits<float>::quiet_NaN() : 0.0f;
  }
  uint64_t scopeEnd_ = 0;
  mutable std::atomic<double> lookedAt_{-1e300};  // BR22.F: look()
  uint64_t scopeQuiet_ = 0;  // frames appended since the last non-silent one (worker)
  // BR22.F: what each channel stands at (the worker's): its newest value, and for how many frames it has held it.
  struct Stand {
    float value = 0.0f;
    uint32_t frames = 0;
  };
  std::array<Stand, kMaxScopeChannels> stand_{};
  bool scopeMoved(const float* const* ch, uint32_t n) const noexcept;  // a channel after the clock left its value
  void scopeStand(const float* const* ch, uint32_t n) noexcept;
  static constexpr uint32_t kStandFrames = 1024;  // (≈ 20 ms at one value)
  bool stands(uint32_t c) const noexcept { return c > 0 && stand_[c].frames >= kStandFrames && stand_[c].value != 0.0f; }
  std::vector<float> still_;  // the worker's
  // TX.spectrogram: requests (UI, under gramMutex_), the analyser (the worker's alone) and the ring (worker writes,
  // UI reads, gramMutex_). TMM.13-fix1 M4: the worker analyses WITHOUT the lock (a 4096-frame push is 13 – 15 ms, and
  // the UI takes the lock every frame): its columns go to a worker-private stage, and the lock is held only to copy
  // the finished ones into the ring and publish gramPub_.
  mutable std::mutex gramMutex_;
  std::map<const void*, SpectrogramRequest> gramRequests_;
  SpectrogramRequest gramWant_;  // the deciding request
  bool gramAsked_ = false;       // gramMutex_: a request was made (the worker makes the stage from it)
  bool gramDirty_ = false;
  std::vector<float> gramRows_;      // the ring (gramMutex_)
  std::vector<GramColumn> gramInfo_;
  GramState gramPub_;                // the ring's state as last published (gramMutex_; settled is mutex_'s)
  std::unique_ptr<dsp::Spectrogram> gram_;  // worker
  uint32_t gramChannel_ = 0, gramCols_ = 512;  // worker
  std::vector<float> gramIn_, gramBeat_;       // worker: the channel buffer; the beat by stream sample
  std::vector<float> gramStageRows_;           // worker: columns finished in this push (rows, info, index)
  std::vector<GramColumn> gramStageInfo_;
  std::vector<uint64_t> gramStageIndex_;
  uint64_t gramQuiet_ = 0;  // columns since the last one with anything in it (worker)
  void gramPublish();       // the worker: the stage into the ring, gramPub_ (takes gramMutex_)
  // VZ.4: the loudness meter (the worker's alone), its request (loudMutex_) and what it published (loudMutex_).
  mutable std::mutex loudMutex_;
  dsp::LoudnessConfig loudWant_;
  bool loudDirty_ = false;
  uint32_t loudResets_ = 0;  // loudMutex_: 1 measurement, 2 clips
  dsp::LoudnessReadings loudPub_;
  std::vector<dsp::LoudnessPoint> loudRing_;  // kLoudRing (loudMutex_; allocated by the first loudness consumer)
  uint64_t loudSeq_ = 0;
  std::unique_ptr<dsp::LoudnessMeter> loud_;  // worker
  std::vector<dsp::LoudnessPoint> loudStage_; // worker: the new points of one publish
  uint64_t loudCopied_ = 0;                   // worker: points copied into the ring
  void loudPush(const float* l, const float* r, uint32_t n);  // the worker
  void loudPublish();                                         // the worker (takes loudMutex_)
  // VZ.5: the cross-spectrum (the worker's alone), its request and what it published (stereoMutex_).
  mutable std::mutex stereoMutex_;
  dsp::CrossSpectrumConfig stereoWant_;
  bool stereoAsked_ = false;  // stereoMutex_
  bool stereoDirty_ = false;
  StereoSnapshot stereoPub_;
  uint64_t stereoSeq_ = 0;
  std::unique_ptr<dsp::CrossSpectrum> stereo_;  // worker
  void stereoPublish();                         // the worker (takes stereoMutex_)
  // VZ.6: the stages (owned: made on the UI thread before the first want of them is counted; deleted with the feed).
  std::atomic<dsp::BandLevels*> bands_{nullptr};
  std::atomic<dsp::WaveCapture*> wave_{nullptr};
  std::atomic<uint64_t> waveRestFrames_{48000 * 10};
  void makeBands();
  void makeWave();
  // VZ.7: the waterfall and the cloud (the analysers the worker's; requests and published rings under wfMutex_).
  mutable std::mutex wfMutex_;
  dsp::WaterfallConfig wfWant_;
  bool wfAsked_ = false, clAsked_ = false;  // wfMutex_
  dsp::StereoCloudConfig clWant_;
  bool wfDirty_ = false, clDirty_ = false;
  WaterfallState wfPub_;
  CloudState clPub_;
  std::vector<float> wfRing_, wfLive_;  // kHeldSlices x kPoints; kPoints
  std::array<double, dsp::WaterfallAnalyzer::kHeldSlices> wfAt_{};
  std::vector<dsp::CloudPoint> clRing_;
  std::vector<dsp::StereoCloud::RibSlice> clSliceRing_;
  uint64_t wfSeq_ = 0, clSeq_ = 0;
  std::unique_ptr<dsp::WaterfallAnalyzer> wf_;  // worker
  std::unique_ptr<dsp::StereoCloud> cloud_;     // worker
  uint64_t wfCopied_ = 0;                       // worker
  std::vector<dsp::CloudPoint> clStage_;        // worker: this step's points
  std::vector<dsp::StereoCloud::RibSlice> clStageSlices_;
  void wfPublish();
  void clPublish();
  bool quit_ = false;
  std::thread thread_;
};

// The project's feeds (TX.spectrum): one per device that has an analysis tap (an analysed stock device, a chain
// Spectrum meta device), created on first use, watched, waking its displays through the UI poster. A device whose
// tap object changed (it was removed and its slot reused) gets a new feed; a superseded feed is dropped once nobody
// holds it. UI thread only.
class AnalysisHub {
public:
  using TapOf = std::function<std::shared_ptr<TapRing>(doc::DeviceId)>;
  using Poster = std::function<void(std::function<void()>)>;
  AnalysisHub(TapOf tapOf, double sampleRate, Poster post);
  ~AnalysisHub();
  // A new tap source / sample rate: every feed is superseded (kept until no display holds it).
  void setSource(TapOf tapOf, double sampleRate);
  // The device's feed (null: it has no tap). Stable while its tap is.
  SpectrumFeed* feed(doc::DeviceId device);
  // GU.7: the feed of a display's signal tap (pq/document/panel.h: the tap of `device` under name path `path`), from
  // the path source (null: none set, or no such tap). Stable while its tap is.
  using PathTapOf = std::function<std::shared_ptr<TapRing>(doc::DeviceId, std::string_view)>;
  void setPathSource(PathTapOf tapOf) { pathTapOf_ = std::move(tapOf); }
  SpectrumFeed* feed(doc::DeviceId device, std::string_view path);
  size_t feeds() const noexcept { return feeds_.size(); }
  size_t pathFeeds() const noexcept { return pathFeeds_.size(); }
  size_t workers() const;  // the feeds that have a thread now, the retired ones too
  void setEndAfter(double seconds) noexcept { endAfter_ = seconds; }  // (tests) SpectrumFeed::setEndAfter of feeds made from now on
  // Every feed no display has shown for kIdleSeconds gives back its history (SpectrumFeed::trim); returns how many did.
  static constexpr double kIdleSeconds = 10.0;
  size_t trim();
  double sampleRate() const noexcept { return rate_; }
  // Scenes and tests: `feed` (on `tap`) is the device's feed while the tap source gives `tap` for it.
  void adopt(doc::DeviceId device, std::shared_ptr<TapRing> tap, std::shared_ptr<SpectrumFeed> feed);
  // MX.5 (tests): the same for a display's signal tap under `path` (the path source must give `tap` for it).
  void adoptPath(doc::DeviceId device, std::string_view path, std::shared_ptr<TapRing> tap, std::shared_ptr<SpectrumFeed> feed);
  // The project's feeds use this analyser configuration (SPEC §11.1's spectrum; peak hold computed).
  static dsp::SpectrumConfig config(double sampleRate);
  // TB.4: the project goes to the background (true) or comes back: every feed's worker blocks / goes on; so do feeds
  // made meanwhile.
  void setPaused(bool paused);

private:
  bool paused_ = false;
  double endAfter_ = SpectrumFeed::kEndSeconds;
  struct Entry {
    std::shared_ptr<TapRing> tap;
    std::shared_ptr<SpectrumFeed> feed;
  };
  // A feed whose tap went: freed once no display holds it, and not at once — the poll that asked for it a moment ago may
  // still read it (a face's voice reader names the feed it was given).
  struct Retired {
    std::shared_ptr<SpectrumFeed> feed;
    double at = 0.0;
  };
  static constexpr double kRetireSeconds = 1.0;
  void retire(Entry& e);
  void freeRetired();
  // AQ.9: before a feed is made: those of taps that are gone (a deleted device's displays, a closed project's) and that no
  // display holds are retired — a feed is a thread, its tap and up to 4 MB of history, and only asking for the same
  // display again replaced it.
  void sweep();
  Entry make(std::shared_ptr<TapRing> tap);
  TapOf tapOf_;
  double rate_;
  Poster post_;
  std::map<uint32_t, Entry> feeds_;
  PathTapOf pathTapOf_;
  std::map<std::pair<uint32_t, std::string>, Entry, std::less<>> pathFeeds_;
  std::vector<Retired> retired_;
};

// TX.spectrum (scenes, tests; device_scenes.cpp): a device's analysis as a project device's tap carries it (input L/R,
// output L/R) — a fixed music-like test signal in, the same through a linear filter of magnitude `mag` (Hz → |H|) out,
// 2 s — analysed now by a manual feed (the output spectrum with peak hold, and with `response` the measured response),
// then held: deterministic.
struct AnalysedFeed {
  std::unique_ptr<TapRing> tap;
  std::unique_ptr<SpectrumFeed> feed;
};
AnalysedFeed makeAnalysedFeed(const std::function<double(double)>& mag, bool response);

}  // namespace pq::views::devices
