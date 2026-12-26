#pragma once

// The clip player (T5.4; SPEC §7.2 clipPlayer, §7.7, §9.4; docs/plans/M5.md T5.4): the engine source behind every
// `clipPlayer(clip: k)` atom. The timeline owns one; it renders, per engine block, the audio of every clip slot k that
// has a clip under the playhead into the slot's two channels, which the images read through ProcessContext::clipIn
// (pq/engine/image_host.h: a clipPlayer external points at its slot's channel, both backends alike).
//
// ---- Per block (audio thread; the timeline drives it) ---------------------------------------------------------------
//   beginBlock(frames)              the slots written last block are cleared lazily (on their first write)
//   setImage(image)                 an AudioSequenceImage swap (see "Swaps")
//   releaseAll(frame) / seek(s)     stop, locate, arrangement-loop wrap: every sounding voice fades out over the
//                                   declick (2 ms) from that frame on its own clock; after a seek, clips under the
//                                   playhead start where they are, with a 2 ms fade in (no click)
//   play(frame, s0, len)            one run of the playing transport over song samples [s0, s0 + len)
//   idle(frames)                    the transport is stopped: releasing voices finish their fade
//   endBlock()                      publishes which slots have audio: active()[k], channels()[k · 2 + c] (a slot without
//                                   audio points at shared zeros)
// MT.6: each call is a step that acts on every slot on its own; in deferred mode (the engine's timeline) the steps are
// recorded and each slot replays them in its own task of the program's graph (see "clip-slot tasks" below).
// A VOICE is one clip playing (or about to: a streamed clip's voice is created `lookaheadSeconds` before it starts and
// claims its stream then, so the disk thread has filled it when the clip begins). A slot has at most two audible
// voices in normal playback (a crossfade), plus releasing ones after a swap or a locate.
//
// ---- Cost (§7.7 sleep) ------------------------------------------------------------------------------------------------
// With no voice alive and the next clip start (minus the look-ahead) beyond the run, play() is one compare: a track
// whose clip slot has nothing under the playhead costs nothing, its slot stays inactive and its unit can stay idle
// (pq/engine/project_program.h). A voice renders its run in one fused pass per contiguous source piece: the source
// position law (pq/engine/audio_sequence.h) gives a 32.32 start and step; step = ±1 frame from an integer position is a
// straight copy (dsp::gainCopy), anything else the windowed-sinc resampler (dsp::sincResample, stretched for rates
// above 1; above rate 2 on a resident sample's decimated copies when it has them, media::SampleMips, so the cost stays
// that of a read at rate ≤ 2); the envelope is one constant gain over its flat middle, else one per-frame buffer
// computed for the run.
// The block is split at clip boundaries and loop wraps, never tested per sample.
// T6.3, the time-stretch modes (audio_sequence.h "Beats, Tones, Texture"): a Beats voice renders the slice passes
// under the run (the one sounding, the one fading out behind it, the ones starting), each as linear reads at the pitch
// rate with its gains (fade in, Envelope, the 2 ms crossfade, a loop's declick: pq/dsp/warp.h ramps) fused into the
// read; a Tones / Texture voice renders the grains under the run (Hann window × the clip envelope per grain, one read
// each). At pitch rate 1 a slice or Texture grain starts on a whole source frame, so it is a straight copy (a Tones grain
// continues the one before to a fraction of a frame: resampled). Tones positions
// each grain once, in order (its lag from the grain before: Voice::grainIdx / grainPos), so renders are the same
// whatever the block.
//
// T6.5, Complex / Complex Pro (audio_sequence.h "Complex"): a voice claims a stretcher of the player's dsp::StretchPool when
// it starts (a mono source claims a mono stretcher) and drives it through dsp::ComplexStream (SM.16,
// pq/dsp/complex_stream.h: the one stream — gather, prime, chunks of dsp::kComplexChunk vocoder frames, the lead — that
// the Sampler's Complex voices drive too; the player keeps what is the clip's: the pre-roll / cue schedule, reverse,
// streamed sources, Y = (t − tA)·r and the read) into the stretcher's buffer, which the run reads at the pitch rate (a
// copy, or the sinc resampler). A run keeps the
// vocoder frames from its own first read on, and a voice re-primes only when its next read needs a frame below that
// (M6 review C2: the test was on y − the resampler's whole reach, which reset a voice read slower than ~taps/2 frames
// per block — pitch rate ≤ 0.55 at block 64, e.g. a 48 kHz file in a 96 kHz project — on most blocks).
// The pool grows to what the project's Complex clips need (stretchDemand(): the timeline builds the stretchers off the
// audio thread when it publishes an image, adoptStretchers() takes them; M6 review H2 / L15). A voice that still finds
// none free plays as Tones (counted: stretchFallbacks) and retries its claim every block; once it gets one, a second
// voice of the clip primes like a locate's start and takes over with a 10 ms crossfade (stretchRetries).
// AC.fix: a swap that changes a playing Complex voice's law (a transpose, a warp edit) hands over the same way: the
// voice plays on (on the previous image, which the timeline keeps while it is read) until a voice of the new clip,
// primed like a locate's start, sounds, then they crossfade (handovers); before, the new voice started silent for its
// priming (≈ 70 ms per edit, silent through a whole drag). Formant edits keep the voice (its stretcher takes them).
// A voice primes (an output latency + a block + the resampler's reach ≈ 10k vocoder frames, plus its phase offset)
// before it sounds, and never in a burst (T6.5b): its vocoder runs at most dsp::kComplexPrimeRate × max(1, its pitch rate)
// vocoder frames per song sample, on a schedule anchored in song time (so renders do not depend on the block). A
// pending voice primes in step with the song from its look-ahead on, so a clip start costs nothing extra. A voice that
// must sound at once (Play / a locate inside the clip or just before its start, a loop wrap) without being primed
// starts late instead, at the first sample its schedule has caught up, faded in: ≈ 70 ms at pitch rate 1, ≈ 60 ms below
// it (the priming rate does not fall with the pitch rate, M6 review L14), ≈ 36 ms at 2; its output from then on is
// exactly what it would have been.
// Phase offset (M6 review M10): signalsmith's split computation spreads one voice's spectrum work over its interval,
// but voices primed on the same song sample would do their heavy steps in the same blocks (16 voices: peaks of 14–18
// Mcycles in a 64-frame block every interval). Each voice's chunk grid therefore starts a clip-dependent whole number of
// chunks earlier (a golden-ratio sequence over the clip's seed, within one interval), so voices started together are
// spread over the interval. It depends on the clip only, so renders stay deterministic whatever the claim order. To avoid that, the timeline CUES: while stopped (and counting in) it calls cue() at
// the playhead and, while looping, at the loop start for the last look-ahead before the wrap; cue voices claim a
// stretcher and prime (at the same rate, per block) without sounding, and the seek() to the cue position (Play, the
// wrap) adopts them, so Play / a wrap starts primed and on time.
// AF.0: before a wrap (cue's `streams`) the loop start's streamed clips of every other warp are cued too: a voice that
// holds its claimed stream, so the disk thread (it looks for claims every 50 ms) has filled it when the wrap reads it.
//
// ---- Sources ----------------------------------------------------------------------------------------------------------
// A fully resident sample is read in place (its guard frames cover the filter's reach at the edges; reads further out
// are gathered into a scratch buffer with zeros). A streamed one (media::SamplePool: resident head + disk stream) is
// read through a media::SampleCursor into the voice's history buffer (the frames the filter still needs plus the new
// ones; at most `historyFrames`, runs are cut into chunks that fit), so the ring is read once, in order. A looped
// RePitch voice jumps back at every wrap: `lookaheadSeconds` before a wrap it claims a second cursor at the loop's
// other end (a little before the first frame the filter will need there), which the disk thread fills meanwhile, and
// the wrap adopts it (T5.x-perf-audio, Q151 item 7: the wrap used to claim a fresh stream and underrun). Loops inside
// the resident head need neither. T6.3: a time-stretch voice reads back and forth inside its history (it keeps half
// the buffer behind the newest read, so grains and slice loops find their frames there; a forward gap of up to a
// quarter is read through); a Beats voice has two readers and claims the next slice's stream on the idle one
// `lookaheadSeconds` before the slice starts (the loop-wrap pre-claim generalised to "next slice"). A jump that leaves
// the history restarts the stream (an offline render waits for it; in real time its frames may come late, counted).
// Frames the
// disk thread has not delivered read as silence (counted: media::StreamPool::underruns, ClipPlayerStats::missingFrames).
// Offline renders install a StreamFill that blocks until the stream has the frames (SamplePool::waitFilled), so a
// render never depends on disk speed.
//
// ---- Swaps (click-free edits) -------------------------------------------------------------------------------------------
// A new image is taken at a block start, never while voices of the image before are still fading (swapping()). A
// sounding voice whose clip is still in the new image (same slot and id) with the same source law (same sample, warp,
// direction, anchor / step or start / content start / loop / speed) keeps playing seamlessly, following the new
// envelope; a gain change ramps over the declick. Any other voice (a moved, re-pitched, reversed or deleted clip)
// fades out over the declick while the new image's clips under the playhead start with a fade in. The voices of the
// old image keep it alive until their fades end (the timeline holds it: Timeline's audio hazards).
//
// ---- Tempo changes while playing (setImage with a Move) ----------------------------------------------------------------
// The song's ticks keep their place, their samples move: the playhead goes from Move::from to s. A Complex voice plays on
// through it with its stretcher: its vocoder clock tA moves along, so the next output frame is the one it was about to
// play, and every chunk takes its input from the law where that puts it now, so the new tempo is in the first chunk
// computed after the change (what was computed ahead, up to an output latency and the lead, still has the old one: the
// chunks after it take that many frames more or fewer). Nothing is primed again and nothing waits, however many
// steps a drag has. Only a jump down (by more than 20 % in one step) has a second voice primed that takes over as after a retry,
// before the uneven chunks are heard. A pending or cued Complex voice keeps its priming the same way. Every other voice fades out over the
// declick and starts again at the playhead.
//
// ---- Complex at the source's own tempo and pitch (Clip::plain) ---------------------------------------------------------
// A voice that starts on such a clip reads the file (Voice::plain), as a Warp Off clip does. When an edit or a tempo
// change makes the clip stretch, the voice runs on at the file's speed until a stretched voice, primed on its schedule,
// takes over with the 10 ms crossfade of a retry; more steps meanwhile move both. The other way round a tempo change leaves the
// stretched voice stretching (to the clip's end, a locate or a wrap), and an edit of the pitch hands over to a plain one.

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/grown_buffer.h"
#include "pq/core/index_stack.h"
#include "pq/core/time.h"
#include "pq/dsp/complex_stream.h"
#include "pq/dsp/warp_voice.h"
#include "pq/engine/audio_sequence.h"
#include "pq/engine/program_image.h"
#include "pq/dsp/stretch_pool.h"
#include "pq/media/stream.h"

namespace pq::engine {

struct ClipPlayerConfig {
  uint32_t slots = 128;             // clip slots (ProcessContext::numClipSlots)
  uint32_t maxBlockFrames = 1024;   // the engine block
  double sampleRate = 48000.0;
  uint32_t maxVoices = 512;         // voices alive at once over every slot (beyond: a clip does not start, counted)
  uint32_t streamBuffers = 64;      // streamed voices at once (each has a history buffer)
  uint32_t historyFrames = 8192;    // per streamed voice (stereo planar floats: 64 KiB)
  media::StreamPool* streams = nullptr;  // null: frames past a streamed sample's head read as silence
  double lookaheadSeconds = 0.5;    // a clip's voice exists (and claims its stream) this long before it starts
  double declickSeconds = 0.002;    // stop / locate / wrap / swap fades
  // T6.5: stereo / mono stretchers made with the player (pq/dsp/stretch_pool.h); T6.x-fix-warp: 0 by default, the
  // timeline grows the pool to its images' stretchDemand(). stretchCapacity: the most it can grow to (0: no Complex at
  // all: no pool, those clips play as Tones).
  uint32_t stretchVoices = 0;
  uint32_t stretchMonoVoices = 0;
  uint32_t stretchCapacity = 256;
  // OPT E1: the slots' buffers and the stream history are made by growFor(), which the owner calls before it hands an image
  // over. False: all of it is made with the player.
  bool grown = false;
};

struct ClipPlayerStats {
  uint64_t voicesStarted = 0, voicesEnded = 0;
  uint64_t voicesRefused = 0;     // no free voice: the clip stayed silent
  uint64_t noHistory = 0;         // a streamed voice found no free history buffer: silent
  uint64_t missingFrames = 0;     // frames read as silence because the disk thread was late
  uint64_t swaps = 0, kept = 0, faded = 0;   // image swaps; voices kept / faded out by them
  uint64_t copyFrames = 0, sincFrames = 0;   // output frames rendered by each path (per voice)
  // (AQ.19: a read of the copy at the engine's rate counts as copied)
  uint64_t scans = 0;             // runs that looked for clips to start (the rest cost one compare)
  uint64_t loopClaims = 0;        // looped RePitch voices on streamed samples: next loop passes claimed ahead (Q151)
  uint64_t loopAdopts = 0;        // ... and taken over at their wrap
  uint64_t mipFrames = 0;         // output frames read from a sample's decimated copies (Q151 item 1)
  uint64_t grains = 0;            // T6.3: Tones / Texture grains positioned (aligned: Tones)
  uint64_t slicePasses = 0;       // T6.3: Beats slice passes rendered (per run)
  uint64_t sliceClaims = 0;       // T6.3: Beats: next slices' streams claimed ahead
  uint64_t streamRestarts = 0;    // a read left the history: the stream restarted (T6.3 stretch voices, jumps)
  uint64_t stretchClaims = 0;     // T6.5: Complex / Complex Pro voices that got a stretcher
  uint64_t stretchFallbacks = 0;  // ... and ones that found none free: played as Tones (until a retry gets one)
  uint64_t stretchRetries = 0;    // T6.x-fix-warp: fallen-back voices that got a stretcher later and took over
  uint64_t handovers = 0;         // AC.fix: playing Complex voices a swap changed the law of, kept until the new one sounds
  uint64_t stretchCells = 0;      // vocoder chunks processed (dsp::kComplexChunk of its output frames each, priming included)
  uint64_t stretchCellsBlockMax = 0;  // T6.5b: the most chunks any one block processed (the priming burst bound)
  uint64_t stretchMonoClaims = 0;     // T6.5b: claims that got a mono stretcher
  uint64_t stretchLateStarts = 0;     // T6.5b: voices that started late because they were not primed (not cued)
  uint64_t stretchCues = 0;           // T6.5b: cue voices made (cue()) and adopted by a seek
  uint64_t stretchCuesAdopted = 0;
};

// Offline renders: called before a voice reads `frames` frames that a stream (still) has to deliver; it should block
// until they are there (media::SamplePool::waitFilled). Called on the rendering thread.
using StreamFill = void (*)(void* user, media::StreamId id, int64_t frames);

class ClipPlayer {
public:
  // Not RT-safe: allocates every buffer and voice, prepares the resampler's base tables.
  explicit ClipPlayer(const ClipPlayerConfig& config);
  ~ClipPlayer();  // non-RT, after the audio thread stopped: releases every claimed stream
  ClipPlayer(const ClipPlayer&) = delete;
  ClipPlayer& operator=(const ClipPlayer&) = delete;
  // OPT E1: not RT-safe, one thread at a time, while the audio thread may be playing another image: the buffers `img` needs,
  // those of its slots and, once a clip has a sample, the whole stream history. (Any sample may stream: one held whole gives
  // way to others at any time. And a clip may have several voices at once. So: all or none.)
  void growFor(const AudioSequenceImage& img);
  size_t storageBytes() const noexcept { return (out_.size() + history_.size()) * sizeof(float); }  // the growing thread's

  // ---- audio thread (all RT-safe) ----
  void beginBlock(uint32_t frames) noexcept;
  // A voice of the previous image still fades: take no newer image yet.
  bool swapping() const noexcept { return prevUsers_.load(std::memory_order_relaxed) != 0; }
  // The image to play from this block on (null: none). `s` = the song sample at frame 0, `playing` the transport.
  // `move`: the tempo map changed with it while playing ("Tempo changes while playing"): the playhead was at song sample
  // `from` on the old map, the cue position goes to cueTo (INT64_MIN: drop the cue).
  struct Move {
    SampleTime from = 0;
    SampleTime cueTo = INT64_MIN;
  };
  void setImage(const AudioSequenceImage* next, SampleTime s, bool playing, const Move* move = nullptr) noexcept;
  const AudioSequenceImage* image() const noexcept { return img_; }
  // The image voices may still read besides image() (deferred mode: from a swap of this block on, until a block start
  // finds no voice of it left).
  const AudioSequenceImage* previousImage() const noexcept { return swapping() || swapPending_ ? prev_ : nullptr; }
  void play(uint32_t frame, SampleTime s0, uint32_t len) noexcept;
  void releaseAll(uint32_t frame) noexcept;
  // A seek to a cue() position adopts the cue voices (they then play primed); any other position drops them.
  void seek(SampleTime s) noexcept;
  void idle(uint32_t frames) noexcept;
  // T6.5b: prime the Complex / Complex Pro voices a playback from song sample `at` will need (clips under `at` or
  // starting within the look-ahead after it), without sounding: `frames` = this block's length (the priming budget).
  // Called every block while it applies (stopped: the playhead; looping: the loop start before a wrap); a new `at`
  // drops the old cue. Costs one compare once the cue is primed. `streams` (AF.0, a loop's wrap): the streamed clips of
  // the other warps too (a locate's streams are prefetched off the audio thread: SamplePool::prefetch).
  void cue(SampleTime at, uint32_t frames, bool streams = false) noexcept;
  SampleTime cuePosition() const noexcept { return cueAt_; }  // INT64_MIN: none
  SampleTime cueLead() const noexcept { return lookahead_; }  // how long before a wrap the loop start is cued
  void endBlock() noexcept;

  // ---- MT.6: clip-slot tasks (ARCHITECTURE "2. Threads", the audio task graph) ----
  // Every call above acts on each slot on its own: slots share nothing but the pools (voices, history buffers,
  // stretchers, streams: all lock-free). Immediate mode (the default: tests, the preview, offline bounces): each call
  // renders at once. Deferred mode (the engine's timeline under a ProjectProgram): the calls of a block only RECORD
  // what to do (a script of at most kMaxOps steps; a longer block replays what it has so far first, serially); after
  // endBlock, renderSlot(k) replays the script for slot k (each slot in its own task, any thread, slots in parallel),
  // renderRest the slots no task renders, and finishBlock (serial, after all of them) folds the threads' stats. Slot
  // k's channels() / active() are this block's from the end of its renderSlot on (the last block's before it), so a
  // reader runs after the slot's task (the graph's edge). Every slot must be rendered once per recorded block.
  // Non-RT, the audio thread not running. setThreads: the most threads that render slots at once (each has its own
  // scratch; renderSlot's worker < threads; it only grows).
  void setDeferred(bool deferred);
  void setThreads(uint32_t threads);
  bool deferred() const noexcept { return deferred_; }
  void renderSlot(uint32_t slot, uint32_t worker) noexcept;      // RT-safe (deferred mode, after endBlock)
  void renderRest(const uint8_t* hasTask, uint32_t n) noexcept;  // RT-safe, serial: every slot k ≥ n or !hasTask[k]
  void finishBlock() noexcept;                                   // RT-safe, serial

  const float* const* channels() const noexcept { return ptrs_.data(); }  // [slot · kClipChannels + c]
  const uint8_t* active() const noexcept { return active_.data(); }       // per slot: audio this block
  uint32_t numSlots() const noexcept { return cfg_.slots; }
  // AF.2: how many output frames the slot can still play from what is in memory (the resident head, then what its stream
  // has read ahead), at the clips' own rate; kNeverDry: it needs no more from the disk. For forward clips without
  // time-stretch or a sample loop; others count what their stream holds. RT-safe, serial (between two blocks).
  static constexpr int64_t kNeverDry = INT64_MAX;
  int64_t framesAhead(uint32_t slot) const noexcept;
  uint32_t liveVoices() const noexcept { return liveCount_.load(std::memory_order_relaxed); }
  // Folded at the end of each block (finishBlock, or an immediate endBlock). MT.6: `scans` counts slots.
  const ClipPlayerStats& stats() const noexcept { return stats_; }
  // T6.5: the Complex / Complex Pro stretchers (null with stretchCapacity 0): free count, latency, memory.
  const dsp::StretchPool* stretchPool() const noexcept { return stretch_.get(); }
  // T6.x-fix-warp (M6 review H2): stretchFallbacks for other threads (the CPU meter's info text). RT-safe to read.
  uint64_t stretchFallbacksShared() const noexcept { return fallbacksShared_.load(std::memory_order_relaxed); }
  // The stretchers an image's Complex clips need at once (M6 review H2, L15), per kind: for each slot with Complex
  // clips of that kind, 2 (the playing voice and its cue before a loop wrap, or its fade-out after a swap / locate) or
  // 3 when it has more than one (and the next clip's look-ahead claim). Not RT-safe (the publishing thread).
  struct StretchDemand {
    uint32_t stereo = 0, mono = 0;
  };
  static StretchDemand stretchDemand(const AudioSequenceImage& img);
  // Audio thread: takes over stretchers dsp::StretchPool::build() made off the thread (at this player's rate, with
  // dsp::kComplexFrames output frames). Those beyond the capacity stay unused until the player is destroyed. RT-safe.
  void adoptStretchers(dsp::StretchPool::Slot* list) noexcept;

  // Non-RT, while the audio thread does not run (offline renders): see StreamFill. Null removes it. While one is set
  // Complex voices also prime at once, with no per-block budget (T6.5b: nothing to overrun offline; no late starts).
  void setStreamFill(StreamFill fn, void* user) noexcept {
    fill_ = fn;
    fillUser_ = user;
  }

  // Where a voice of clip `c` (of `img`) starting at song sample s claims its stream: the cursor's first frame and
  // direction (media::SampleCursor::start), exactly as the player computes it, for SamplePool::prefetch. nullopt: the
  // clip is not under s, or has no sample. `blockFrames` = the engine block (RePitch rates are per block). RT-safe
  // (the player computes its own claims with it).
  struct StreamStart {
    int64_t frame = 0;
    media::Direction dir = media::Direction::Forward;
  };
  static std::optional<StreamStart> streamStart(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c,
                                                SampleTime s, uint32_t blockFrames) noexcept;  // RT-safe

private:
  enum class State : uint8_t { Pending, Playing, Releasing };
  struct Reader {
    uint32_t buf = 0xFFFFFFFFu;  // history buffer index
    int64_t lo = 0, hi = 0;      // file frames [lo, hi) held, starting at buffer offset `off`
    uint32_t off = 0;
    media::Direction dir = media::Direction::Forward;
    bool started = false;
    media::SampleCursor<media::PooledSample> cursor;  // streamed samples are pool entries (stable across swaps)
    // Looped RePitch (Q151 item 7): the next loop pass, claimed ahead of a wrap (valid until a wrap adopts it; every
    // pass starts at the same place, so a claim no wrap needed stays good for the next one). Forward: it reads from
    // aheadFrame on; reverse: its reads end at aheadFrame.
    media::SampleCursor<media::PooledSample> ahead;
    int64_t aheadFrame = 0;
    media::Direction aheadDir = media::Direction::Forward;
    bool aheadValid = false;
    SampleTime pass = INT64_MIN;  // T6.3 Beats: the entry sample of the slice pass this reader serves
  };
  // PF.4b: what every block of a plain (RePitch / Off) voice reads comes first, so it sits on the voice's first two
  // cache lines (cue, stretch and takeover are read for every voice; the stretch modes' state is cold).
  struct alignas(64) Voice {
    const AudioSequenceImage* img = nullptr;
    const AudioSequenceImage::Clip* clip = nullptr;
    SampleTime vs = 0;                 // song sample of the voice's next output frame (its own clock once releasing)
    SampleTime lastWrap = INT64_MIN;   // RePitch loops: the last wrap at or before vs (declick)
    SampleTime nextWrap = INT64_MAX;   // ... and the next one the last run saw coming
    uint32_t slot = 0;
    State state = State::Pending;
    bool cue = false;                  // T6.5b: a cue voice (cue()), silent until a seek adopts it
    bool plain = false;                // a Complex clip's voice that reads the file straight (straight, below)
    uint32_t inPos = 0, inLen = 0;     // a start in the middle of the clip: fade in
    uint32_t relPos = 0, relLen = 0;   // releasing: fade out
    float gainFrom = 1.0f;             // a swap that changed the gain: ramp from gainFrom over rampLen
    uint32_t rampPos = 0, rampLen = 0;
    // T6.5 Complex / Complex Pro: its stretcher (dsp::StretchPool::kNone: none, the voice plays as Tones); see below.
    uint32_t stretch = 0xFFFFFFFFu;
    // T6.x-fix-warp (H2): a Complex voice playing as Tones that got a stretcher later: `takeover` is the voice index
    // that will replace it (it fades out where that one starts); the replacement's `replaces` points back. kNone: none.
    uint32_t takeover = 0xFFFFFFFFu, replaces = 0xFFFFFFFFu;
    uint32_t prevLive = 0xFFFFFFFFu, nextLive = 0xFFFFFFFFu;  // MT.6: its slot's live list (start order)
    bool countsPrev = false;           // MT.6: counted in prevUsers_ (it reads the previous image)
    Reader reader;
    Reader reader2;                    // T6.3 Beats: the other slice's stream
    dsp::WarpGrains grains;            // T6.3 Tones / Texture: the last grains positioned (SM.4: pq/dsp/warp_voice.h)
    // T6.5 Complex / Complex Pro: the stream its stretcher is fed (cx: dsp::ComplexStream, not primed until its first
    // prime) and its vocoder clock: song sample t reads y = (t − tA) · pitch rate.
    // T6.5b: the priming schedule: by song sample t, frames up to primeBase + (t − primeFrom) · dsp::kComplexPrimeRate
    // · max(1, pitch rate) may be computed.
    SampleTime soundFrom = 0;          // the song sample it started sounding at (Pending → Playing)
    SampleTime primeFrom = 0;
    int64_t primeBase = 0;
    SampleTime tA = 0;
    dsp::ComplexStream cx;
    // plain: song sample t reads pos + (t − at)·step (32.32); natural / whole as the clip's (AQ.19), at `at`.
    struct Straight {
      SampleTime at = 0;
      int64_t pos = 0, step = 0, whole = 0;
      SampleTime since = 0;  // its clip stretches from here on (a tempo change)
      bool natural = false;
    } straight;
  };
  // T6.3 Beats: one pass of one slice (audio_sequence.h "Beats"); entryU / exitU: the forward-time unfolded content
  // bounds of the slice in this pass; next INT64_MAX: none before the clip ends; L +inf: to the clip's end.
  using SlicePass = dsp::WarpSlicePass;
  // SM.4: the renderers are dsp::warpRenderGrains / warpRenderSlices (pq/dsp/warp_voice.h) over this host.
  struct WarpHost;
  // One contiguous piece of source positions for a run of output frames.
  // Trivial (no member initialisers): a run's Piece array lives on the audio thread's stack and must not be zeroed
  // per call (kMaxPieces of them; pieces() writes every field it hands out).
  struct Piece {
    uint32_t at, frames;  // output frames [at, at + frames) of the run
    int64_t pos, step;    // 32.32 source position of the first frame, per frame
    bool wrap;            // RePitch: the piece starts at a loop wrap
  };

  // MT.6: one step of a block, as recorded (deferred mode) or applied at once; replayed slot by slot.
  enum class OpKind : uint8_t { Begin, Image, Release, Seek, Play, Idle, Cue, End };
  struct Op {
    OpKind kind = OpKind::Begin;
    bool streams = false;       // Cue: AF.0
    // Seek: a cue was set / the seek is to it. Cue: a new position (drop the old cue) / scan. Image: a Move / keep the cue
    bool a = false, b = false;
    uint32_t frame = 0, len = 0;
    SampleTime s = 0;
    SampleTime cueFrames = 0;  // Cue: song samples cued at this position before this call (M10's stagger)
    SampleTime from = 0, cueBy = 0;  // Image, a Move: the playhead before; how far the cue position goes
    const AudioSequenceImage* img = nullptr;   // the image from this step on (Image: the new one)
    const AudioSequenceImage* prev = nullptr;  // Image: the one before
  };
  static constexpr uint32_t kMaxOps = 96;  // per block (a run is ≤ 4 steps; Timeline::kMaxRuns = 16)
  // Per-thread scratch and stats (MT.6: slots render in parallel; one Work per thread).
  struct Work {
    AlignedBuffer<float> scratch;       // 2 × historyFrames: gathered resident reads
    AlignedBuffer<float> env;           // maxBlockFrames
    AlignedBuffer<float> gain;          // maxBlockFrames: a slice's / grain's gains (T6.3)
    AlignedBuffer<float> corrA, corrB;  // Tones' alignment: the previous grain's and the candidates' mono frames
    AlignedBuffer<float> stretchIn;     // 2 × stretchInCap_: a cell's (or a seek's) input, gathered
    ClipPlayerStats st;                 // this block's counts (folded by finishBlock)
    uint64_t cells = 0;                 // vocoder chunks this block
    bool dirty = false;
  };
  // Per slot (MT.6): written only by the thread rendering the slot (or serially between blocks).
  struct alignas(64) SlotState {
    uint32_t head = 0xFFFFFFFFu, tail = 0xFFFFFFFFu;  // live voices (Voice::prevLive / nextLive), in start order
    uint32_t cursor = 0;                    // the first clip of `img` not yet started
    SampleTime nextStart = INT64_MIN;       // the cursor's playStart (INT64_MIN: scan at the next run)
    const AudioSequenceImage* img = nullptr;  // the image as far as the slot's replay has come
    Work* work = nullptr;                   // the thread rendering it now
    SampleTime cueFrames = 0;               // the current Cue step's
    uint64_t block = 0;                     // the block `pos` counts in
    uint32_t pos = 0;                       // steps of the block's script replayed
    uint8_t touched = 0, touchedPrev = 0;   // audio written this block / the last one
  };

  Work& W(const Voice& v) noexcept { return *slots_[v.slot].work; }
  void record(const Op& op) noexcept;
  void applyAll(const Op& op) noexcept;          // immediate mode: one step on every slot that it concerns
  void apply(uint32_t slot, const Op& op) noexcept;
  void replay(uint32_t slot, Work& w) noexcept;  // the rest of the block's script for one slot
  bool concerns(uint32_t slot, const Op& op) const noexcept;
  void fold() noexcept;                          // the threads' stats into stats_
  void link(uint32_t slot, uint32_t idx) noexcept;
  void unlink(uint32_t idx) noexcept;
  void slotSetImage(uint32_t slot, const Op& op) noexcept;
  void slotMove(uint32_t slot, const Op& op) noexcept;  // an Image step with a Move
  bool follow(Voice& v, const AudioSequenceImage::Clip* match, const Op& op) noexcept;  // the voice goes on in the new image
  void adopt(Voice& v, const AudioSequenceImage::Clip& match, const AudioSequenceImage* next) noexcept;
  void slotReleaseAll(uint32_t slot) noexcept;
  void slotSeek(uint32_t slot, const Op& op) noexcept;
  void slotPlay(uint32_t slot, uint32_t frame, SampleTime s0, uint32_t len) noexcept;
  void slotIdle(uint32_t slot, uint32_t frames) noexcept;
  void slotCue(uint32_t slot, const Op& op) noexcept;
  void slotEnd(uint32_t slot) noexcept;
  bool hasVoice(uint32_t slot, const AudioSequenceImage::Clip* c) const noexcept;
  void startDue(uint32_t slot, SampleTime s0, SampleTime s1) noexcept;
  uint32_t startVoice(uint32_t slot, const AudioSequenceImage::Clip& c, SampleTime s0) noexcept;  // kNone: refused
  void countPrev(Voice& v) noexcept;
  void endVoice(uint32_t idx) noexcept;
  void releaseVoice(Voice& v) noexcept;
  // Renders [frame, frame + n) of the block from the voice's clock; false when the voice is over.
  bool renderVoice(Voice& v, uint32_t frame, uint32_t len) noexcept;
  void renderRun(Voice& v, uint32_t frame, SampleTime s, uint32_t n) noexcept;
  uint32_t pieces(Voice& v, SampleTime s, uint32_t n, Piece* out, SampleTime* nextWrap) noexcept;
  void copyFrames(Voice& v, const media::SampleView& view, int64_t at, int32_t dir, uint32_t n, float* const* out,
                  const float* env, float gain) noexcept;  // AQ.19
  void read(Voice& v, Reader& r, const media::SampleView& view, const Piece& p, float* const* out, const float* env,
            float gain, int64_t keep) noexcept;
  // The frames [first, last) of the clip's source: base[c] + (f − *baseFrame) is frame f. Resident: in place (or
  // gathered with zeros into the scratch buffer); streamed: through reader r (ensure). False: nothing to read.
  bool source(Voice& v, Reader& r, const media::SampleView& view, int64_t first, int64_t last, bool forward, int64_t keep,
              const float** base, int64_t* baseFrame) noexcept;
  bool ensure(Voice& v, Reader& r, const media::SampleView& view, int64_t first, int64_t last, bool forward, int64_t keep,
              const float** base, int64_t* baseFrame) noexcept;
  // T6.3, the time-stretch modes.
  const float* stretchEnvelope(Voice& v, SampleTime s, uint32_t n) noexcept;  // null: flat (the clip gain)
  void renderStretch(Voice& v, uint32_t frame, SampleTime s, uint32_t n) noexcept;
  void renderPlain(Voice& v, uint32_t frame, SampleTime s, uint32_t n) noexcept;  // Voice::plain
  Reader& passReader(Voice& v, const SlicePass& p, SampleTime s) noexcept;
  void claimSlice(Voice& v, const media::SampleView& view, const SlicePass& current, SampleTime runEnd) noexcept;
  static SlicePass passFromU(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, double u) noexcept;
  static SlicePass passOf(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, int64_t fold, int64_t j) noexcept;
  // The pass of the slice after / before p in content (stepping its index and fold).
  static SlicePass passAbove(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, const SlicePass& p) noexcept;
  static SlicePass passBelow(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, const SlicePass& p) noexcept;
  static SlicePass passAt(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, SampleTime s) noexcept;
  static SlicePass nextPass(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, const SlicePass& p) noexcept;
  static bool prevPass(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, const SlicePass& p,
                       SlicePass* out) noexcept;
  static int64_t stretchStreamFrame(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, SampleTime s,
                                    bool* forward, bool complex) noexcept;
  void claimAhead(Voice& v, const media::SampleView& view, int64_t step) noexcept;  // Q151 item 7
  static void stopReader(Reader& r) noexcept;
  // T6.5 Complex / Complex Pro.
  void renderComplex(Voice& v, const media::SampleView& view, SampleTime s, uint32_t n, float* const* out,
                     const float* env) noexcept;
  void primeComplex(Voice& v, const media::SampleView& view, SampleTime t0) noexcept;
  // A pending voice's priming up to song sample upTo (its schedule); a cue voice's: `frames` worth of budget.
  void advanceComplex(Voice& v, const media::SampleView& view, SampleTime upTo, uint32_t frames) noexcept;
  // A pending voice due to sound at v.vs: primes it if needed and moves v.vs to where its schedule allows (faded in).
  void gateComplex(Voice& v, const media::SampleView& view) noexcept;
  int64_t complexFirstFrame(const AudioSequenceImage::Clip& c) const noexcept;  // ys: where its priming starts
  void endCues(uint32_t slot) noexcept;
  // The vocoder frames [.., last) in the voice's buffer (frames below keepFrom may be dropped to make room).
  void complexEnsure(Voice& v, const media::SampleView& view, int64_t keepFrom, int64_t last) noexcept;
  struct ComplexHost;  // the clip as dsp::ComplexStream's host (its law at (t − tA)·r, its source through source())
  dsp::ComplexIn complexIn(Work& w) noexcept { return {{w.stretchIn.data(), w.stretchIn.data() + stretchInCap_}, stretchInCap_}; }
  bool canStretch(const ClipSample& cs) const noexcept;     // a voice, a stretcher and (streamed) a buffer are free
  void retryStretch(Voice& v, SampleTime s0) noexcept;      // H2: a fallen-back (or plain) voice claims a stretcher
  bool handOver(Voice& v, const AudioSequenceImage::Clip* match, SampleTime s) noexcept;  // AC.fix: a swapped law
  SampleTime takeoverAt(Voice& v, SampleTime s1) noexcept;  // where its replacement starts (INT64_MAX: not before s1)
  void unlinkTakeover(Voice& v) noexcept;
  float* touch(uint32_t slot) noexcept;  // the slot's channel 0 (channel 1 follows), cleared on its first write
  void seekCursors(uint32_t slot, SampleTime s) noexcept;

  ClipPlayerConfig cfg_;
  uint32_t declick_ = 0;
  uint32_t takeoverFade_ = 0;  // a second voice of the same clip takes over (slotPlay)
  SampleTime lookahead_ = 0;
  const AudioSequenceImage* img_ = nullptr;   // as of the last recorded step
  const AudioSequenceImage* prev_ = nullptr;
  std::atomic<uint32_t> prevUsers_{0};        // live voices still reading prev_ (any slot)
  bool swapPending_ = false;                  // deferred: a swap recorded this block (its users not counted yet)
  std::vector<Voice> voices_;
  IndexStack freeVoices_;                     // MT.6: lock-free (slots claim in parallel)
  IndexStack freeBuffers_;                    // history buffers
  std::atomic<uint32_t> liveCount_{0};
  GrownBuffer<float> history_;          // streamBuffers × 2 × historyFrames
  GrownBuffer<float> out_;              // slots × 2 × maxBlockFrames
  AlignedBuffer<float> zeros_;          // maxBlockFrames
  std::unique_ptr<dsp::StretchPool> stretch_;  // T6.5 (null: stretchCapacity 0); each stretcher's recent output in it
  dsp::StretchPool::Slot* stretchSpill_ = nullptr;  // adopted beyond the capacity: freed with the player
  std::atomic<uint64_t> fallbacksShared_{0};
  uint32_t stretchInCap_ = 0;
  std::vector<std::unique_ptr<Work>> work_;  // per thread (work_[0]: immediate mode and serial replays)
  std::vector<SlotState> slots_;
  std::vector<uint8_t> busy_;           // per slot: a voice, or audio now or in the block before (its replay sets it)
  std::vector<uint8_t> imgMask_;        // per slot: a clip in maskImg_[0] or [1] (renderRest)
  const AudioSequenceImage* maskImg_[2] = {nullptr, nullptr};
  Op ops_[kMaxOps];                     // deferred: the block's script
  uint32_t numOps_ = 0;
  uint32_t opsTotal_ = 0, opsFlushed_ = 0;  // steps recorded this block; replayed by every slot (a full script)
  uint64_t block_ = 0;
  bool deferred_ = false;
  bool open_ = false;                   // deferred: a block is recorded and not finished
  // T6.5b: the cue as recorded (the steps carry what each slot needs of it).
  SampleTime cueAt_ = INT64_MIN;        // the cue position (INT64_MIN: none)
  bool cueScanned_ = false;             // ... its voices are made
  SampleTime cueFrames_ = 0;            // M10: song samples cued at this position so far (staggers the voices' starts)
  std::vector<const float*> ptrs_;      // slots × 2
  std::vector<uint8_t> active_;         // slots
  uint32_t frames_ = 0;
  StreamFill fill_ = nullptr;
  void* fillUser_ = nullptr;
  ClipPlayerStats stats_;
};

}  // namespace pq::engine
