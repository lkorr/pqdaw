// The clip player (T5.4): pq/engine/clip_player.h.
#include "pq/engine/clip_player.h"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <numbers>

#include "pq/core/automation_curve.h"
#include "pq/core/clip_envelope.h"
#include "pq/core/rt_scope.h"
#include "pq/dsp/resample.h"
#include "pq/dsp/warp.h"

namespace pq::engine {

namespace {
// SW.B4: an offline render's blocking stream fill (StreamFill: SamplePool::waitFilled waits on the disk thread's events)
// is a wait by design: renders must not depend on disk speed. Only offline renders install one (a device's engine never
// does), so it runs with the RtScope trap suspended; everything around it stays trapped.
void offlineFill(StreamFill fill, void* user, media::StreamId id, int64_t frames) noexcept {
  RtTrapSuspend offline;
  fill(user, id, frames);
}
}  // namespace

namespace {

constexpr int64_t kOne = dsp::kFixedOne;
constexpr uint32_t kMaxPieces = 128;  // a run: up to maxBlock / kRePitchGrid + 1 cells, plus loop wraps and segment changes
constexpr uint32_t kNone = 0xFFFFFFFFu;
constexpr SampleTime kStreamClaim = 4800;  // song samples a stream claimed in the middle of a clip gets before it is read
constexpr double kTempoJump = 1.2;  // a Move that slows the law down by more: a fresh Complex voice takes over (slotMove)
constexpr double kTakeoverFade = 0.01;  // seconds: 2 ms at any phase of a tone clicks (−51 dB above 2.5 kHz, 10 ms: −67 dB)
constexpr int64_t kSlack = 8;  // history frames kept below what the filter needs (rounding of re-anchored rates)

using dsp::floorDiv;
using dsp::toFixed;

// anchor + d · step in 32.32 (pq/dsp/fixed.h).
int64_t lawAt(int64_t anchor, SampleTime d, int64_t step) noexcept { return dsp::fixedAt(anchor, d, step); }  // RT-safe
// AQ.19: the frame of its file at the engine's rate a clip at the file's own speed plays at song sample s.
int64_t wholeAt(const AudioSequenceImage::Clip& c, SampleTime s) noexcept {  // RT-safe
  return c.whole + (c.reverse ? c.bodyStart - s : s - c.bodyStart);
}

bool sameSegments(const AudioSequenceImage& ia, const AudioSequenceImage::Clip& a, const AudioSequenceImage& ib,
                  const AudioSequenceImage::Clip& b) noexcept {  // RT-safe
  const std::span<const dsp::WarpSeg> x = ia.segments(a), y = ib.segments(b);
  if (x.size() != y.size()) return false;
  for (size_t i = 0; i < x.size(); ++i)
    if (!(x[i] == y[i])) return false;
  return true;
}

bool sameSlices(const AudioSequenceImage& ia, const AudioSequenceImage::Clip& a, const AudioSequenceImage& ib,
                const AudioSequenceImage::Clip& b) noexcept {  // RT-safe
  const std::span<const double> x = ia.sliceContent(a), y = ib.sliceContent(b);
  const std::span<const double> fx = ia.sliceFrame(a), fy = ib.sliceFrame(b);
  if (x.size() != y.size()) return false;
  for (size_t i = 0; i < x.size(); ++i)
    if (x[i] != y[i] || fx[i] != fy[i]) return false;
  return true;
}

// A warped clip whose content lies on the same ticks (its samples may have moved with the tempo) over the same sample.
bool sameContent(const AudioSequenceImage& ia, const AudioSequenceImage::Clip& a, const AudioSequenceImage& ib,
                 const AudioSequenceImage::Clip& b) noexcept {  // RT-safe
  return a.reverse == b.reverse && a.warpKey == b.warpKey && a.sample != AudioSequenceImage::kNoSample &&
         b.sample != AudioSequenceImage::kNoSample && ia.sample(a.sample).sameAs(ib.sample(b.sample)) && a.start == b.start &&
         a.length == b.length && a.contentStart == b.contentStart && a.loop.enabled == b.loop.enabled &&
         a.loop.start == b.loop.start && a.loop.end == b.loop.end && sameSegments(ia, a, ib, b);
}

// Same source law (a swap keeps the voice): positions equal at s, same step / content mapping, same sample. Complex
// Pro's formant settings are not part of it: the kept voice's stretcher takes them at once (AC.fix: a formant edit
// used to replace the voice, which re-primed: silent for its priming, and for a whole knob drag).
bool sameLaw(const AudioSequenceImage& ia, const AudioSequenceImage::Clip& a, const AudioSequenceImage& ib,
             const AudioSequenceImage::Clip& b, SampleTime s) noexcept {  // RT-safe
  if (a.warp != b.warp || a.reverse != b.reverse || a.warpKey != b.warpKey || a.sample == AudioSequenceImage::kNoSample ||
      b.sample == AudioSequenceImage::kNoSample || !ia.sample(a.sample).sameAs(ib.sample(b.sample)))
    return false;
  if (a.warp == dsp::AudioWarp::Off) {
    if (a.natural && b.natural) return a.step == b.step && wholeAt(a, s) == wholeAt(b, s);  // (AQ.19: also with its start trimmed)
    return a.step == b.step && lawAt(a.anchor, s - a.bodyStart, a.step) == lawAt(b.anchor, s - b.bodyStart, b.step);
  }
  if (!sameSegments(ia, a, ib, b)) return false;
  if (dsp::warpStretches(a.warp))  // T6.3: grains and slices are anchored on the clip's own samples
    return a.bodyStart == b.bodyStart && a.start == b.start && a.length == b.length &&
           a.contentStart == b.contentStart && a.loop.enabled == b.loop.enabled && a.loop.start == b.loop.start &&
           a.loop.end == b.loop.end && a.pitchStep == b.pitchStep && a.grain == b.grain && a.alignLags == b.alignLags &&
           a.alignLen == b.alignLen && a.jitter == b.jitter && a.seed == b.seed && a.sliceLoop == b.sliceLoop &&
           a.envelope == b.envelope && a.playStart == b.playStart && sameSlices(ia, a, ib, b);
  return a.start == b.start && a.contentStart == b.contentStart && a.loop.enabled == b.loop.enabled &&
         a.loop.start == b.loop.start && a.loop.end == b.loop.end && a.framesPerTick == b.framesPerTick &&
         (!a.reverse || a.length == b.length) && ia.repitchOffset(a, s) == ib.repitchOffset(b, s);
}

// The static envelope's shape at song sample t (without the clip gain): the shared law (pq/core/clip_envelope.h; the
// arrangement draws the waveform with it), a crossfade sampled at the sample's centre. RT-safe.
float staticShape(const AudioSequenceImage::Clip& c, SampleTime t) noexcept {
  return static_cast<float>(clipEnvelopeShape(c, t, 0.5));
}


// RePitch content positions are linear on a fixed grid of kRePitchGrid song samples (M5 review M3): each cell
// [g, g + G) of the song gets the law through its two ends, whatever the engine block or run boundaries are, so a
// render is bit-identical across block sizes. GR.13: a warped clip's cells are also cut at its clip warp's knots (its
// anchors; AudioSequenceImage::warpPieceSamples), so Rc⁻¹ is linear inside each cell (positions on the song alone, as
// before). Inside a cell the position is base + j · step − m · span (32.32,
// wrapping), with m the loop folds since the cell start; pieces split where m changes (a wrap) and at cell edges.
constexpr SampleTime kRePitchGrid = 64;  // 1.3 ms: a ramp's chord error stays ~1e-3 frames (256 gave ~0.02)

struct RePitchCell {
  SampleTime g = 0;   // the cell's first song sample
  SampleTime e = 0;   // one past its last (g + kRePitchGrid unless a warp knot cuts it)
  double pA = 0.0;    // unfolded content position (ticks) at g
  double dp = 0.0;    // per song sample
  double qA = 0.0;    // pA folded
  int64_t m0 = 0;     // folds of pA
};

// The cell holding t: [*g, *e), the grid cell cut at the clip's warp knots (GR.13). RT-safe.
void cellBounds(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, SampleTime t, SampleTime* g,
                SampleTime* e) noexcept {
  const SampleTime g0 = (t >= 0 ? t : t - (kRePitchGrid - 1)) / kRePitchGrid * kRePitchGrid;
  *g = g0;
  *e = g0 + kRePitchGrid;
  if (!c.warped) return;
  SampleTime lo = 0, hi = 0;
  img.warpPieceSamples(c, t, &lo, &hi);
  *g = std::max(g0, lo);
  *e = std::min(g0 + kRePitchGrid, hi);
}

RePitchCell rePitchCell(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, SampleTime t) noexcept {  // RT-safe
  RePitchCell k;
  cellBounds(img, c, t, &k.g, &k.e);
  const auto L = static_cast<double>(c.length);
  const double oA = img.repitchOffset(c, k.g), oB = img.repitchOffset(c, k.e);
  k.pA = static_cast<double>(c.contentStart) + (c.reverse ? L - oA : oA);
  const double pB = static_cast<double>(c.contentStart) + (c.reverse ? L - oB : oB);
  k.dp = (pB - k.pA) / static_cast<double>(k.e - k.g);
  k.qA = c.law.fold(k.pA);
  k.m0 = c.law.folds(k.pA);
  return k;
}

// The folded content at t of a cell whose fold count there is m. RT-safe.
double cellContent(const RePitchCell& k, const AudioSequenceImage::Clip& c, SampleTime t, int64_t m) noexcept {
  const double span = c.looped ? static_cast<double>(c.loop.end - c.loop.start) : 0.0;
  return k.qA + static_cast<double>(t - k.g) * k.dp - static_cast<double>(m - k.m0) * span;
}

// The first sample in [t + 1, limit) where the content (fold count m throughout) leaves segment `seg`; limit when
// none. RT-safe.
SampleTime nextSegChange(const RePitchCell& k, const AudioSequenceImage::Clip& c, SampleTime t, int64_t m, uint32_t seg,
                         SampleTime limit) noexcept {
  const dsp::WarpLaw& law = c.law;
  const dsp::WarpSeg* g = law.segs();
  if (law.count < 2 || k.dp == 0.0 || t + 1 >= limit) return limit;
  const double span = c.looped ? static_cast<double>(c.loop.end - c.loop.start) : 0.0;
  const double shift = static_cast<double>(m - k.m0) * span;
  double j = 0.0;
  if (k.dp > 0.0) {
    if (seg + 1 >= law.count) return limit;
    j = std::ceil((g[seg + 1].x0 + shift - k.qA) / k.dp);
  } else {
    if (seg == 0) return limit;
    j = std::floor((k.qA - shift - g[seg].x0) / -k.dp) + 1.0;
  }
  const double rel = static_cast<double>(limit - k.g);
  SampleTime x = j >= rel ? limit : k.g + static_cast<SampleTime>(std::max(j, 0.0));
  if (x <= t) x = t + 1;
  while (x > t + 1 && law.pieceAt(cellContent(k, c, x - 1, m)) != seg) --x;
  while (x < limit && law.pieceAt(cellContent(k, c, x, m)) == seg) ++x;
  return x;
}

int64_t cellFolds(const RePitchCell& k, const AudioSequenceImage::Clip& c, SampleTime t) noexcept {  // RT-safe
  return c.law.folds(k.pA + static_cast<double>(t - k.g) * k.dp);
}

// The first sample after t (exclusive) in [t + 1, limit) where the fold count of the cell's law differs from m;
// limit when none. RT-safe.
SampleTime nextFoldChange(const RePitchCell& k, const AudioSequenceImage::Clip& c, SampleTime t, int64_t m,
                          SampleTime limit) noexcept {
  if (!c.looped || k.dp == 0.0 || t + 1 >= limit) return limit;
  const auto end = static_cast<double>(c.loop.end), span = static_cast<double>(c.loop.end - c.loop.start);
  double j = 0.0;
  if (k.dp > 0.0) {  // the count becomes m + 1 at p = end + m · span
    j = std::ceil((end + static_cast<double>(m) * span - k.pA) / k.dp);
  } else {  // the count becomes m − 1 below p = end + (m − 1) · span
    if (m == 0) return limit;
    j = std::floor((k.pA - (end + static_cast<double>(m - 1) * span)) / -k.dp) + 1.0;
  }
  const double rel = static_cast<double>(limit - k.g);
  SampleTime x = j >= rel ? limit : k.g + static_cast<SampleTime>(std::max(j, 0.0));
  if (x <= t) x = t + 1;
  // The formula can be one off where p lands on a boundary: settle it on the count itself (monotonic in t).
  while (x > t + 1 && cellFolds(k, c, x - 1) != m) --x;
  while (x < limit && cellFolds(k, c, x) == m) ++x;
  return x;
}

// RePitch: the source pieces of a run of n output frames from song sample s (wrap[i]: piece i starts at a loop wrap).
// Returns the count; *wrapAfter = the next wrap after the run, exact when it is within `horizon` samples of the run's
// end (the declick needs it), else an estimate beyond that (stream look-ahead only; INT64_MAX: none).
uint32_t repitchPieces(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, SampleTime s, uint32_t n,
                       SampleTime horizon, int64_t* pos, int64_t* step, uint32_t* at, bool* wrap,
                       SampleTime* wrapAfter) noexcept {  // RT-safe
  const SampleTime end = s + n;
  const dsp::WarpLaw& law = c.law;
  const bool multi = law.count > 1;
  RePitchCell k = rePitchCell(img, c, s);
  // The fold count of the sample before the run, by its own cell's law (a wrap may fall on the run's first frame).
  int64_t prevM = 0;
  if (c.looped) {
    const RePitchCell kp = s - 1 >= k.g ? k : rePitchCell(img, c, s - 1);
    prevM = cellFolds(kp, c, s - 1);
  }
  uint32_t count = 0;
  SampleTime t = s;
  while (t < end && count < kMaxPieces) {
    if (t >= k.e) k = rePitchCell(img, c, t);
    const SampleTime cellEnd = std::min(k.e, end);
    const int64_t m = cellFolds(k, c, t);
    const bool last = count + 1 == kMaxPieces;
    const SampleTime nextFold = last ? end : nextFoldChange(k, c, t, m, cellEnd);
    // T6.3: the segment the piece reads in; it ends where the content leaves it (the law is linear inside).
    const uint32_t sg = multi ? law.pieceAt(cellContent(k, c, t, m)) : 0;
    const SampleTime next = multi && !last ? nextSegChange(k, c, t, m, sg, nextFold) : nextFold;
    const dsp::WarpSeg& w = law.segs()[sg];
    // The segment's law at the cell start (extrapolated): exact for the one implied segment as M5's base.
    const int64_t base = toFixed(w.frame(k.qA));
    const int64_t st = toFixed(k.dp * w.slope);
    const int64_t spanF = c.looped ? toFixed(static_cast<double>(c.loop.end - c.loop.start) * w.slope) : 0;
    at[count] = static_cast<uint32_t>(t - s);
    pos[count] = static_cast<int64_t>(static_cast<uint64_t>(base) + static_cast<uint64_t>(t - k.g) * static_cast<uint64_t>(st) -
                                      static_cast<uint64_t>(m - k.m0) * static_cast<uint64_t>(spanF));
    step[count] = st;
    wrap[count] = c.looped && m != prevM;
    ++count;
    prevM = m;  // the count of the piece's last sample (constant over the piece)
    t = next;
  }
  *wrapAfter = INT64_MAX;
  if (!c.looped || k.dp == 0.0) return count;
  // Exactly, over the cells up to `horizon` past the run.
  const SampleTime limit = end + std::max<SampleTime>(horizon, 0);
  for (SampleTime u = end; u <= limit;) {
    if (u >= k.e || u < k.g) k = rePitchCell(img, c, u);
    const int64_t m = cellFolds(k, c, u);
    if (m != prevM) {
      *wrapAfter = u;
      return count;
    }
    const SampleTime cellEnd = std::min(k.e, limit + 1);
    const SampleTime x = nextFoldChange(k, c, u, m, cellEnd);
    if (x < cellEnd) {
      *wrapAfter = x;
      return count;
    }
    prevM = m;
    u = cellEnd;
  }
  // Beyond the horizon: the last cell's law extended (an estimate, kept past the horizon).
  const SampleTime far = nextFoldChange(k, c, limit, cellFolds(k, c, limit), INT64_MAX / 4);
  if (far < INT64_MAX / 4) *wrapAfter = std::max(far, limit + 1);
  return count;
}

}  // namespace

ClipPlayer::ClipPlayer(const ClipPlayerConfig& config) : cfg_(config) {
  cfg_.slots = std::max(cfg_.slots, 1u);
  cfg_.maxBlockFrames = std::max(cfg_.maxBlockFrames, 1u);
  cfg_.maxVoices = std::max(cfg_.maxVoices, 1u);
  cfg_.historyFrames = std::max(cfg_.historyFrames, 4096u);
  if (!(cfg_.sampleRate >= 1000.0)) cfg_.sampleRate = 48000.0;
  declick_ = static_cast<uint32_t>(std::lround(std::max(cfg_.declickSeconds, 0.0) * cfg_.sampleRate));
  takeoverFade_ = static_cast<uint32_t>(std::lround(kTakeoverFade * cfg_.sampleRate));
  lookahead_ = static_cast<SampleTime>(std::llround(std::max(cfg_.lookaheadSeconds, 0.0) * cfg_.sampleRate));
  voices_.resize(cfg_.maxVoices);
  freeVoices_.reset(cfg_.maxVoices);
  for (uint32_t i = cfg_.maxVoices; i-- > 0;) freeVoices_.push(i);  // (voice 0 on top)
  freeBuffers_.reset(cfg_.streamBuffers);
  for (uint32_t i = cfg_.streamBuffers; i-- > 0;) freeBuffers_.push(i);
  history_ = GrownBuffer<float>(static_cast<size_t>(cfg_.streamBuffers) * 2 * cfg_.historyFrames);
  out_ = GrownBuffer<float>(static_cast<size_t>(cfg_.slots) * kClipChannels * cfg_.maxBlockFrames);
  if (!cfg_.grown) {
    history_.grow(history_.capacity());
    out_.grow(out_.capacity());
  }
  zeros_ = AlignedBuffer<float>(static_cast<size_t>(cfg_.maxBlockFrames) + 16);
  std::memset(zeros_.data(), 0, sizeof(float) * zeros_.size());
  if (cfg_.stretchCapacity + cfg_.stretchVoices + cfg_.stretchMonoVoices > 0) {  // T6.5 (T6.x-fix-warp: grows)
    stretch_ = std::make_unique<dsp::StretchPool>(cfg_.stretchVoices, cfg_.sampleRate, cfg_.stretchMonoVoices,
                                             cfg_.stretchCapacity, dsp::kComplexFrames);
    stretchInCap_ = dsp::complexInFrames(stretch_->latency());
  }
  ptrs_.assign(static_cast<size_t>(cfg_.slots) * kClipChannels, zeros_.data());
  active_.assign(cfg_.slots, 0);
  slots_.resize(cfg_.slots);
  busy_.assign((cfg_.slots + 7u) & ~7u, 0);  // (padded to whole 8-byte words: renderRest scans words)
  imgMask_.assign(busy_.size(), 0);
  setThreads(1);
  (void)dsp::prepareSincTable(dsp::ResampleQuality::High, 256);
}

ClipPlayer::~ClipPlayer() {
  for (const SlotState& ss : slots_)
    for (uint32_t i = ss.head; i != kNone; i = voices_[i].nextLive) {
      stopReader(voices_[i].reader);
      stopReader(voices_[i].reader2);
    }
  dsp::StretchPool::destroy(stretchSpill_);
}

void ClipPlayer::growFor(const AudioSequenceImage& img) {
  const uint32_t slots = std::min(img.numSlots(), cfg_.slots);
  out_.grow(static_cast<size_t>(slots) * kClipChannels * cfg_.maxBlockFrames);
  if (history_.size() == history_.capacity()) return;
  for (uint32_t slot = 0; slot < slots; ++slot)
    for (const AudioSequenceImage::Clip& c : img.clips(slot))
      if (c.sample != AudioSequenceImage::kNoSample) return history_.grow(history_.capacity());
}

ClipPlayer::StretchDemand ClipPlayer::stretchDemand(const AudioSequenceImage& img) {
  StretchDemand d;
  const auto need = [](uint32_t n) { return n == 0 ? 0u : n == 1 ? 2u : 3u; };
  for (uint32_t slot = 0; slot < img.numSlots(); ++slot) {
    uint32_t stereo = 0, mono = 0;
    for (const AudioSequenceImage::Clip& c : img.clips(slot)) {
      if (!dsp::warpComplex(c.warp) || c.plain || c.sample == AudioSequenceImage::kNoSample) continue;
      ++(img.sample(c.sample).view().channels == 1 ? mono : stereo);
    }
    d.stereo += need(stereo);
    d.mono += need(mono);
  }
  return d;
}

void ClipPlayer::adoptStretchers(dsp::StretchPool::Slot* list) noexcept {  // RT-safe
  if (list == nullptr) return;
  stretchSpill_ = dsp::StretchPool::append(stretchSpill_, stretch_ != nullptr ? stretch_->adopt(list) : list);
  cueScanned_ = false;  // a cue may now find stretchers for clips it skipped
}

void ClipPlayer::stopReader(Reader& r) noexcept {  // RT-safe
  r.cursor.stop();
  r.ahead.stop();
  r.aheadValid = false;
}

// ---- MT.6: the block's steps, slot by slot ------------------------------------------------------------------------

void ClipPlayer::setDeferred(bool deferred) {  // non-RT, the audio thread not running
  if (open_) {  // a recorded block nobody rendered
    renderRest(nullptr, 0);
    finishBlock();
  }
  deferred_ = deferred;
  for (uint32_t k = 0; k < cfg_.slots; ++k) {  // (immediate steps do not keep busy_)
    const SlotState& ss = slots_[k];
    busy_[k] = ss.head != kNone || ss.touched != 0 || ss.touchedPrev != 0 ? 1u : 0u;
  }
}

void ClipPlayer::setThreads(uint32_t threads) {  // non-RT, the audio thread not running
  while (work_.size() < std::max(threads, 1u)) {
    auto w = std::make_unique<Work>();
    w->scratch = AlignedBuffer<float>(static_cast<size_t>(2) * cfg_.historyFrames);
    w->env = AlignedBuffer<float>(cfg_.maxBlockFrames);
    w->gain = AlignedBuffer<float>(static_cast<size_t>(cfg_.maxBlockFrames) + 16);
    w->corrA = AlignedBuffer<float>(dsp::kWarpMaxAlignLen + 64);
    w->corrB = AlignedBuffer<float>(dsp::kWarpMaxAlignLen + 2 * dsp::kWarpMaxAlignLags + 64);
    if (stretchInCap_ != 0) w->stretchIn = AlignedBuffer<float>(static_cast<size_t>(2) * stretchInCap_);
    work_.push_back(std::move(w));
  }
  for (SlotState& ss : slots_) ss.work = work_[0].get();
}

void ClipPlayer::record(const Op& op) noexcept {  // RT-safe
  if (!deferred_) {
    applyAll(op);
    return;
  }
  if (numOps_ == kMaxOps) {  // a very busy block (a loop much shorter than it): what it has so far, here
    renderRest(nullptr, 0);
    opsFlushed_ = opsTotal_;
    numOps_ = 0;
  }
  ops_[numOps_++] = op;
  ++opsTotal_;
}

// A slot with no voice, no audio now or in the block before, and no clip in the images of the step: the step changes
// nothing but its image and cursor (what apply() would do there, without the scan).
bool ClipPlayer::concerns(uint32_t slot, const Op& op) const noexcept {  // RT-safe
  const SlotState& ss = slots_[slot];
  if (ss.head != kNone || ss.touched != 0 || ss.touchedPrev != 0) return true;
  auto has = [slot](const AudioSequenceImage* im) noexcept { return im != nullptr && slot < im->numSlots() && !im->clips(slot).empty(); };
  return has(ss.img) || has(op.img);
}

void ClipPlayer::applyAll(const Op& op) noexcept {  // RT-safe (immediate mode: the caller's thread)
  Work& w = *work_[0];
  w.dirty = true;
  for (uint32_t k = 0; k < cfg_.slots; ++k) {
    SlotState& ss = slots_[k];
    ss.work = &w;
    if (concerns(k, op)) {
      apply(k, op);
    } else {
      ss.img = op.img;
      if (op.kind == OpKind::Image || op.kind == OpKind::Seek) {
        ss.cursor = 0;
        ss.nextStart = INT64_MIN;
      }
    }
  }
  if (op.kind == OpKind::End) fold();
}

void ClipPlayer::apply(uint32_t slot, const Op& op) noexcept {  // RT-safe
  SlotState& ss = slots_[slot];
  ss.img = op.img;
  switch (op.kind) {
    case OpKind::Begin:
      ss.touchedPrev = ss.touched;
      ss.touched = 0;
      break;
    case OpKind::Image: slotSetImage(slot, op); break;
    case OpKind::Release: slotReleaseAll(slot); break;
    case OpKind::Seek: slotSeek(slot, op); break;
    case OpKind::Play: slotPlay(slot, op.frame, op.s, op.len); break;
    case OpKind::Idle: slotIdle(slot, op.len); break;
    case OpKind::Cue: slotCue(slot, op); break;
    case OpKind::End: slotEnd(slot); break;
  }
}

void ClipPlayer::replay(uint32_t slot, Work& w) noexcept {  // RT-safe
  SlotState& ss = slots_[slot];
  if (ss.block != block_) {
    ss.block = block_;
    ss.pos = 0;
  }
  // (Steps a full script replayed before this slot mattered: renderRest skipped it then, they changed nothing here.)
  ss.pos = std::max(ss.pos, opsFlushed_);
  if (ss.pos >= opsTotal_) return;
  ss.work = &w;
  w.dirty = true;
  for (; ss.pos < opsTotal_; ++ss.pos) apply(slot, ops_[ss.pos - opsFlushed_]);
  const uint8_t busy = ss.head != kNone || ss.touched != 0 || ss.touchedPrev != 0 ? 1u : 0u;
  if (busy_[slot] != busy) busy_[slot] = busy;  // (a byte per slot, shared lines: written on a change only)
}

void ClipPlayer::renderSlot(uint32_t slot, uint32_t worker) noexcept {  // RT-safe (any thread, one per slot)
  if (slot < cfg_.slots) replay(slot, *work_[std::min<size_t>(worker, work_.size() - 1)]);
}

void ClipPlayer::renderRest(const uint8_t* hasTask, uint32_t n) noexcept {  // RT-safe, serial
  if (!open_) return;
  // The slots a step can concern: those with a voice or audio now or in the block before (busy_), or with a clip in
  // an image of the block (the one it began with, the one it ends with: masks cached per image pair). Any other slot
  // is left as it is: nothing in the script changes it (a later image with clips on it replays its block from the
  // start, and its swap step resets the cursor). Three bytes per slot, no slot state touched.
  // (AU.1: a cache keyed on image addresses is sound here only because both cached images are this block's current /
  // previous one, which the timeline's hazard slots 3 / 4 keep alive, and every swap recomputes it. An address of a
  // freed image can come back for a new one: keys that can outlive their image take an epoch or a serial instead.)
  const AudioSequenceImage* first = numOps_ != 0 && opsFlushed_ == 0 ? ops_[0].img : img_;
  if (first != maskImg_[0] || img_ != maskImg_[1]) {
    maskImg_[0] = first;
    maskImg_[1] = img_;
    for (uint32_t k = 0; k < cfg_.slots; ++k) {
      auto has = [k](const AudioSequenceImage* im) noexcept { return im != nullptr && k < im->numSlots() && !im->clips(k).empty(); };
      imgMask_[k] = has(first) || has(img_) ? 1u : 0u;
    }
  }
  // SW.2: the two byte masks 8 slots per word (most words are 0: a project's few live slots cost a few words, not 512
  // byte tests through `this`).
  Work& w = *work_[0];
  const uint8_t* busy = busy_.data();
  const uint8_t* img = imgMask_.data();
  const auto words = static_cast<uint32_t>(busy_.size() / 8);
  for (uint32_t i = 0; i < words; ++i) {
    uint64_t b, m;
    std::memcpy(&b, busy + 8 * i, 8);
    std::memcpy(&m, img + 8 * i, 8);
    for (uint64_t any = b | m; any != 0; any &= any - 1) {  // (bytes are 0 / 1: one bit per slot)
      const uint32_t k = 8 * i + static_cast<uint32_t>(std::countr_zero(any)) / 8;
      if (k >= cfg_.slots || (k < n && hasTask[k] != 0)) continue;
      replay(k, w);
    }
  }
}

void ClipPlayer::finishBlock() noexcept {  // RT-safe, serial
  if (!open_) return;
#ifndef NDEBUG
  for (uint32_t k = 0; k < cfg_.slots; ++k)  // every slot a step concerns rendered (its task, or the rest)
    assert((busy_[k] == 0 && imgMask_[k] == 0) || (slots_[k].block == block_ && slots_[k].pos == opsTotal_));
#endif
  open_ = false;
  fold();
}

void ClipPlayer::fold() noexcept {  // RT-safe, serial
  uint64_t cells = 0;
  for (const std::unique_ptr<Work>& wp : work_) {
    Work& w = *wp;
    if (!w.dirty) continue;
    w.dirty = false;
    ClipPlayerStats& a = stats_;
    const ClipPlayerStats& d = w.st;
    a.voicesStarted += d.voicesStarted;
    a.voicesEnded += d.voicesEnded;
    a.voicesRefused += d.voicesRefused;
    a.noHistory += d.noHistory;
    a.missingFrames += d.missingFrames;
    a.kept += d.kept;
    a.faded += d.faded;
    a.copyFrames += d.copyFrames;
    a.sincFrames += d.sincFrames;
    a.scans += d.scans;
    a.loopClaims += d.loopClaims;
    a.loopAdopts += d.loopAdopts;
    a.mipFrames += d.mipFrames;
    a.grains += d.grains;
    a.slicePasses += d.slicePasses;
    a.sliceClaims += d.sliceClaims;
    a.streamRestarts += d.streamRestarts;
    a.stretchClaims += d.stretchClaims;
    a.stretchFallbacks += d.stretchFallbacks;
    a.stretchRetries += d.stretchRetries;
    a.handovers += d.handovers;
    a.stretchCells += d.stretchCells;
    a.stretchMonoClaims += d.stretchMonoClaims;
    a.stretchLateStarts += d.stretchLateStarts;
    a.stretchCues += d.stretchCues;
    a.stretchCuesAdopted += d.stretchCuesAdopted;
    w.st = {};
    cells += w.cells;
    w.cells = 0;
  }
  stats_.stretchCellsBlockMax = std::max(stats_.stretchCellsBlockMax, cells);
}

// ---- block framing ----------------------------------------------------------------------------------------------

void ClipPlayer::beginBlock(uint32_t frames) noexcept {  // RT-safe
  frames_ = std::min(frames, cfg_.maxBlockFrames);
  if (deferred_) {
    if (open_) {  // the block before was recorded but not rendered (no program ran it): render it now
      renderRest(nullptr, 0);
      finishBlock();
    }
    ++block_;
    numOps_ = 0;
    opsTotal_ = opsFlushed_ = 0;
    swapPending_ = false;
    open_ = true;
  }
  Op op;
  op.kind = OpKind::Begin;
  op.img = img_;
  record(op);
}

float* ClipPlayer::touch(uint32_t slot) noexcept {  // RT-safe
  float* ch0 = out_.data() + static_cast<size_t>(slot) * kClipChannels * cfg_.maxBlockFrames;
  SlotState& ss = slots_[slot];
  if (ss.touched == 0) {
    ss.touched = 1;
    std::memset(ch0, 0, sizeof(float) * kClipChannels * cfg_.maxBlockFrames);
  }
  return ch0;
}

void ClipPlayer::endBlock() noexcept {  // RT-safe
  Op op;
  op.kind = OpKind::End;
  op.img = img_;
  record(op);
}

// The slot's channels and activity of the block (written only when they change: other slots' tasks share the lines).
void ClipPlayer::slotEnd(uint32_t slot) noexcept {  // RT-safe
  const SlotState& ss = slots_[slot];
  const uint8_t on = ss.touched != 0 ? 1u : 0u;
  if (active_[slot] == on && (on != 0 || ss.touchedPrev == 0)) return;
  active_[slot] = on;
  const size_t b = static_cast<size_t>(slot) * kClipChannels;
  const float* ch0 = out_.data() + b * cfg_.maxBlockFrames;
  for (uint32_t c = 0; c < kClipChannels; ++c)
    ptrs_[b + c] = on != 0 ? ch0 + static_cast<size_t>(c) * cfg_.maxBlockFrames : zeros_.data();
}

int64_t ClipPlayer::framesAhead(uint32_t slot) const noexcept {  // RT-safe
  int64_t least = kNeverDry;
  if (slot >= cfg_.slots || cfg_.streams == nullptr) return least;
  for (uint32_t i = slots_[slot].head; i != kNone; i = voices_[i].nextLive) {
    const Voice& v = voices_[i];
    if (v.state == State::Releasing || v.clip == nullptr || v.img == nullptr) continue;
    const media::SampleView& view = v.img->sample(v.clip->sample).view();
    if (!view.streamed()) continue;
    const media::StreamId id = v.reader.cursor.stream();
    // (The law of a straight read: the clip's, or the voice's own.)
    const SampleTime at0 = v.plain ? v.straight.at : v.clip->bodyStart;
    const int64_t pos0 = v.plain ? v.straight.pos : v.clip->anchor, step = v.plain ? v.straight.step : v.clip->step;
    const bool plain = (v.plain || v.clip->warp == dsp::AudioWarp::Off) && step > 0;
    int64_t have = 0;
    if (v.reader.cursor.streaming()) {
      have = cfg_.streams->buffered(id);
      if (have >= cfg_.streams->remaining(id)) continue;  // the rest of the file is there
    } else if (!plain) {
      continue;
    }
    if (plain) {
      const int64_t at = lawAt(pos0, v.vs - at0, step) >> 32;
      if (at >= view.frames) continue;
      have += std::max<int64_t>(0, view.residentFrames - at);
      have = static_cast<int64_t>(static_cast<double>(have) * 4294967296.0 / static_cast<double>(step));
    }
    if (v.vs + have >= v.clip->playEnd) continue;
    least = std::min(least, have);
  }
  return least;
}

// ---- voices -----------------------------------------------------------------------------------------------------

void ClipPlayer::link(uint32_t slot, uint32_t idx) noexcept {  // RT-safe
  SlotState& ss = slots_[slot];
  Voice& v = voices_[idx];
  v.prevLive = ss.tail;
  v.nextLive = kNone;
  if (ss.tail != kNone) voices_[ss.tail].nextLive = idx;
  else ss.head = idx;
  ss.tail = idx;
}

void ClipPlayer::unlink(uint32_t idx) noexcept {  // RT-safe
  Voice& v = voices_[idx];
  SlotState& ss = slots_[v.slot];
  if (v.prevLive != kNone) voices_[v.prevLive].nextLive = v.nextLive;
  else ss.head = v.nextLive;
  if (v.nextLive != kNone) voices_[v.nextLive].prevLive = v.prevLive;
  else ss.tail = v.prevLive;
  v.prevLive = v.nextLive = kNone;
}

bool ClipPlayer::hasVoice(uint32_t slot, const AudioSequenceImage::Clip* c) const noexcept {  // RT-safe
  for (uint32_t i = slots_[slot].head; i != kNone; i = voices_[i].nextLive) {
    const Voice& v = voices_[i];
    if (v.clip == c && v.state != State::Releasing && !v.cue) return true;
  }
  return false;
}

uint32_t ClipPlayer::startVoice(uint32_t slot, const AudioSequenceImage::Clip& c, SampleTime s0) noexcept {  // RT-safe
  SlotState& ss = slots_[slot];
  Work& w = *ss.work;
  const uint32_t idx = freeVoices_.pop();
  if (idx == kNone) {
    ++w.st.voicesRefused;
    return kNone;
  }
  const AudioSequenceImage* img = ss.img;
  Voice& v = voices_[idx];
  v.img = img;
  v.clip = &c;
  v.slot = slot;
  v.inPos = v.inLen = 0;
  v.relPos = v.relLen = 0;
  v.rampPos = v.rampLen = 0;
  v.gainFrom = c.gain;
  v.lastWrap = INT64_MIN;
  v.nextWrap = INT64_MAX;
  v.reader.buf = kNone;
  v.reader.started = false;
  v.reader.aheadValid = false;
  v.reader.pass = INT64_MIN;
  v.reader2.buf = kNone;
  v.reader2.started = false;
  v.reader2.aheadValid = false;
  v.reader2.pass = INT64_MIN;
  v.grains = {};
  v.stretch = dsp::StretchPool::kNone;
  v.takeover = v.replaces = kNone;
  v.soundFrom = 0;
  v.cx = {};
  v.cue = false;
  v.countsPrev = false;
  v.plain = c.plain;
  if (c.plain) {
    v.straight = {c.bodyStart, c.anchor, c.step, c.whole, 0, c.natural};
  } else if (dsp::warpComplex(c.warp)) {  // T6.5: a stretcher, or Tones when none is free (T6.5b: a mono one for a mono source)
    if (stretch_ != nullptr) v.stretch = stretch_->claim(c.seed, img->sample(c.sample).view().channels == 1 ? 1u : 2u);
    if (v.stretch != dsp::StretchPool::kNone) {
      ++w.st.stretchClaims;
      if (stretch_->channels(v.stretch) == 1) ++w.st.stretchMonoClaims;
      // T6.5b: its priming schedule starts at its look-ahead (or now, when that has passed: Play, a locate).
      v.primeFrom = std::max(s0, c.playStart - lookahead_);
      v.primeBase = complexFirstFrame(c);
    } else {
      ++w.st.stretchFallbacks;
      fallbacksShared_.fetch_add(1, std::memory_order_relaxed);
    }
  }
  if (c.playStart >= s0) {
    v.state = State::Pending;
    v.vs = c.playStart;
  } else if (v.stretch != dsp::StretchPool::kNone) {  // T6.5b: inside the clip: pending until primed (gateComplex)
    v.state = State::Pending;
    v.vs = s0;
    v.inLen = declick_;
  } else {  // the playhead is inside the clip (a locate, a wrap, a swap): start here with a fade in
    v.state = State::Playing;
    v.vs = s0;
    v.inLen = declick_;
  }
  // A streamed sample's voice claims its stream now (up to the look-ahead early), without reading yet.
  const ClipSample& cs = img->sample(c.sample);
  if (cs.pooled != nullptr && cfg_.streams != nullptr && cs.view().streamed()) {
    std::optional<StreamStart> st;
    if (dsp::warpComplex(c.warp) && !c.plain) {  // where this voice reads first: its stretcher's priming, or the Tones fallback's grains
      bool fwd = true;
      st = StreamStart{stretchStreamFrame(*img, c, v.vs, &fwd, v.stretch != dsp::StretchPool::kNone),
                       fwd ? media::Direction::Forward : media::Direction::Reverse};
    } else {
      st = streamStart(*img, c, v.vs, cfg_.maxBlockFrames);
    }
    if (st) {
      if (const uint32_t buf = freeBuffers_.pop(); buf != kNone) {
        Reader& r = v.reader;
        r.buf = buf;
        r.cursor.start(*cfg_.streams, *cs.pooled, st->frame, st->dir);
        r.dir = st->dir;
        r.lo = r.hi = st->frame;
        r.off = st->dir == media::Direction::Forward ? 0u : cfg_.historyFrames;
        r.started = true;
        if (c.warp == dsp::AudioWarp::Beats) r.pass = passAt(*img, c, v.vs).T;  // the slice the claim is for
      }
    }
  }
  link(slot, idx);
  liveCount_.fetch_add(1, std::memory_order_relaxed);
  ++w.st.voicesStarted;
  return idx;
}

void ClipPlayer::endVoice(uint32_t idx) noexcept {  // RT-safe
  Voice& v = voices_[idx];
  for (Reader* r : {&v.reader, &v.reader2}) {
    stopReader(*r);
    if (r->buf != kNone) freeBuffers_.push(r->buf);
    r->buf = kNone;
    r->started = false;
    r->pass = INT64_MIN;
  }
  if (v.stretch != dsp::StretchPool::kNone) {
    stretch_->release(v.stretch);
    v.stretch = dsp::StretchPool::kNone;
  }
  unlinkTakeover(v);
  if (v.countsPrev) {  // it read the previous image
    v.countsPrev = false;
    prevUsers_.fetch_sub(1, std::memory_order_relaxed);
  }
  ++W(v).st.voicesEnded;
  v.img = nullptr;
  v.clip = nullptr;
  unlink(idx);
  liveCount_.fetch_sub(1, std::memory_order_relaxed);
  freeVoices_.push(idx);
}

void ClipPlayer::countPrev(Voice& v) noexcept {  // RT-safe
  if (v.countsPrev) return;
  v.countsPrev = true;
  prevUsers_.fetch_add(1, std::memory_order_relaxed);
}

bool ClipPlayer::canStretch(const ClipSample& cs) const noexcept {  // RT-safe
  return stretch_ != nullptr && !freeVoices_.empty() && stretch_->canClaim(cs.view().channels == 1 ? 1u : 2u) &&
         !(cs.pooled != nullptr && cfg_.streams != nullptr && cs.view().streamed() && freeBuffers_.empty());
}

// T6.x-fix-warp (H2). A Complex voice playing as Tones (no stretcher was free at its start): when one is free now,
// a second voice of the clip starts here like a locate's start (pending, primed on its schedule, late, faded in) and
// takes over (takeoverAt). Streamed samples also need a free history buffer for it.
// Also a plain voice whose clip stretches after a tempo change: it may not run on at the file's speed, so without a free
// stretcher the new voice plays as Tones.
void ClipPlayer::retryStretch(Voice& v, SampleTime s0) noexcept {  // RT-safe
  const AudioSequenceImage* img = slots_[v.slot].img;
  if (v.img != img || v.clip->sample == AudioSequenceImage::kNoSample || freeVoices_.empty() ||
      (!v.plain && !canStretch(img->sample(v.clip->sample))))
    return;
  const auto self = static_cast<uint32_t>(&v - voices_.data());
  const uint32_t r = startVoice(v.slot, *v.clip, s0);
  if (r == kNone) return;
  if (voices_[r].stretch == dsp::StretchPool::kNone && !v.plain) {  // (another slot took it since canClaim): retry next block
    endVoice(r);
    return;
  }
  voices_[r].replaces = self;
  v.takeover = r;
}

// AC.fix: a playing Complex voice whose clip `match` (in the new image) reads another law plays on until a voice of
// `match` started here (pending, primed on its schedule) sounds, as a fallen-back voice's takeover does. Only with a
// stretcher free for it, and the clip still under the playhead; false: the caller fades the voice out. A clip that now
// plays plainly needs none: its voice starts at once, or, streamed, when the disk thread has had time for its claim.
bool ClipPlayer::handOver(Voice& v, const AudioSequenceImage::Clip* match, SampleTime s) noexcept {  // RT-safe
  if (v.takeover != kNone) endVoice(v.takeover);  // (from a tempo change; primed for a law this swap replaced)
  if (match == nullptr || (v.stretch == dsp::StretchPool::kNone && !v.plain) || !dsp::warpComplex(match->warp) ||
      match->sample == AudioSequenceImage::kNoSample || match->playStart > s || match->playEnd <= s || freeVoices_.empty())
    return false;
  const ClipSample& cs = slots_[v.slot].img->sample(match->sample);
  const SampleTime at = match->plain && cs.view().streamed() ? s + std::min(lookahead_, kStreamClaim) : s;
  if (match->plain ? match->playEnd <= at : !canStretch(cs)) return false;
  const auto self = static_cast<uint32_t>(&v - voices_.data());
  const uint32_t r = startVoice(v.slot, *match, at);
  if (r == kNone) return false;
  if (match->plain) {
    voices_[r].state = State::Pending;
  } else if (voices_[r].stretch == dsp::StretchPool::kNone) {  // (another slot took it since canClaim)
    endVoice(r);
    return false;
  }
  voices_[r].replaces = self;
  v.takeover = r;
  return true;
}

// The song sample the voice's replacement starts sounding at, if before s1 (it gates the replacement's start first,
// as its own turn in play() would: idempotent); INT64_MAX otherwise.
SampleTime ClipPlayer::takeoverAt(Voice& v, SampleTime s1) noexcept {  // RT-safe
  Voice& r = voices_[v.takeover];
  if (r.state == State::Playing) return r.soundFrom;
  if (r.state != State::Pending) return INT64_MAX;
  if (r.vs < s1 && r.stretch != dsp::StretchPool::kNone) gateComplex(r, r.img->sample(r.clip->sample).view());
  return r.vs < s1 ? r.vs : INT64_MAX;
}

void ClipPlayer::unlinkTakeover(Voice& v) noexcept {  // RT-safe
  if (v.takeover != kNone) voices_[v.takeover].replaces = kNone;
  if (v.replaces != kNone) voices_[v.replaces].takeover = kNone;
  v.takeover = v.replaces = kNone;
}

void ClipPlayer::releaseVoice(Voice& v) noexcept {  // RT-safe
  v.state = State::Releasing;
  v.relPos = 0;
  v.relLen = declick_;
}

// ---- the steps (recorded or applied at once), each on one slot ------------------------------------------------------

void ClipPlayer::releaseAll(uint32_t frame) noexcept {  // RT-safe
  Op op;
  op.kind = OpKind::Release;
  op.frame = frame;
  op.img = img_;
  record(op);
}

void ClipPlayer::slotReleaseAll(uint32_t slot) noexcept {  // RT-safe
  for (uint32_t i = slots_[slot].head; i != kNone;) {
    Voice& v = voices_[i];
    const uint32_t nx = v.nextLive;
    if (v.cue) {  // T6.5b: a cue waits for its seek (a loop wrap releases, then seeks to the cue)
      i = nx;
      continue;
    }
    if (v.state == State::Pending || (v.state == State::Playing && declick_ == 0)) {
      endVoice(i);
      i = nx;
      continue;
    }
    if (v.state == State::Playing) releaseVoice(v);
    i = nx;
  }
}

void ClipPlayer::seekCursors(uint32_t slot, SampleTime s) noexcept {  // RT-safe
  SlotState& ss = slots_[slot];
  ss.nextStart = INT64_MIN;
  const AudioSequenceImage* img = ss.img;
  if (img == nullptr || slot >= std::min(img->numSlots(), cfg_.slots)) return;
  const std::span<const AudioSequenceImage::Clip> cl = img->clips(slot);
  auto it = std::upper_bound(cl.begin(), cl.end(), s,
                             [](SampleTime v, const AudioSequenceImage::Clip& c) noexcept { return v < c.playStart; });
  auto i = static_cast<uint32_t>(it - cl.begin());
  while (i > 0 && cl[i - 1].playEnd > s) --i;  // clips under s (a crossfade: two)
  ss.cursor = i;
}

void ClipPlayer::seek(SampleTime s) noexcept {  // RT-safe
  Op op;
  op.kind = OpKind::Seek;
  op.s = s;
  op.img = img_;
  op.a = cueAt_ != INT64_MIN;  // T6.5b
  op.b = s == cueAt_;
  if (op.a) {
    cueAt_ = INT64_MIN;
    cueScanned_ = false;
  }
  record(op);
}

void ClipPlayer::slotSeek(uint32_t slot, const Op& op) noexcept {  // RT-safe
  SlotState& ss = slots_[slot];
  if (op.a) {
    if (op.b) {
      // The cue replaces any other voice of its clip that still waits or plays (one made before the cue was primed).
      for (uint32_t i = ss.head; i != kNone;) {
        const Voice& v = voices_[i];
        const uint32_t nx = v.nextLive;
        bool dup = false;
        if (!v.cue && v.state != State::Releasing)
          for (uint32_t q = ss.head; q != kNone && !dup; q = voices_[q].nextLive) dup = voices_[q].cue && voices_[q].clip == v.clip;
        if (dup) endVoice(i);
        i = nx;
      }
      for (uint32_t i = ss.head; i != kNone; i = voices_[i].nextLive) {
        Voice& v = voices_[i];
        if (!v.cue) continue;
        v.cue = false;
        v.primeFrom = op.s;
        v.primeBase = v.cx.primed() ? v.cx.vHi : complexFirstFrame(*v.clip);
        ++ss.work->st.stretchCuesAdopted;
      }
    } else {
      endCues(slot);
    }
  }
  seekCursors(slot, op.s);
}

void ClipPlayer::endCues(uint32_t slot) noexcept {  // RT-safe
  for (uint32_t i = slots_[slot].head; i != kNone;) {
    const uint32_t nx = voices_[i].nextLive;
    if (voices_[i].cue) endVoice(i);
    i = nx;
  }
}

void ClipPlayer::cue(SampleTime at, uint32_t frames, bool streams) noexcept {  // RT-safe
  if (img_ == nullptr || (stretch_ == nullptr && !streams)) return;
  Op op;
  op.kind = OpKind::Cue;
  op.s = at;
  op.len = frames;
  op.img = img_;
  op.streams = streams && cfg_.streams != nullptr;
  op.a = at != cueAt_;  // a new position: the old cue's voices end
  if (op.a) {
    cueAt_ = at;
    cueScanned_ = false;
    cueFrames_ = 0;
  }
  op.b = !cueScanned_;  // once per position (and after a swap): the clips a playback from `at` starts soon
  cueScanned_ = true;
  op.cueFrames = cueFrames_;
  cueFrames_ += frames;
  record(op);
}

void ClipPlayer::slotCue(uint32_t slot, const Op& op) noexcept {  // RT-safe
  SlotState& ss = slots_[slot];
  const SampleTime at = op.s;
  if (op.a) endCues(slot);
  if (op.b && ss.img != nullptr && slot < std::min(ss.img->numSlots(), cfg_.slots)) {
    const std::span<const AudioSequenceImage::Clip> cl = ss.img->clips(slot);
    auto it = std::upper_bound(cl.begin(), cl.end(), at,
                               [](SampleTime v, const AudioSequenceImage::Clip& c) noexcept { return v < c.playStart; });
    auto i = static_cast<size_t>(it - cl.begin());
    while (i > 0 && cl[i - 1].playEnd > at) --i;
    for (; i < cl.size() && cl[i].playStart < at + lookahead_; ++i) {
      const AudioSequenceImage::Clip& c = cl[i];
      if (c.sample == AudioSequenceImage::kNoSample || c.playEnd <= at) continue;
      const bool complex = dsp::warpComplex(c.warp) && !c.plain && stretch_ != nullptr;
      const ClipSample& cs = ss.img->sample(c.sample);
      if (!complex && !(op.streams && cs.pooled != nullptr && cs.view().streamed() && !freeBuffers_.empty())) continue;
      bool cued = false;
      for (uint32_t q = ss.head; q != kNone && !cued; q = voices_[q].nextLive) cued = voices_[q].cue && voices_[q].clip == &c;
      if (cued || freeVoices_.empty()) continue;
      if (complex && !stretch_->canClaim(cs.view().channels == 1 ? 1u : 2u)) continue;
      const uint32_t idx = startVoice(slot, c, at);
      if (idx == kNone) continue;
      voices_[idx].cue = true;
      voices_[idx].state = State::Pending;  // (until the seek: an image swap drops or keeps it as one that waits)
      ++ss.work->st.stretchCues;
    }
  }
  ss.cueFrames = op.cueFrames;
  for (uint32_t i = ss.head; i != kNone; i = voices_[i].nextLive) {
    Voice& v = voices_[i];
    if (v.cue && v.stretch != dsp::StretchPool::kNone) advanceComplex(v, v.img->sample(v.clip->sample).view(), at, op.len);
  }
}

void ClipPlayer::setImage(const AudioSequenceImage* next, SampleTime s, bool /*playing*/, const Move* move) noexcept {  // RT-safe
  Op op;
  op.kind = OpKind::Image;
  if (move != nullptr) {
    op.a = true;
    op.from = move->from;
    op.b = cueAt_ != INT64_MIN && move->cueTo != INT64_MIN;
    if (op.b) op.cueBy = move->cueTo - cueAt_;
    cueAt_ = op.b ? move->cueTo : INT64_MIN;
  }
  op.s = s;
  op.img = next;
  op.prev = img_;
  prev_ = img_;
  img_ = next;
  ++stats_.swaps;
  cueScanned_ = false;  // T6.5b: a cue looks for the new image's clips
  if (deferred_) swapPending_ = op.prev != next;  // (its voices are counted when the slots replay it)
  record(op);
}

namespace {
const AudioSequenceImage::Clip* clipOf(const AudioSequenceImage* img, uint32_t slot, uint32_t id) noexcept {  // RT-safe
  if (img != nullptr && slot < img->numSlots())
    for (const AudioSequenceImage::Clip& c : img->clips(slot))
      if (c.id == id) return &c;
  return nullptr;
}
}  // namespace

// The voice goes on as a voice of `match` (in the new image): the gain ramps, the stretcher takes the formants.
void ClipPlayer::adopt(Voice& v, const AudioSequenceImage::Clip& match, const AudioSequenceImage* next) noexcept {  // RT-safe
  if (match.gain != v.clip->gain) {
    v.gainFrom = v.rampLen != 0 ? v.gainFrom + (v.clip->gain - v.gainFrom) *
                                                   std::min(1.0f, static_cast<float>(v.rampPos) / static_cast<float>(v.rampLen))
                                : v.clip->gain;
    v.rampPos = 0;
    v.rampLen = std::max(declick_, 1u);
  }
  if (v.stretch != dsp::StretchPool::kNone &&
      (match.formantFactor != v.clip->formantFactor || match.formantBase != v.clip->formantBase))
    stretch_->setParams(v.stretch, dsp::StretchParams{1.0, match.formantFactor, false, match.formantBase});
  v.clip = &match;
  v.img = next;
}

// A Move (op.from: the playhead before): a Complex voice whose clip has the same content on the new map goes on where it
// is, clock and all. False: it cannot (the caller ends or fades it).
bool ClipPlayer::follow(Voice& v, const AudioSequenceImage::Clip* match, const Op& op) noexcept {  // RT-safe
  const bool stretched = v.stretch != dsp::StretchPool::kNone;
  if (match == nullptr || !(stretched || v.plain) || !dsp::warpComplex(match->warp) || !sameContent(*v.img, *v.clip, *op.img, *match))
    return false;
  if (v.state == State::Playing && (match->playStart > op.s || match->playEnd <= op.s)) return false;
  if (v.plain) {
    // It runs on at the file's speed; a clip that stretches now gets a stretched voice soon (slotPlay).
    if (v.state != State::Playing) return false;
    v.straight.at += op.s - op.from;
    v.straight.since = v.clip->plain ? op.s : v.straight.since + (op.s - op.from);
  } else {
    if (match->pitchStep != v.clip->pitchStep || match->seed != v.clip->seed || (v.cue && !op.b)) return false;
    // How far its first or next output sample goes: with the clip's start, the cue position or the playhead.
    const bool atStart = v.state == State::Pending && v.vs == v.clip->playStart;
    const SampleTime by = atStart ? match->playStart - v.vs : v.cue ? op.cueBy : op.s - op.from;
    v.vs += by;
    v.tA += by;
    v.soundFrom += by;
    if (!atStart) {
      v.primeFrom += by;
    } else if (v.cx.primed()) {  // the time left has changed: its schedule goes on from here
      v.primeFrom = op.s;
      v.primeBase = v.cx.vHi;
    } else {
      v.primeFrom = std::max(op.s, match->playStart - lookahead_);
    }
  }
  adopt(v, *match, op.img);
  return true;
}

// The new image came with a new tempo map: the Complex voices follow, the others end as for a locate. After a jump (one
// step that slows down by more than kTempoJump) no input is due until the song has caught up with what was computed
// ahead: the vocoder would hold still, up to 20 dB quieter for ≈ 60 ms, an output latency later. A second voice of the
// clip primes meanwhile and takes over before that is heard. (A jump upwards skips input: its level holds.)
void ClipPlayer::slotMove(uint32_t slot, const Op& op) noexcept {  // RT-safe
  const auto speed = [](const Voice& v, SampleTime s) noexcept {
    return std::abs(v.clip->law.unfoldedFrameAt(v.img->contentAt(*v.clip, s + dsp::kComplexChunk)) -
                    v.clip->law.unfoldedFrameAt(v.img->contentAt(*v.clip, s)));
  };
  for (uint32_t i = slots_[slot].head; i != kNone;) {
    Voice& v = voices_[i];
    if (v.img == op.img) {  // a voice this step started
      i = v.nextLive;
      continue;
    }
    const bool sounds = v.state == State::Playing && v.stretch != dsp::StretchPool::kNone && v.takeover == kNone;
    const double was = sounds ? speed(v, op.from) : 0.0;
    if (v.state == State::Releasing) {
      if (v.img == op.prev) countPrev(v);
    } else if (follow(v, clipOf(op.img, slot, v.clip->id), op)) {
      ++slots_[slot].work->st.kept;
      if (sounds && speed(v, op.s) * kTempoJump < was)
        (void)handOver(v, v.clip, op.s);
    } else {
      if (v.takeover != kNone) endVoice(v.takeover);
      if (v.state == State::Pending || declick_ == 0) {
        const uint32_t nx = v.nextLive;
        endVoice(i);
        i = nx;
        continue;
      }
      releaseVoice(v);
      countPrev(v);
    }
    i = v.nextLive;
  }
  seekCursors(slot, op.s);
}

void ClipPlayer::slotSetImage(uint32_t slot, const Op& op) noexcept {  // RT-safe
  if (op.a) {
    slotMove(slot, op);
    return;
  }
  const AudioSequenceImage* prev = op.prev;
  const AudioSequenceImage* next = op.img;
  const SampleTime s = op.s;
  Work& w = *slots_[slot].work;
  for (uint32_t i = slots_[slot].head; i != kNone;) {
    Voice& v = voices_[i];
    if (v.state == State::Releasing) {
      if (v.img == prev && prev != next) countPrev(v);
      i = v.nextLive;
      continue;
    }
    if (v.replaces != kNone && v.img == next && prev != next) {  // a handover's new voice, started by this swap
      i = v.nextLive;
      continue;
    }
    const AudioSequenceImage::Clip* match = clipOf(next, slot, v.clip->id);
    const SampleTime at = v.state == State::Pending ? v.vs : s;
    if (match != nullptr && v.img != nullptr && sameLaw(*v.img, *v.clip, *next, *match, at)) {
      // The start may have moved with the law (a trim); a start inside the clip (T6.5b) stays.
      if (v.state == State::Pending) v.vs = v.vs == v.clip->playStart ? match->playStart : std::max(v.vs, match->playStart);
      adopt(v, *match, next);
      ++w.st.kept;
      i = v.nextLive;
      continue;
    }
    if (v.state == State::Pending || declick_ == 0) {
      const uint32_t nx = v.nextLive;
      endVoice(i);
      i = nx;
      continue;
    }
    if (handOver(v, match, s)) {
      if (prev != next) countPrev(v);
      ++w.st.handovers;
      i = v.nextLive;
      continue;
    }
    releaseVoice(v);
    ++w.st.faded;
    if (prev != next) countPrev(v);
    i = v.nextLive;
  }
  seekCursors(slot, s);
}

void ClipPlayer::startDue(uint32_t slot, SampleTime s0, SampleTime s1) noexcept {  // RT-safe
  SlotState& ss = slots_[slot];
  ++ss.work->st.scans;
  const AudioSequenceImage& img = *ss.img;
  if (slot >= std::min(img.numSlots(), cfg_.slots)) {
    ss.nextStart = INT64_MAX;
    return;
  }
  const std::span<const AudioSequenceImage::Clip> cl = img.clips(slot);
  uint32_t i = ss.cursor;
  while (i < cl.size() && cl[i].playStart < s1 + lookahead_) {
    const AudioSequenceImage::Clip& c = cl[i];
    if (c.sample != AudioSequenceImage::kNoSample && c.playEnd > s0 && !hasVoice(slot, &c)) (void)startVoice(slot, c, s0);
    ++i;
  }
  ss.cursor = i;
  ss.nextStart = i < cl.size() ? cl[i].playStart : INT64_MAX;
}

void ClipPlayer::play(uint32_t frame, SampleTime s0, uint32_t len) noexcept {  // RT-safe
  Op op;
  op.kind = OpKind::Play;
  op.frame = frame;
  op.s = s0;
  op.len = len;
  op.img = img_;
  record(op);
}

void ClipPlayer::slotPlay(uint32_t slot, uint32_t frame, SampleTime s0, uint32_t len) noexcept {  // RT-safe
  const SampleTime s1 = s0 + len;
  SlotState& ss = slots_[slot];
  if (ss.img != nullptr && (ss.nextStart == INT64_MIN || s1 + lookahead_ > ss.nextStart)) startDue(slot, s0, s1);
  for (uint32_t i = ss.head; i != kNone;) {
    Voice& v = voices_[i];
    if (v.cue) {  // T6.5b: a cue sounds only once a seek adopts it
      i = v.nextLive;
      continue;
    }
    bool alive = true;
    if (v.state == State::Releasing) {
      alive = renderVoice(v, frame, len);
    } else {
      if (v.state == State::Playing) {
        v.vs = s0;  // in step with the song (a playing voice never lags)
      } else if (v.vs < s0) {  // a pending voice whose start a swap moved behind the playhead: start here, faded in
        v.vs = s0;
        v.inLen = declick_;
        v.inPos = 0;
      }
      // T6.5b: a Complex voice about to sound: primed far enough, or its start moves to where it will be.
      if (v.vs < s1 && v.state == State::Pending && v.stretch != dsp::StretchPool::kNone)
        gateComplex(v, v.img->sample(v.clip->sample).view());
      if (v.vs < s1) {
        const auto off = static_cast<uint32_t>(std::max<SampleTime>(v.vs - s0, 0));
        if (v.state == State::Pending) v.soundFrom = v.vs;
        v.state = State::Playing;
        // T6.x-fix-warp (H2): a Complex voice playing as Tones claims again; once its replacement sounds, it fades out
        // there (the replacement fades in: a crossfade of kTakeoverFade, both play the same clip, at any phase).
        // AC.fix: a handed-over voice (a swap changed its law) does the same with the voice of its new clip.
        SampleTime h = INT64_MAX;
        // A plain voice's replacement waits its clip's lead first, so that the seeks of many (≈ 0.4 ms each) spread.
        if (v.stretch == dsp::StretchPool::kNone && v.takeover == kNone && stretch_ != nullptr && dsp::warpComplex(v.clip->warp) && !v.clip->plain &&
            (!v.plain || s0 - v.straight.since >= dsp::complexLead(v.clip->seed, stretch_->latency())))
          retryStretch(v, s0);
        if (v.takeover != kNone) h = takeoverAt(v, s1);
        if (h < s1) {
          const auto cut = static_cast<uint32_t>(std::clamp<SampleTime>(h - v.vs, 0, len - off));
          const uint32_t by = v.takeover;
          alive = cut == 0 || renderVoice(v, frame + off, cut);
          unlinkTakeover(v);
          if (v.stretch == dsp::StretchPool::kNone && !v.plain) ++ss.work->st.stretchRetries;
          if (alive && declick_ != 0) {
            releaseVoice(v);
            if (voices_[by].clip == v.clip && voices_[by].inPos == 0) voices_[by].inLen = v.relLen = std::max(declick_, takeoverFade_);
            alive = renderVoice(v, frame + off + cut, len - off - cut);
          } else {
            alive = false;
          }
        } else {
          alive = renderVoice(v, frame + off, len - off);
        }
      } else if (v.stretch != dsp::StretchPool::kNone) {  // T6.5: a pending Complex voice primes in step with the song
        advanceComplex(v, v.img->sample(v.clip->sample).view(), s1, len);
      }
    }
    const uint32_t nx = v.nextLive;  // (after the voice's turn: a voice it started is after it)
    if (!alive) endVoice(i);
    i = nx;
  }
}

void ClipPlayer::idle(uint32_t frames) noexcept {  // RT-safe
  Op op;
  op.kind = OpKind::Idle;
  op.len = frames;
  op.img = img_;
  record(op);
}

void ClipPlayer::slotIdle(uint32_t slot, uint32_t frames) noexcept {  // RT-safe
  for (uint32_t i = slots_[slot].head; i != kNone;) {
    Voice& v = voices_[i];
    const uint32_t nx = v.nextLive;
    if (v.cue) {  // T6.5b: cues wait
      i = nx;
      continue;
    }
    const bool alive = v.state == State::Releasing && renderVoice(v, 0, frames);
    if (!alive) endVoice(i);
    i = nx;
  }
}

bool ClipPlayer::renderVoice(Voice& v, uint32_t frame, uint32_t len) noexcept {  // RT-safe
  const AudioSequenceImage::Clip& c = *v.clip;
  SampleTime n = std::min<SampleTime>(len, c.playEnd - v.vs);
  if (v.state == State::Releasing) n = std::min<SampleTime>(n, static_cast<SampleTime>(v.relLen) - v.relPos);
  if (n <= 0) return false;
  renderRun(v, frame, v.vs, static_cast<uint32_t>(n));
  v.vs += n;
  if (v.state == State::Releasing) {
    v.relPos += static_cast<uint32_t>(n);
    return v.relPos < v.relLen && v.vs < c.playEnd;
  }
  return v.vs < c.playEnd;
}

uint32_t ClipPlayer::pieces(Voice& v, SampleTime s, uint32_t n, Piece* out, SampleTime* nextWrap) noexcept {  // RT-safe
  const AudioSequenceImage::Clip& c = *v.clip;
  *nextWrap = INT64_MAX;
  if (c.warp == dsp::AudioWarp::Off) {
    out[0] = {0, n, lawAt(c.anchor, s - c.bodyStart, c.step), c.step};
    return 1;
  }
  int64_t pos[kMaxPieces], step[kMaxPieces];
  uint32_t at[kMaxPieces];
  bool wrap[kMaxPieces];
  const uint32_t k = repitchPieces(*v.img, c, s, n, static_cast<SampleTime>(declick_) + 1, pos, step, at, wrap, nextWrap);
  for (uint32_t i = 0; i < k; ++i) out[i] = {at[i], (i + 1 < k ? at[i + 1] : n) - at[i], pos[i], step[i], wrap[i]};
  return k;
}

void ClipPlayer::renderRun(Voice& v, uint32_t frame, SampleTime s, uint32_t n) noexcept {  // RT-safe
  const AudioSequenceImage::Clip& c = *v.clip;
  if (dsp::warpStretches(c.warp)) {
    if (v.plain) renderPlain(v, frame, s, n);
    else renderStretch(v, frame, s, n);
    return;
  }
  const media::SampleView& view = v.img->sample(c.sample).view();
  Piece pc[kMaxPieces];
  SampleTime wrapAfter = INT64_MAX;
  const uint32_t np = pieces(v, s, n, pc, &wrapAfter);
  const SampleTime D = declick_;
  bool anyWrap = false;
  for (uint32_t k = 0; k < np; ++k) anyWrap = anyWrap || pc[k].wrap;
  const bool wrapNear = c.looped && D > 0 &&
                        (anyWrap || (v.lastWrap != INT64_MIN && s - v.lastWrap <= D) ||
                         (wrapAfter != INT64_MAX && wrapAfter - (s + n) <= D));
  const bool flat = s >= c.flatStart && s + n <= c.flatEnd && v.inLen == 0 && v.state != State::Releasing &&
                    v.rampLen == 0 && !wrapNear;
  const float* env = nullptr;
  if (!flat) {
    float* e = W(v).env.data();
    SampleTime lastWrap = v.lastWrap;
    for (uint32_t k = 0; k < np; ++k) {
      if (pc[k].wrap) lastWrap = s + pc[k].at;
      SampleTime nextWrap = wrapAfter;
      for (uint32_t q = k + 1; q < np; ++q)
        if (pc[q].wrap) {
          nextWrap = s + pc[q].at;
          break;
        }
      ClipEnvelopeRun run;
      const bool stepped = run.begin(c, s + pc[k].at, pc[k].frames);
      for (uint32_t i = pc[k].at; i < pc[k].at + pc[k].frames; ++i) {
        const SampleTime t = s + i;
        float g = stepped ? run.next() : staticShape(c, t);
        g *= v.rampLen != 0 ? v.gainFrom + (c.gain - v.gainFrom) *
                                               std::min(1.0f, static_cast<float>(v.rampPos + i + 1) / static_cast<float>(v.rampLen))
                            : c.gain;
        if (v.inLen != 0) g *= std::min(1.0f, static_cast<float>(v.inPos + i) / static_cast<float>(v.inLen));
        if (v.state == State::Releasing)
          g *= static_cast<float>(v.relLen - v.relPos - i) / static_cast<float>(v.relLen);
        if (c.looped && D > 0) {
          const double before = nextWrap == INT64_MAX ? 1e30 : static_cast<double>(nextWrap - t);
          const double after = lastWrap == INT64_MIN ? 1e30 : static_cast<double>(t - lastWrap + 1);
          g *= static_cast<float>(std::min(1.0, std::min(before, after) / static_cast<double>(D + 1)));
        }
        e[i] = g;
      }
    }
    env = e;
  }
  for (uint32_t k = 0; k < np; ++k)
    if (pc[k].wrap) v.lastWrap = s + pc[k].at;
  v.nextWrap = wrapAfter;
  // Q151 item 7: a wrap within the look-ahead on a streamed sample: its next pass is claimed now.
  if (c.looped && wrapAfter != INT64_MAX && wrapAfter - (s + n) <= lookahead_ && view.streamed())
    claimAhead(v, view, pc[np - 1].step);
  if (v.inLen != 0) {
    v.inPos += n;
    if (v.inPos >= v.inLen) v.inLen = v.inPos = 0;
  }
  if (v.rampLen != 0) {
    v.rampPos += n;
    if (v.rampPos >= v.rampLen) v.rampLen = v.rampPos = 0;
  }
  if (view.channels == 0 || view.frames <= 0) return;
  float* ch0 = touch(v.slot);
  float* out[2] = {ch0 + frame, ch0 + cfg_.maxBlockFrames + frame};
  if (c.natural && c.step != kOne && c.step != -kOne && !view.streamed()) {
    // AQ.19: the sample's copy at the engine's rate holds what the resampler would give at these very places.
    if (const media::SampleView* at = v.img->sample(c.sample).atRate(cfg_.sampleRate); at != nullptr) {
      copyFrames(v, *at, wholeAt(c, s), c.reverse ? -1 : 1, n, out, env, c.gain);
      return;
    }
  }
  for (uint32_t k = 0; k < np; ++k) {
    float* o[2] = {out[0] + pc[k].at, out[1] + pc[k].at};
    read(v, v.reader, view, pc[k], o, env != nullptr ? env + pc[k].at : nullptr, c.gain, kSlack);
  }
}

// AQ.19: n frames of a sample's copy at the engine's rate from frame `at` on, one per output frame; its guard frames hold
// the filter's spill-over, beyond them it is silent.
void ClipPlayer::copyFrames(Voice& v, const media::SampleView& view, int64_t at, int32_t dir, uint32_t n, float* const* out,
                            const float* env, float gain) noexcept {  // RT-safe
  const int64_t lo = -int64_t{media::kSampleGuardFrames}, hi = view.frames + media::kSampleGuardFrames;  // readable: [lo, hi)
  const int64_t from = std::clamp<int64_t>(dir > 0 ? lo - at : at - hi + 1, 0, n);
  const int64_t to = std::clamp<int64_t>(dir > 0 ? hi - at : at - lo + 1, from, n);
  if (to <= from) return;
  const uint32_t ch = std::min<uint32_t>(view.channels, 2);
  const float* const in[2] = {view.data[0], view.data[ch - 1]};
  float* const o[2] = {out[0] + from, out[1] + from};
  dsp::gainCopy(in, ch, at + dir * from, dir, static_cast<uint32_t>(to - from), env != nullptr ? env + from : nullptr, gain, o);
  W(v).st.copyFrames += static_cast<uint64_t>(to - from);
}

void ClipPlayer::read(Voice& v, Reader& r, const media::SampleView& sampleView, const Piece& piece, float* const* out,
                      const float* env, float gain, int64_t keep) noexcept {  // RT-safe
  // Q151 item 1: faster than rate 2, a fully resident sample with decimated copies is read on the level L that brings
  // the rate to rate / 2^L ≤ 2 (media::SampleMips: frame m of level L is the sample at 2^L·m, so the 32.32 position and
  // step scale by 2^−L): the cost of a +12 st read at most.
  const media::SampleView* vp = &sampleView;
  Piece p = piece;
  if ((p.step > 2 * kOne || p.step < -2 * kOne) && !sampleView.streamed()) {
    const ClipSample& cs = v.img->sample(v.clip->sample);
    if (cs.pooled != nullptr)
      if (const media::SampleMips* m = cs.pooled->mips(); m != nullptr && m->level[0].channels == sampleView.channels) {
        const uint32_t L = dsp::mipLevelFor(static_cast<double>(p.step) / 4294967296.0, m->levels);
        vp = &m->level[L - 1];
        p.pos >>= L;  // arithmetic: positions may be negative (a reverse read near the start)
        p.step >>= L;
        W(v).st.mipFrames += p.frames;
      }
  }
  const media::SampleView& view = *vp;
  const bool copy = (p.step == kOne || p.step == -kOne) && (p.pos & 0xFFFFFFFF) == 0;
  const dsp::SincTable* tb = copy ? nullptr
                                  : &dsp::sincTableAtLeast(dsp::ResampleQuality::High,
                                                           dsp::sincStretchQ(static_cast<double>(p.step) / 4294967296.0));
  const uint32_t ch = std::min<uint32_t>(view.channels, 2);
  // T6.3: a stretch voice keeps `keep` frames behind its reads and may read a quarter of the history ahead (ensure).
  const int64_t hist = static_cast<int64_t>(cfg_.historyFrames);
  const int64_t cap = hist - 2 * kSlack - (keep > kSlack ? keep + hist / 4 : 0);
  // Frames one output frame of the run advances, and the filter's extra reach.
  const double rate = std::abs(static_cast<double>(p.step)) / 4294967296.0;
  const int64_t extra = copy ? 1 : static_cast<int64_t>(tb->taps) + 2;
  const auto chunk = static_cast<uint32_t>(std::max<double>(1.0, std::floor(static_cast<double>(cap - extra) / std::max(rate, 1e-9))));
  for (uint32_t done = 0; done < p.frames;) {
    const uint32_t n = std::min(p.frames - done, chunk);
    const int64_t pos = p.pos + static_cast<int64_t>(done) * p.step;
    int64_t first = 0, last = 0;
    if (copy) {
      const int64_t i0 = pos >> 32;
      first = p.step > 0 ? i0 : i0 - n + 1;
      last = first + n;
    } else {
      const dsp::SincReach rc = dsp::sincReach(*tb, pos, p.step, n);
      first = rc.first;
      last = rc.last;
    }
    float* o[2] = {out[0] + done, out[1] + done};
    const float* e = env != nullptr ? env + done : nullptr;
    done += n;
    if (last <= 0 || first >= view.frames) continue;  // entirely outside the file: silence
    if (copy) W(v).st.copyFrames += n;
    else W(v).st.sincFrames += n;
    const float* base[2] = {nullptr, nullptr};
    int64_t baseFrame = 0;
    if (!source(v, r, view, first, last, p.step > 0, keep, base, &baseFrame)) continue;
    if (copy) {
      dsp::gainCopy(base, ch, (pos >> 32) - baseFrame, p.step > 0 ? 1 : -1, n, e, gain, o);
    } else {
      dsp::sincResample(*tb, base, ch, pos - baseFrame * kOne, p.step, n, e, gain, o);
    }
  }
}

bool ClipPlayer::source(Voice& v, Reader& r, const media::SampleView& view, int64_t first, int64_t last, bool forward,
                        int64_t keep, const float** base, int64_t* baseFrame) noexcept {  // RT-safe
  const uint32_t ch = std::min<uint32_t>(view.channels, 2);
  base[0] = view.data[0];
  base[1] = view.data[ch == 2 ? 1 : 0];
  *baseFrame = 0;
  const int64_t G = media::kSampleGuardFrames;
  const int64_t limit = view.streamed() ? view.residentFrames : view.frames + G;
  if (first >= -G && last <= limit) return true;
  // (Below the file's first frame, but not past the resident head, a streamed sample is gathered too: a grain at the start of a
  // clip reaches below frame 0, where its reader was not claimed, and moving the reader there would claim its stream anew.)
  const ClipSample& cs = v.img->sample(v.clip->sample);
  if (view.streamed() && last > limit && cs.pooled != nullptr && cfg_.streams != nullptr)
    return ensure(v, r, view, first, last, forward, keep, base, baseFrame);
  // Gather what the file has into the scratch buffer, zeros around it.
  if (last - first > static_cast<int64_t>(cfg_.historyFrames)) return false;
  const int64_t avail = view.streamed() ? view.residentFrames : view.frames;
  const int64_t a = std::max<int64_t>(first, 0), b = std::min<int64_t>(last, avail);
  float* const scratch = W(v).scratch.data();
  for (uint32_t c = 0; c < ch; ++c) {
    float* dst = scratch + static_cast<size_t>(c) * cfg_.historyFrames;
    std::memset(dst, 0, sizeof(float) * static_cast<size_t>(last - first));
    if (b > a) std::memcpy(dst + (a - first), view.data[c] + a, sizeof(float) * static_cast<size_t>(b - a));
  }
  base[0] = scratch;
  base[1] = scratch + (ch == 2 ? cfg_.historyFrames : 0u);
  *baseFrame = first;
  return true;
}

bool ClipPlayer::ensure(Voice& v, Reader& r, const media::SampleView& view, int64_t first, int64_t last, bool forward,
                        int64_t keep, const float** base, int64_t* baseFrame) noexcept {  // RT-safe
  ClipPlayerStats& st = W(v).st;
  if (r.buf == kNone) {
    r.buf = freeBuffers_.pop();
    if (r.buf == kNone) {
      ++st.noHistory;
      return false;
    }
    r.started = false;
  }
  const media::PooledSample& sample = *v.img->sample(v.clip->sample).pooled;
  const uint32_t cap = cfg_.historyFrames;
  const uint32_t ch = std::min<uint32_t>(view.channels, 2);
  float* b[2] = {history_.data() + static_cast<size_t>(r.buf) * 2 * cap, history_.data() + (static_cast<size_t>(r.buf) * 2 + 1) * cap};
  auto serve = [&]() noexcept {
    base[0] = b[0] + r.off;
    base[1] = ch == 2 ? b[1] + r.off : b[0] + r.off;
    *baseFrame = r.lo;
    return true;
  };
  // T6.3: what the history holds is served in either direction (grains and slice loops read back and forth).
  if (r.started && first >= r.lo && last <= r.hi) return serve();
  const int64_t need = last - first;
  if (need > static_cast<int64_t>(cap)) return false;
  // A stretch voice (keep > kSlack) reads through forward gaps of up to a quarter of the history; what it keeps behind
  // shrinks when a request is large, so the window always fits.
  int64_t gap = keep > kSlack ? static_cast<int64_t>(cap) / 4 : 0;
  if (need + gap > static_cast<int64_t>(cap)) gap = 0;
  const int64_t keepN = std::clamp<int64_t>(std::min<int64_t>(keep, static_cast<int64_t>(cap) - need - gap), 0, keep);
  auto put = [&](const media::FrameSpan& sp, float* const* dst) noexcept {
    uint32_t w = 0;
    for (uint32_t i = 0; i < sp.pieces; ++i) {
      for (uint32_t c = 0; c < ch; ++c) std::memcpy(dst[c] + w, sp.piece[i].ch[c], sizeof(float) * sp.piece[i].frames);
      w += sp.piece[i].frames;
    }
    st.missingFrames += sp.missing;
  };
  // A jump (a loop wrap) that lands where the claimed next pass starts: adopt it (its frames are being fetched since
  // the claim), reading from its first frame (the few frames before `first` are read and kept).
  auto adopt = [&](media::Direction dir, bool lands) noexcept {
    if (!r.aheadValid || r.aheadDir != dir || !lands) return false;
    r.cursor.swap(r.ahead);
    r.ahead.stop();
    r.aheadValid = false;
    r.lo = r.hi = r.aheadFrame;
    ++st.loopAdopts;
    return true;
  };
  if (forward) {
    // AF.2: the head was read in place (source()), the reader still stands where it was claimed: its stream, which begins
    // at the head's end and has been filling since, goes on. (It was claimed anew here: a gap of a disk read, up to 60 ms,
    // where the head of every streamed file ended.) The frames kept behind `first` come along from the head: the next grain's
    // search and a slice's loop start below it.
    const auto throughHead = [&]() noexcept {
      if (r.hi > view.residentFrames) return false;
      const int64_t to = first - keepN;
      if (to <= r.hi) return true;  // near: read on from where it stands
      if (!r.cursor.skipInHead(to)) return false;
      r.off = 0;
      r.lo = r.hi = to;
      return true;
    };
    if (!r.started || r.dir != media::Direction::Forward || first < r.lo || (first > r.hi + gap && !throughHead())) {
      const bool landed =
          adopt(media::Direction::Forward, first >= r.aheadFrame && (first - r.aheadFrame <= cap / 2 || first <= view.residentFrames));
      // (its first frames were read in the head; what is read on the way to `last` must fit in the history)
      if (!landed || (!throughHead() && last - r.hi > static_cast<int64_t>(cap))) {
        if (r.started) ++st.streamRestarts;
        r.cursor.start(*cfg_.streams, sample, first, media::Direction::Forward);
        r.lo = r.hi = first;
      }
      r.dir = media::Direction::Forward;
      r.off = 0;
      r.started = true;
    }
    const int64_t keepFrom = std::clamp(first - keepN, r.lo, r.hi);
    if (static_cast<int64_t>(r.off) + (r.hi - r.lo) + std::max<int64_t>(last - r.hi, 0) > cap) {
      const int64_t count = r.hi - keepFrom;
      for (uint32_t c = 0; c < ch; ++c)
        std::memmove(b[c], b[c] + r.off + (keepFrom - r.lo), sizeof(float) * static_cast<size_t>(count));
      r.off = 0;
      r.lo = keepFrom;
    }
    while (r.hi < last) {
      const auto k = static_cast<uint32_t>(std::min<int64_t>(last - r.hi, media::kMaxSpanFrames));
      if (fill_ != nullptr && r.cursor.streaming()) {
        const int64_t needF = r.hi + k - std::max(r.hi, view.residentFrames);
        if (needF > 0) offlineFill(fill_, fillUser_, r.cursor.stream(), needF);
      }
      float* dst[2] = {b[0] + r.off + (r.hi - r.lo), b[1] + r.off + (r.hi - r.lo)};
      put(r.cursor.next(k), dst);
      r.hi += k;
    }
  } else {
    if (!r.started || r.dir != media::Direction::Reverse || last > r.hi || last < r.lo - gap) {
      if (!adopt(media::Direction::Reverse, last <= r.aheadFrame && r.aheadFrame - last <= cap / 2)) {
        if (r.started) ++st.streamRestarts;
        r.cursor.start(*cfg_.streams, sample, last, media::Direction::Reverse);
        r.lo = r.hi = last;
      }
      r.dir = media::Direction::Reverse;
      r.off = cap;
      r.started = true;
    }
    const int64_t keepTo = std::clamp(last + keepN, r.lo, r.hi);
    if (static_cast<int64_t>(r.off) < std::max<int64_t>(r.lo - first, 0)) {
      const int64_t count = keepTo - r.lo;
      for (uint32_t c = 0; c < ch; ++c)
        std::memmove(b[c] + cap - count, b[c] + r.off, sizeof(float) * static_cast<size_t>(count));
      r.off = static_cast<uint32_t>(cap - count);
      r.hi = keepTo;
    }
    while (r.lo > first) {
      const auto k = static_cast<uint32_t>(std::min<int64_t>(r.lo - first, media::kMaxSpanFrames));
      if (fill_ != nullptr && r.cursor.streaming() && r.lo > view.residentFrames) {
        const int64_t needF = r.lo - std::max(r.lo - k, view.residentFrames);
        if (needF > 0) offlineFill(fill_, fillUser_, r.cursor.stream(), needF);
      }
      float* dst[2] = {b[0] + r.off - k, b[1] + r.off - k};
      put(r.cursor.next(k), dst);
      r.off -= k;
      r.lo -= k;
    }
  }
  return serve();
}

// Q151 item 7: the next pass of a looped RePitch voice whose wrap is near (renderRun: within the look-ahead). After a
// forward wrap the content reads from just past the loop start, after a reverse one from just below the loop end;
// the cursor starts a little outside the filter's reach there (2 kSlack frames: the per-block rate rounding), so the
// jump lands inside what it fetched. One claim at a time (the predicted wrap sample moves by a frame or so from block to
// block with the re-anchored rate: re-claiming per block would restart the fetch every time).
void ClipPlayer::claimAhead(Voice& v, const media::SampleView& view, int64_t step) noexcept {  // RT-safe
  Reader& r = v.reader;
  if (r.aheadValid || cfg_.streams == nullptr || step == 0) return;
  const ClipSample& cs = v.img->sample(v.clip->sample);
  if (cs.pooled == nullptr) return;
  const AudioSequenceImage::Clip& c = *v.clip;
  const dsp::SincTable& tb =
      dsp::sincTableAtLeast(dsp::ResampleQuality::High, dsp::sincStretchQ(static_cast<double>(step) / 4294967296.0));
  const bool fwd = step > 0;
  int64_t frame = 0;
  if (fwd) {
    frame = static_cast<int64_t>(std::floor(c.law.frameAt(static_cast<double>(c.loop.start)))) -
            static_cast<int64_t>(tb.center) - 2 * kSlack;
  } else {
    frame = static_cast<int64_t>(std::floor(c.law.frameAt(static_cast<double>(c.loop.end)))) -
            static_cast<int64_t>(tb.center) + 1 + static_cast<int64_t>(tb.taps) + 2 * kSlack;
  }
  frame = std::clamp<int64_t>(frame, 0, view.frames);
  const media::Direction dir = fwd ? media::Direction::Forward : media::Direction::Reverse;
  r.ahead.start(*cfg_.streams, *cs.pooled, frame, dir);
  r.aheadFrame = frame;
  r.aheadDir = dir;
  r.aheadValid = true;
  ++W(v).st.loopClaims;
}

std::optional<ClipPlayer::StreamStart> ClipPlayer::streamStart(const AudioSequenceImage& img,
                                                              const AudioSequenceImage::Clip& c, SampleTime s,
                                                              uint32_t blockFrames) noexcept {  // RT-safe
  if (c.sample == AudioSequenceImage::kNoSample || s >= c.playEnd) return std::nullopt;
  const SampleTime vs = std::max(s, c.playStart);
  if (dsp::warpStretches(c.warp) && !c.plain) {
    bool fwd = true;
    StreamStart out;
    out.frame = stretchStreamFrame(img, c, vs, &fwd, dsp::warpComplex(c.warp));
    out.dir = fwd ? media::Direction::Forward : media::Direction::Reverse;
    return out;
  }
  int64_t pos = 0, step = 0;
  if (c.warp == dsp::AudioWarp::Off || c.plain) {
    pos = lawAt(c.anchor, vs - c.bodyStart, c.step);
    step = c.step;
  } else {
    int64_t ps[kMaxPieces], st[kMaxPieces];
    uint32_t at[kMaxPieces];
    bool wr[kMaxPieces];
    SampleTime w = 0;
    (void)repitchPieces(img, c, vs, std::max(blockFrames, 1u), 0, ps, st, at, wr, &w);
    pos = ps[0];
    step = st[0];
  }
  StreamStart out;
  out.dir = step >= 0 ? media::Direction::Forward : media::Direction::Reverse;
  const bool copy = (step == kOne || step == -kOne) && (pos & 0xFFFFFFFF) == 0;
  if (copy) {
    out.frame = step > 0 ? pos >> 32 : (pos >> 32) + 1;
  } else {
    const dsp::SincTable& tb = dsp::sincTableAtLeast(dsp::ResampleQuality::High,
                                                     dsp::sincStretchQ(static_cast<double>(step) / 4294967296.0));
    const dsp::SincReach r = dsp::sincReach(tb, pos, step, 1);
    out.frame = step > 0 ? r.first : r.last;
  }
  return out;
}


// ---- T6.3: the time-stretch modes (audio_sequence.h "Beats, Tones, Texture") -------------------------------------------

const float* ClipPlayer::stretchEnvelope(Voice& v, SampleTime s, uint32_t n) noexcept {  // RT-safe
  const AudioSequenceImage::Clip& c = *v.clip;
  const bool flat = s >= c.flatStart && s + n <= c.flatEnd && v.inLen == 0 && v.state != State::Releasing && v.rampLen == 0;
  const float* env = nullptr;
  if (!flat) {
    float* e = W(v).env.data();
    ClipEnvelopeRun run;
    const bool stepped = run.begin(c, s, n);
    for (uint32_t i = 0; i < n; ++i) {
      float g = stepped ? run.next() : staticShape(c, s + i);
      g *= v.rampLen != 0 ? v.gainFrom + (c.gain - v.gainFrom) *
                                             std::min(1.0f, static_cast<float>(v.rampPos + i + 1) / static_cast<float>(v.rampLen))
                          : c.gain;
      if (v.inLen != 0) g *= std::min(1.0f, static_cast<float>(v.inPos + i) / static_cast<float>(v.inLen));
      if (v.state == State::Releasing) g *= static_cast<float>(v.relLen - v.relPos - i) / static_cast<float>(v.relLen);
      e[i] = g;
    }
    env = e;
  }
  if (v.inLen != 0) {
    v.inPos += n;
    if (v.inPos >= v.inLen) v.inLen = v.inPos = 0;
  }
  if (v.rampLen != 0) {
    v.rampPos += n;
    if (v.rampPos >= v.rampLen) v.rampLen = v.rampPos = 0;
  }
  return env;
}

// SM.4: the clip player as a host of the shared renderers (pq/dsp/warp_voice.h): a constant pitch rate, its readers
// (resident or streamed), the song-time law, the Beats pass enumeration below.
struct ClipPlayer::WarpHost {
  static constexpr bool kClock = false;
  static constexpr int64_t kCatchUp = 64;  // (warpGrainCentre: grains a run skipped are aligned in order)
  ClipPlayer& pl;
  Voice& v;
  const media::SampleView& view;
  int64_t keep() const noexcept { return static_cast<int64_t>(pl.cfg_.historyFrames) / 2; }
  double lawFrame(SampleTime t) const noexcept { return v.img->warpFrame(*v.clip, t); }
  dsp::WarpGrainRate grainRate(SampleTime /*gk*/) const noexcept {
    const AudioSequenceImage::Clip& c = *v.clip;
    dsp::WarpGrainRate r;
    r.step = c.pitchStep;
    r.rate = c.pitchRate;
    r.alignLen = c.alignLen;
    r.alignLags = c.alignLags;
    r.jitter = c.jitter;
    return r;
  }
  bool source(int64_t first, int64_t last, bool forward, int64_t keep, const float** base, int64_t* baseFrame) noexcept {
    return pl.source(v, v.reader, view, first, last, forward, keep, base, baseFrame);
  }
  Reader& grainReader() noexcept { return v.reader; }
  Reader& passReader(const SlicePass& p) noexcept { return pl.passReader(v, p, 0); }
  void read(Reader& r, const dsp::WarpPiece& pc, float* const* out, const float* env, float gain, int64_t keep) noexcept {
    Piece q;
    q.at = pc.at;
    q.frames = pc.frames;
    q.pos = pc.pos;
    q.step = pc.step;
    q.wrap = false;
    pl.read(v, r, view, q, out, env, gain, keep);
  }
  void countGrain() noexcept { ++pl.W(v).st.grains; }
  void countPass() noexcept { ++pl.W(v).st.slicePasses; }
  // Beats: the pitch rate is the clip's, constant: a pass's clock at t is (t − T)·step.
  int64_t clock(const SlicePass& p, SampleTime t) const noexcept { return (t - p.T) * v.clip->pitchStep; }
  bool constStep(int64_t* st) const noexcept {
    *st = v.clip->pitchStep;
    return true;
  }
  SlicePass passAt(SampleTime s) const noexcept { return ClipPlayer::passAt(*v.img, *v.clip, s); }
  bool prevPass(const SlicePass& p, SlicePass* q) const noexcept { return ClipPlayer::prevPass(*v.img, *v.clip, p, q); }
  SlicePass nextPass(const SlicePass& p) const noexcept { return ClipPlayer::nextPass(*v.img, *v.clip, p); }
};

void ClipPlayer::renderStretch(Voice& v, uint32_t frame, SampleTime s, uint32_t n) noexcept {  // RT-safe
  const AudioSequenceImage::Clip& c = *v.clip;
  const media::SampleView& view = v.img->sample(c.sample).view();
  const float* env = stretchEnvelope(v, s, n);
  if (view.channels == 0 || view.frames <= 0) return;
  float* ch0 = touch(v.slot);
  float* out[2] = {ch0 + frame, ch0 + cfg_.maxBlockFrames + frame};
  WarpHost h{*this, v, view};
  Work& w = W(v);
  dsp::WarpScratch sc;
  sc.gain = w.gain.data();
  sc.corrA = w.corrA.data();
  sc.corrB = w.corrB.data();
  if (c.warp == dsp::AudioWarp::Beats) {
    if (c.sliceCount == 0) return;
    dsp::WarpSliceParams S;
    S.fade = static_cast<int64_t>(v.img->sliceFadeFrames());
    S.loop = c.sliceLoop;
    S.envelope = c.envelope;
    S.gain = c.gain;
    const SlicePass last = dsp::warpRenderSlices(h, S, c.pitchStep, s, n, out, env, sc);
    claimSlice(v, view, last, s + n);
  } else if (v.stretch != dsp::StretchPool::kNone) {
    renderComplex(v, view, s, n, out, env);
  } else {  // Tones / Texture, and Complex without a stretcher (Tones)
    dsp::WarpGrainParams P;
    P.origin = c.bodyStart - static_cast<SampleTime>(c.hop);  // grain k covers [P.origin + k·H, … + N)
    P.hop = c.hop;
    P.grain = c.grain;
    P.dir = c.reverse ? -1 : 1;
    P.window = v.img->window(c);
    P.gain = c.gain;
    P.seed = c.seed;
    P.sourceRate = view.sampleRate;
    P.channels = view.channels;
    dsp::warpRenderGrains(h, v.grains, P, s, n, out, env, sc);
  }
}

// A Complex clip at the source's own tempo and pitch (or one that was, until its stretched voice sounds): the read of a
// Warp Off clip on the voice's own law.
void ClipPlayer::renderPlain(Voice& v, uint32_t frame, SampleTime s, uint32_t n) noexcept {  // RT-safe
  const AudioSequenceImage::Clip& c = *v.clip;
  const media::SampleView& view = v.img->sample(c.sample).view();
  const float* env = stretchEnvelope(v, s, n);
  if (view.channels == 0 || view.frames <= 0) return;
  float* ch0 = touch(v.slot);
  float* out[2] = {ch0 + frame, ch0 + cfg_.maxBlockFrames + frame};
  const Voice::Straight& p = v.straight;
  if (p.natural && p.step != kOne && p.step != -kOne && !view.streamed()) {
    if (const media::SampleView* at = v.img->sample(c.sample).atRate(cfg_.sampleRate); at != nullptr) {  // AQ.19
      const int32_t dir = p.step < 0 ? -1 : 1;
      copyFrames(v, *at, p.whole + dir * (s - p.at), dir, n, out, env, c.gain);
      return;
    }
  }
  read(v, v.reader, view, Piece{0, n, lawAt(p.pos, s - p.at, p.step), p.step, false}, out, env, c.gain, kSlack);
}

// ---- Beats (the pass enumeration; rendering: dsp::warpRenderSlices) -----------------------------------------------

ClipPlayer::SlicePass ClipPlayer::passFromU(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c,
                                            double u) noexcept {  // RT-safe
  const double span = c.looped ? static_cast<double>(c.loop.end - c.loop.start) : 0.0;
  // Forward passes are [entry, exit), reverse ones (entry, exit] (their first sample is the exit).
  const int64_t m = c.reverse ? c.law.foldsBelow(u) : c.law.folds(u);
  const double q = u - static_cast<double>(m) * span;
  const std::span<const double> B = img.sliceContent(c);
  const int64_t j = (c.reverse ? std::lower_bound(B.begin(), B.end(), q) : std::upper_bound(B.begin(), B.end(), q)) - B.begin() - 1;
  return passOf(img, c, m, j);
}

// Slice j (its content [B[j], B[j + 1]), −1: before B[0]) in loop fold m.
ClipPlayer::SlicePass ClipPlayer::passOf(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, int64_t m,
                                         int64_t j) noexcept {  // RT-safe
  constexpr double kInf = std::numeric_limits<double>::infinity();
  const double cs = static_cast<double>(c.contentStart), len = static_cast<double>(c.length);
  const double span = c.looped ? static_cast<double>(c.loop.end - c.loop.start) : 0.0;
  const std::span<const double> B = img.sliceContent(c), Fr = img.sliceFrame(c);
  const auto S = static_cast<int64_t>(B.size());
  const double shift = static_cast<double>(m) * span;
  SlicePass p;
  p.slice = j;
  p.fold = m;
  // The forward-time bounds in this pass (unfolded), clamped to the clip's content.
  double entryU = j >= 0 ? B[static_cast<size_t>(j)] + shift : -kInf;
  double Fentry = j >= 0 ? Fr[static_cast<size_t>(j)] : 0.0;
  const bool low = entryU <= cs;  // the slice reaches the content start
  if (low) {
    entryU = cs;
    Fentry = c.law.frameAt(cs - shift);
  }
  const bool hasExit = j + 1 < S;
  double exitU = hasExit ? B[static_cast<size_t>(j + 1)] + shift : kInf;
  const double Fexit = hasExit ? Fr[static_cast<size_t>(j + 1)] : kInf;
  p.entryU = entryU;
  p.exitU = exitU;
  if (!c.reverse) {
    if (low) {  // the clip's first slice: from where the clip starts playing (a crossfade starts it early)
      p.T = c.playStart;
      p.F = img.warpFrame(c, c.playStart);
      p.fadeIn = false;
    } else {
      p.T = img.sampleAtOffset(c, entryU - cs);
      p.F = Fentry;
      p.fadeIn = true;
    }
    p.next = hasExit ? img.sampleAtOffset(c, exitU - cs) : INT64_MAX;
    p.L = hasExit ? Fexit - p.F : kInf;
    p.dir = 1;
  } else {
    if (exitU >= cs + len) {  // the clip's first slice in reverse time
      p.T = c.playStart;
      p.F = img.warpFrame(c, c.playStart);
      p.fadeIn = false;
    } else {
      p.T = img.sampleAtOffset(c, len - (exitU - cs));
      p.F = Fexit;
      p.fadeIn = true;
    }
    p.next = low ? INT64_MAX : img.sampleAtOffset(c, len - (entryU - cs));
    p.L = p.F - Fentry;
    p.dir = -1;
  }
  if (p.fadeIn && p.T <= c.playStart) {
    p.T = c.playStart;
    p.fadeIn = false;
  }
  if (p.next != INT64_MAX && p.next <= p.T) p.next = p.T + 1;
  if (!(p.L >= 0.0)) p.L = 0.0;
  return p;
}

// BL: the neighbouring slices by index, never by re-locating the unfolded content bound (u − m·span rounds: from the
// second fold on, a bound could land a hair below its boundary and find the same slice again, so the renderer played
// it over and over). Looped, the last boundary is the loop's end, the slice from the loop's start follows it.
namespace {
int64_t loopStartSlice(const std::span<const double> B, const AudioSequenceImage::Clip& c) noexcept {  // RT-safe
  return std::upper_bound(B.begin(), B.end(), static_cast<double>(c.loop.start)) - B.begin() - 1;
}
}  // namespace

ClipPlayer::SlicePass ClipPlayer::passAbove(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c,
                                            const SlicePass& p) noexcept {  // RT-safe
  const std::span<const double> B = img.sliceContent(c);
  const auto S = static_cast<int64_t>(B.size());
  if (c.looped && p.slice + 1 >= S - 1) return passOf(img, c, p.fold + 1, loopStartSlice(B, c));
  return passOf(img, c, p.fold, std::min(p.slice + 1, S - 1));
}

ClipPlayer::SlicePass ClipPlayer::passBelow(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c,
                                            const SlicePass& p) noexcept {  // RT-safe
  const std::span<const double> B = img.sliceContent(c);
  const auto S = static_cast<int64_t>(B.size());
  if (c.looped && p.fold > 0 && p.slice <= loopStartSlice(B, c)) return passOf(img, c, p.fold - 1, S - 2);
  return passOf(img, c, p.fold, std::max<int64_t>(p.slice - 1, -1));
}

ClipPlayer::SlicePass ClipPlayer::nextPass(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c,
                                           const SlicePass& p) noexcept {  // RT-safe
  return c.reverse ? passBelow(img, c, p) : passAbove(img, c, p);
}

bool ClipPlayer::prevPass(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, const SlicePass& p,
                          SlicePass* out) noexcept {  // RT-safe
  if (!p.fadeIn) return false;
  *out = c.reverse ? passAbove(img, c, p) : passBelow(img, c, p);
  return out->T < p.T;
}

ClipPlayer::SlicePass ClipPlayer::passAt(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c,
                                         SampleTime s) noexcept {  // RT-safe
  const double cs = static_cast<double>(c.contentStart), len = static_cast<double>(c.length);
  double u = img.contentAt(c, s);
  u = c.reverse ? std::min(u, cs + len) : std::max(u, cs);
  SlicePass p = passFromU(img, c, u);
  // The content ↔ sample conversions round: settle on the pass whose [T, next) holds s.
  for (int i = 0; i < 8; ++i) {
    SlicePass q;
    if (s < p.T && prevPass(img, c, p, &q)) p = q;
    else if (p.next != INT64_MAX && s >= p.next) p = nextPass(img, c, p);
    else break;
  }
  return p;
}

ClipPlayer::Reader& ClipPlayer::passReader(Voice& v, const SlicePass& p, SampleTime /*s*/) noexcept {  // RT-safe
  if (v.reader.pass == p.T) return v.reader;
  if (v.reader2.pass == p.T) return v.reader2;
  // The reader of the oldest pass (the one before the pass still fading out has ended).
  Reader& r = v.reader.pass == INT64_MIN ? v.reader
              : v.reader2.pass == INT64_MIN ? v.reader2
              : (v.reader.pass < v.reader2.pass ? v.reader : v.reader2);
  r.pass = p.T;
  return r;
}

// A streamed Beats voice: the next slice's stream is claimed on the idle reader `lookaheadSeconds` before it starts
// (once the slice before the current one has faded out), so the jump finds its frames fetched.
void ClipPlayer::claimSlice(Voice& v, const media::SampleView& view, const SlicePass& cur, SampleTime runEnd) noexcept {  // RT-safe
  if (!view.streamed() || cfg_.streams == nullptr || cur.next == INT64_MAX || cur.next - runEnd > lookahead_) return;
  const AudioSequenceImage::Clip& c = *v.clip;
  const ClipSample& cs = v.img->sample(c.sample);
  if (cs.pooled == nullptr || runEnd < cur.T + static_cast<SampleTime>(v.img->sliceFadeFrames())) return;
  const SlicePass np = nextPass(*v.img, c, cur);
  if (v.reader.pass == np.T || v.reader2.pass == np.T) return;
  Reader& r = v.reader.pass == cur.T ? v.reader2 : v.reader;
  if (r.buf == kNone) {
    r.buf = freeBuffers_.pop();
    if (r.buf == kNone) return;
  }
  const dsp::SincTable& tb = dsp::sincTableAtLeast(dsp::ResampleQuality::High, dsp::sincStretchQ(c.pitchRate));
  const int64_t reach = static_cast<int64_t>(tb.taps) + 2 * kSlack;
  const bool fwd = np.dir > 0;
  int64_t frame = fwd ? static_cast<int64_t>(std::floor(np.F)) - reach : static_cast<int64_t>(std::ceil(np.F)) + reach;
  frame = std::clamp<int64_t>(frame, 0, view.frames);
  r.aheadValid = false;
  r.ahead.stop();
  r.cursor.start(*cfg_.streams, *cs.pooled, frame, fwd ? media::Direction::Forward : media::Direction::Reverse);
  r.dir = fwd ? media::Direction::Forward : media::Direction::Reverse;
  r.lo = r.hi = frame;
  r.off = fwd ? 0u : cfg_.historyFrames;
  r.started = true;
  r.pass = np.T;
  ++W(v).st.sliceClaims;
}

// ---- T6.5: Complex / Complex Pro (audio_sequence.h "Complex") ----------------------------------------------------------
// SM.16: the stream (gather, prime, chunks, make-room, lead, constants) is dsp::ComplexStream (pq/dsp/complex_stream.h),
// shared with the Sampler's Complex voices. Here: the clip as its host, the clip's vocoder clock y = (t − tA)·r, its
// priming schedule in song time (pre-roll, cue, the late start) and the read of the vocoder's output.

namespace {

constexpr auto kChunk = static_cast<int64_t>(dsp::kComplexChunk);
constexpr auto kVoc = static_cast<int64_t>(dsp::kComplexFrames);

// φ(s): the law's source frame at s unfolded through the loop wraps (each fold adds the loop's span: WarpLaw), so a
// stretcher is fed one continuous stream. RT-safe.
double unfoldedFrame(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, SampleTime s) noexcept {
  return c.law.unfoldedFrameAt(img.contentAt(c, s));
}

// φ at a fractional song time (linear between samples). RT-safe.
double unfoldedAt(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, double t) noexcept {
  const double f = std::floor(t);
  const auto s = static_cast<SampleTime>(f);
  const double a = unfoldedFrame(img, c, s);
  return t == f ? a : a + (t - f) * (unfoldedFrame(img, c, s + 1) - a);
}

double pitchRateOf(const AudioSequenceImage::Clip& c) noexcept { return static_cast<double>(c.pitchStep) / 4294967296.0; }

// The vocoder frames the resampler reads before the one a song sample maps to (0 for a copy at rate 1). RT-safe.
int64_t complexReach(const AudioSequenceImage::Clip& c) noexcept {
  if (c.pitchStep == kOne) return 0;
  return static_cast<int64_t>(
             dsp::sincTableAtLeast(dsp::ResampleQuality::High, dsp::sincStretchQ(pitchRateOf(c))).taps) + 2;
}

// A voice primed for its first output at song sample tA reads vocoder frame 0 there: its vocoder starts at ys.
int64_t primeStart(const AudioSequenceImage::Clip& c, const dsp::StretchPool::Latency& lat) noexcept {  // RT-safe
  return dsp::complexPrimeStart(0, complexReach(c), lat);
}

}  // namespace

// The clip as the stream's host (complex_stream.h "The host"): vocoder frame y is song time tA + y / r, the content
// there the clip's law; the source through source() (in place, or the voice's stream; reverse clips read backwards).
// p / v null: place() only (no reads).
struct ClipPlayer::ComplexHost {
  ClipPlayer* p;
  Voice* v;
  const AudioSequenceImage& img;
  const AudioSequenceImage::Clip& c;
  const media::SampleView& view;
  SampleTime tA;
  double r = pitchRateOf(c);

  double unfolded(double y) const noexcept { return unfoldedAt(img, c, static_cast<double>(tA) + y / r); }  // RT-safe (all)
  const dsp::WarpLaw& law() const noexcept { return c.law; }
  int64_t dir() const noexcept { return c.reverse ? -1 : 1; }
  int64_t startU() const noexcept { return std::llround(unfoldedFrame(img, c, c.playStart)); }
  int64_t endU() const noexcept { return INT64_MAX; }  // (past the clip: the file goes on, or its end's zeros)
  int64_t frames() const noexcept { return view.frames; }
  uint32_t channels() const noexcept { return std::min<uint32_t>(view.channels, 2); }
  void read(int64_t a, int64_t b, bool forward, float* const* dst) noexcept {
    const uint32_t ch = channels();
    const auto chunkMax = static_cast<int64_t>(p->cfg_.historyFrames / 2);
    const float* base[2] = {nullptr, nullptr};
    int64_t bf = 0;
    if (forward) {
      for (int64_t x = a; x < b;) {
        const int64_t y = std::min(b, x + chunkMax);
        const bool ok = p->source(*v, v->reader, view, x, y, true, 2 * kSlack, base, &bf);
        for (uint32_t q = 0; q < ch; ++q) {
          if (ok) std::memcpy(dst[q] + (x - a), base[q] + (x - bf), sizeof(float) * static_cast<size_t>(y - x));
          else std::memset(dst[q] + (x - a), 0, sizeof(float) * static_cast<size_t>(y - x));
        }
        x = y;
      }
    } else {
      for (int64_t y = b; y > a;) {
        const int64_t x = std::max(a, y - chunkMax);
        const bool ok = p->source(*v, v->reader, view, x, y, false, 2 * kSlack, base, &bf);
        for (uint32_t q = 0; q < ch; ++q) {
          float* dq = dst[q] + (b - y);  // stream order: file frame i lands at b − 1 − i
          if (ok) {
            const float* sq = base[q] + (y - 1 - bf);
            for (int64_t i = 0; i < y - x; ++i) dq[i] = sq[-i];
          } else {
            std::memset(dq, 0, sizeof(float) * static_cast<size_t>(y - x));
          }
        }
        y = x;
      }
    }
  }
};

void ClipPlayer::primeComplex(Voice& v, const media::SampleView& view, SampleTime t0) noexcept {  // RT-safe
  const AudioSequenceImage::Clip& c = *v.clip;
  v.tA = t0;
  ComplexHost h{this, &v, *v.img, c, view, t0};
  v.cx.prime(h, *stretch_, v.stretch, complexIn(W(v)), primeStart(c, stretch_->latency()), c.seed,
             dsp::StretchParams{1.0, c.formantFactor, false, c.formantBase});
}

int64_t ClipPlayer::complexFirstFrame(const AudioSequenceImage::Clip& c) const noexcept {  // RT-safe
  return primeStart(c, stretch_->latency());
}

// A pending voice: its vocoder runs in step with the song from its first chunk's time on (so a clip's start costs no
// more than its playing), keeping what the first read will need; never ahead of its priming schedule (T6.5b: at most
// dsp::complexPrimeRate(its playing rate) per song sample, so no block does a burst). A cue voice (time stands still,
// or is elsewhere): up to what its start reads, `frames` × that rate per call.
void ClipPlayer::advanceComplex(Voice& v, const media::SampleView& view, SampleTime upTo, uint32_t frames) noexcept {  // RT-safe
  if (view.channels == 0 || view.frames <= 0) return;
  const AudioSequenceImage::Clip& c = *v.clip;
  const double r = pitchRateOf(c);
  const double k = dsp::complexPrimeRate(r);
  const int64_t lead = dsp::complexLead(c.seed, stretch_->latency());
  if (!v.cx.primed()) {
    const int64_t ys = complexFirstFrame(c);
    // M10: voices that would start priming on the same sample (a cue's, clips starting together) are staggered by
    // their lead, so their stretchers' seeks and first chunks do not land in one block.
    if (v.cue ? slots_[v.slot].cueFrames < lead
              : static_cast<double>(upTo) < static_cast<double>(v.vs) + static_cast<double>(ys + kChunk - lead) / r)
      return;
    primeComplex(v, view, v.vs);
  }
  const int64_t reach = complexReach(c);
  const auto yStart = static_cast<int64_t>(std::floor(static_cast<double>(v.vs - v.tA) * r));
  int64_t target = 0;
  if (v.cue) {
    const auto budget = static_cast<int64_t>(std::ceil(static_cast<double>(frames) * k / static_cast<double>(kChunk)));
    target = std::min(yStart + reach + kChunk + lead, v.cx.vHi + budget * kChunk);
  } else {
    target = static_cast<int64_t>(std::floor(static_cast<double>(upTo - v.tA) * r)) + lead;
    if (fill_ == nullptr)
      target = std::min(target, static_cast<int64_t>(std::floor(
                                    static_cast<double>(v.primeBase) + static_cast<double>(upTo - v.primeFrom) * k)));
  }
  if (target > v.cx.vHi) complexEnsure(v, view, yStart - reach, target);
}

// A pending voice due to sound at v.vs. Its first block reads up to a block plus the resampler's reach past y(vs),
// and keeps its lead (dsp::complexLead) computed ahead: it sounds at vs if its schedule had reached y(vs) + reach + a
// chunk + lead by then (the rest is that block's own work, at most (kComplexPrimeRate + 1) × a playing block's);
// otherwise it starts at the first song sample t whose schedule has, primeBase + (t − primeFrom)·k ≥ (t − tA)·r +
// reach + chunk + lead (k = complexPrimeRate(r)), faded in. Song-time arithmetic only: the start does not depend on
// the engine block. Offline renders (a stream fill is set) prime at once instead.
void ClipPlayer::gateComplex(Voice& v, const media::SampleView& view) noexcept {  // RT-safe
  if (fill_ != nullptr || view.channels == 0 || view.frames <= 0) return;
  const AudioSequenceImage::Clip& c = *v.clip;
  const double r = pitchRateOf(c);
  const double k = dsp::complexPrimeRate(r);
  const int64_t reach = complexReach(c);
  if (!v.cx.primed()) {
    primeComplex(v, view, v.vs);  // a reset and a seek (an input copy): no vocoder work
  } else if (static_cast<int64_t>(std::floor(static_cast<double>(v.vs - v.tA) * r)) - reach < v.cx.vLo) {
    primeComplex(v, view, v.vs);  // its clock left what was primed (a swap moved its start behind): start afresh
    v.primeFrom = v.vs;
    v.primeBase = v.cx.vHi;
  }
  const double R = static_cast<double>(reach + kChunk + dsp::complexLead(c.seed, stretch_->latency()));
  const double tA = static_cast<double>(v.tA), from = static_cast<double>(v.primeFrom);
  const double base = static_cast<double>(v.primeBase);
  const double vs = static_cast<double>(v.vs);
  if (base + (vs - from) * k >= (vs - tA) * r + R) return;
  const double t = (R - base + k * from - r * tA) / (k - r);
  v.vs = std::max(v.vs + 1, static_cast<SampleTime>(std::ceil(t)));
  v.inLen = declick_;
  v.inPos = 0;
  ++W(v).st.stretchLateStarts;
}

void ClipPlayer::complexEnsure(Voice& v, const media::SampleView& view, int64_t keepFrom, int64_t last) noexcept {  // RT-safe
  ComplexHost h{this, &v, *v.img, *v.clip, view, v.tA};
  const uint32_t n = v.cx.ensure(h, *stretch_, v.stretch, complexIn(W(v)), keepFrom, last);
  Work& w = W(v);
  w.st.stretchCells += n;
  w.cells += n;
}

// Song samples [s, s + n): the vocoder output read at rate r from (s − tA) · r (a copy at r = 1).
void ClipPlayer::renderComplex(Voice& v, const media::SampleView& view, SampleTime s, uint32_t n, float* const* out,
                               const float* env) noexcept {  // RT-safe
  const AudioSequenceImage::Clip& c = *v.clip;
  const dsp::StretchPool::Latency& lat = stretch_->latency();
  const int64_t step = c.pitchStep;
  const bool copy = step == kOne;
  const dsp::SincTable* tb = copy ? nullptr : &dsp::sincTableAtLeast(dsp::ResampleQuality::High, dsp::sincStretchQ(pitchRateOf(c)));
  const int64_t reach = complexReach(c);
  auto posAt = [&](SampleTime t) noexcept {
    return static_cast<int64_t>(static_cast<uint64_t>(t - v.tA) * static_cast<uint64_t>(step));
  };
  // Not primed yet, or its clock left what was primed (a pending start that a swap moved behind the playhead, far):
  // prime for an output at s now. The test is on the first frame this read needs (what complexEnsure keeps from the
  // run before: its own first frame), not on y − reach: a read that moved less than the resampler's reach since the
  // last run (pitch rate × block < reach, M6 review C2) must not reset the stretcher.
  if (!v.cx.primed()) {
    primeComplex(v, view, s);
  } else {
    const int64_t pos = posAt(s);
    const int64_t y = pos >> 32;
    const int64_t need = copy ? y : dsp::sincReach(*tb, pos, step, 1).first;
    if (need < v.cx.vLo || y - v.cx.vHi > lat.output + lat.block + 4 * kChunk) primeComplex(v, view, s);
  }
  const float* b0 = stretch_->output(v.stretch);
  const float* in[2] = {b0, b0 + dsp::kComplexFrames};
  const uint32_t ch = view.channels >= 2 ? 2u : 1u;
  const double r = pitchRateOf(c);
  const int64_t lead = dsp::complexLead(c.seed, lat);  // M10: computed this far ahead of the reads
  const auto maxRun = static_cast<uint32_t>(
      std::max(1.0, std::floor(static_cast<double>(kVoc / 2 - 2 * reach - kChunk - lead) / std::max(r, 1e-9))));
  for (uint32_t done = 0; done < n;) {
    const uint32_t m = std::min(n - done, maxRun);
    const int64_t pos = posAt(s + done);
    int64_t first = 0, last = 0;
    if (copy) {
      first = pos >> 32;
      last = first + m;
    } else {
      const dsp::SincReach rc = dsp::sincReach(*tb, pos, step, m);
      first = rc.first;
      last = rc.last;
    }
    complexEnsure(v, view, first, last + lead);
    float* o[2] = {out[0] + done, out[1] + done};
    const float* e = env != nullptr ? env + done : nullptr;
    if (first >= v.cx.vLo) {
      if (copy) dsp::gainCopy(in, ch, first - v.cx.vLo, 1, m, e, c.gain, o);
      else dsp::sincResample(*tb, in, ch, pos - v.cx.vLo * kOne, step, m, e, c.gain, o);
    }
    done += m;
  }
}

// Where a stretch voice's stream starts at s: a little before the first frame its slice / grains read there.
int64_t ClipPlayer::stretchStreamFrame(const AudioSequenceImage& img, const AudioSequenceImage::Clip& c, SampleTime s,
                                       bool* forward, bool complex) noexcept {  // RT-safe
  if (complex) {  // T6.5: the first frame the stretcher's priming reads (ComplexStream::gather)
    // (as primeComplex places the voice's stream: tA = s)
    const dsp::StretchPool::Latency lat = dsp::StretchPool::latencyFor(img.sampleRate());
    const media::SampleView view = img.sample(c.sample).view();
    const ComplexHost h{nullptr, nullptr, img, c, view, s};
    dsp::ComplexStream st;
    st.place(h, primeStart(c, lat), lat);
    const int64_t src = c.law.foldFrame(st.u0 + h.dir() * std::max<int64_t>(lat.input - lat.seek, st.zeroBelow));
    *forward = !c.reverse;
    return std::clamp<int64_t>(h.dir() > 0 ? src : src + 1, 0, std::max<int64_t>(view.frames, 0));
  }
  const dsp::SincTable& tb = dsp::sincTableAtLeast(dsp::ResampleQuality::High, dsp::sincStretchQ(c.pitchRate));
  const double reach = static_cast<double>(tb.taps) + 2.0 * static_cast<double>(kSlack);
  const bool fwd = !c.reverse;
  *forward = fwd;
  double lo = 0.0, hi = 0.0;
  if (c.warp == dsp::AudioWarp::Beats) {
    const SlicePass p = passAt(img, c, s);
    const double off = std::isfinite(p.L) ? std::min(static_cast<double>(s - p.T) * c.pitchRate, p.L)
                                          : static_cast<double>(s - p.T) * c.pitchRate;
    lo = hi = p.F + static_cast<double>(p.dir) * std::max(off, 0.0);
  } else {
    const double P = img.warpFrame(c, s);
    const double spread = 2.0 * static_cast<double>(c.hop) * c.pitchRate + static_cast<double>(c.alignLags) + c.jitter;
    lo = P - spread;
    hi = P + spread;
  }
  const int64_t frames = img.sample(c.sample).view().frames;
  const auto f = fwd ? static_cast<int64_t>(std::floor(lo - reach)) : static_cast<int64_t>(std::ceil(hi + reach));
  return std::clamp<int64_t>(f, 0, frames);
}

}  // namespace pq::engine
