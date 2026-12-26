#include "pq/engine/timeline.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

#include "pq/engine/block_adapter.h"

namespace pq::engine {

namespace {

// T7.1: the Hz of a note `cents` away from its pitch (exactly hz at 0 ¢). One exp2 per breakpoint. RT-safe.
inline float curveHz(float hz, float cents) noexcept {
  return static_cast<float>(static_cast<double>(hz) * std::exp2(static_cast<double>(cents) * (1.0 / 1200.0)));
}

// T7.1 / VP.10b: the value of an empty curve of each kind (Pitch, Gain, Pressure, Timbre).
constexpr float kCurveEmpty[4] = {0.0f, 1.0f, 0.0f, kDefaultTimbre};

}  // namespace

// ---- TempoImage -----------------------------------------------------------------------------------------------

TempoImage::TempoImage() : pointTick_{0}, ramps_{0} {}

uint64_t TempoImage::nextSerial() noexcept {
  static std::atomic<uint64_t> next{0};  // lint-static-ok: images are made off the audio thread
  return next.fetch_add(1, std::memory_order_relaxed) + 1;
}

Result<std::unique_ptr<TempoImage>> TempoImage::create(std::span<const TempoPoint> tempo,
                                                       std::span<const TimeSigChange> signatures) {
  auto img = std::make_unique<TempoImage>();
  if (!tempo.empty()) {
    auto map = TempoMap::create(tempo);
    if (!map) return map.error();
    img->tempo_ = std::move(map.value());
    img->pointTick_.clear();
    img->ramps_.clear();
    uint64_t key = 0xCBF29CE484222325ull;  // FNV-1a, a word at a time
    auto add = [&key](uint64_t v) { key = (key ^ v) * 0x100000001B3ull, key ^= key >> 29; };
    for (const TempoPoint& p : tempo) add(static_cast<uint64_t>(p.tick)), add(std::bit_cast<uint64_t>(p.bpm)), add(static_cast<uint64_t>(p.curve));
    img->tempoKey_ = key | 1;
    for (size_t i = 0; i < tempo.size(); ++i) {
      img->pointTick_.push_back(tempo[i].tick);
      img->ramps_.push_back(tempo[i].curve == TempoCurve::Linear && i + 1 < tempo.size() &&
                                    tempo[i + 1].bpm != tempo[i].bpm
                                ? 1
                                : 0);
    }
  }
  if (!signatures.empty()) {
    auto sig = TimeSigMap::create(signatures);
    if (!sig) return sig.error();
    img->sig_ = std::move(sig.value());
  }
  return img;
}

bool TempoImage::constantBetween(double t0, double t1) const noexcept {  // RT-safe
  auto seg = [&](double t) noexcept {
    return std::upper_bound(pointTick_.begin(), pointTick_.end(), t,
                            [](double v, Ticks p) noexcept { return v < static_cast<double>(p); }) -
           pointTick_.begin() - 1;
  };
  const auto i0 = seg(t0);
  return i0 == seg(t1) && (i0 < 0 || ramps_[static_cast<size_t>(i0)] == 0);
}

bool TempoImage::segmentAt(Ticks t, Ticks* from, Ticks* to) const noexcept {  // RT-safe
  const auto it = std::upper_bound(pointTick_.begin(), pointTick_.end(), t);
  if (it == pointTick_.begin()) {  // before the first point: the first tempo, constant
    *from = INT64_MIN;
    *to = pointTick_.front();
    return true;
  }
  const size_t i = static_cast<size_t>(it - pointTick_.begin()) - 1;
  *from = pointTick_[i];
  *to = it == pointTick_.end() ? INT64_MAX : *it;
  return ramps_[i] == 0;
}

// ---- Timeline: construction and publication ---------------------------------------------------------------------

namespace {

TimelineConfig normalised(TimelineConfig c) {
  c.maxBlockFrames = std::max(c.maxBlockFrames, 1u);
  c.maxTracks = std::max(c.maxTracks, 1u);
  c.maxEventsPerTrack = std::max(c.maxEventsPerTrack, 4u);
  c.maxSoundingPerTrack = std::max(c.maxSoundingPerTrack, 1u);
  c.commandCapacity = std::bit_ceil(std::max(c.commandCapacity, 2u));
  c.reportCapacity = std::bit_ceil(std::max(c.reportCapacity, 2u));
  if (!(c.sampleRate >= 1.0)) c.sampleRate = 48000.0;
  return c;
}

}  // namespace

Timeline::Timeline(const TimelineConfig& config)
    : cfg_(normalised(config)), commands_(cfg_.commandCapacity), reports_(cfg_.reportCapacity) {
  reader_ = *reclaimer_.registerReader();
  defaultTempo_ = std::make_unique<TempoImage>();
  tempo_ = defaultTempo_.get();
  const size_t heapSlots = static_cast<size_t>(cfg_.maxTracks) * cfg_.maxSoundingPerTrack;
  heapPool_[0] = GrownBuffer<Sounding>(heapSlots);
  heapPool_[1] = GrownBuffer<Sounding>(heapSlots);
  tracks_.resize(cfg_.maxTracks);
  scratchTracks_.resize(cfg_.maxTracks);
  for (uint32_t k = 0; k < cfg_.maxTracks; ++k) {
    tracks_[k].heap = heapPool_[0].data() + static_cast<size_t>(k) * cfg_.maxSoundingPerTrack;
    tracks_[k].cur.nextOn = kNever;
  }
  next_.assign(cfg_.maxTracks, kNever);
  events_ = GrownBuffer<NoteEvent>(static_cast<size_t>(cfg_.maxTracks) * cfg_.maxEventsPerTrack);
  eventCount_.assign(cfg_.maxTracks, 0);
  matchedScratch_.assign(cfg_.maxTracks, 0);
  chaseScratch_.assign(cfg_.maxSoundingPerTrack, 0);
  restart_.assign(cfg_.maxTracks, 0);  // AF.2
  sources_.resize(cfg_.maxTracks);
  for (uint32_t k = 0; k < cfg_.maxTracks; ++k) sources_[k] = {this, k};
  automation_.prepare(cfg_.maxAutomationLanes, cfg_.maxBlockFrames, 0);  // (publishAutomation grows it)
  tickBuf_ = AlignedBuffer<double>(cfg_.maxBlockFrames);
  laneWarp_.resize(cfg_.maxAutomationLanes);  // GR.5
  laneCursor_.resize(cfg_.maxAutomationLanes);
  separate_.assign(cfg_.maxAutomationLanes, 0);
  laneRest_.resize(cfg_.maxAutomationLanes);
  warpTickBuf_ = AlignedBuffer<double>(cfg_.maxBlockFrames);
  updateLoopSamples();
  ClipPlayerConfig cp;  // T5.4
  cp.slots = cfg_.clipSlots != 0 ? cfg_.clipSlots : cfg_.maxTracks;
  cp.maxBlockFrames = cfg_.maxBlockFrames;
  cp.grown = true;  // (publishAudio grows it)
  cp.sampleRate = cfg_.sampleRate;
  cp.maxVoices = cfg_.maxClipVoices;
  cp.streamBuffers = cfg_.clipStreamBuffers;
  cp.streams = cfg_.streams;
  cp.lookaheadSeconds = cfg_.clipLookaheadSeconds;
  cp.declickSeconds = cfg_.clipDeclickSeconds;
  clips_ = std::make_unique<ClipPlayer>(cp);
  if (cfg_.sampleReclaimer != nullptr) {
    if (auto r = cfg_.sampleReclaimer->registerReader()) {
      sampleReclaimer_ = cfg_.sampleReclaimer;
      sampleReader_ = *r;
    } else {
      sampleReaderFailed_ = true;  // TMM.13-fix1 L4: Engine::create refuses this timeline
    }
  }
}

Timeline::~Timeline() {
  if (auto_ != nullptr)  // audio-rate consumers must not keep pointers into this timeline's buffers
    for (const AutomationImage::Lane& l : auto_->lanes())
      if (l.tap != nullptr) *l.tap = nullptr;
  clips_.reset();  // T5.4: its voices release their streams; they read the audio images below
  delete pubSeq_.exchange(nullptr);
  delete pubAuto_.exchange(nullptr);
  delete pubTempo_.exchange(nullptr);
  delete pubAudio_.exchange(nullptr);
  dsp::StretchPool::destroy(pubStretch_.exchange(nullptr));
  for (const auto& [p, deleter] : held_) deleter(p);
  held_.clear();
  reclaimer_.unregisterReader(reader_);
  if (sampleReclaimer_ != nullptr) sampleReclaimer_->unregisterReader(sampleReader_);
}

Status Timeline::publishSequence(std::unique_ptr<SequenceImage> image) {
  if (image == nullptr) return Error{ErrorCode::InvalidArgument, "Timeline: null sequence image", {}};
  if (image->numTracks() > cfg_.maxTracks)
    return Error{ErrorCode::InvalidArgument,
                 "Timeline: " + std::to_string(image->numTracks()) + " tracks (maximum " +
                     std::to_string(cfg_.maxTracks) + ")",
                 {}};
  // OPT E1: room for its tracks, made and written here: the audio thread reaches a track only with an image that has it.
  const size_t tracks = image->numTracks();
  for (GrownBuffer<Sounding>& pool : heapPool_) pool.grow(tracks * cfg_.maxSoundingPerTrack);
  events_.grow(tracks * cfg_.maxEventsPerTrack);
  if (SequenceImage* old = pubSeq_.exchange(image.release(), std::memory_order_seq_cst))
    retireImage(old, [](void* q) noexcept { delete static_cast<SequenceImage*>(q); });
  collect();
  return Ok{};
}

Status Timeline::publishAutomation(std::unique_ptr<AutomationImage> image) {
  if (image == nullptr) return Error{ErrorCode::InvalidArgument, "Timeline: null automation image", {}};
  if (image->numLanes() > cfg_.maxAutomationLanes)
    return Error{ErrorCode::InvalidArgument,
                 "Timeline: " + std::to_string(image->numLanes()) + " automation lanes (maximum " +
                     std::to_string(cfg_.maxAutomationLanes) + ")",
                 {}};
  automation_.growLanes(image->numLanes());  // OPT E1: before the audio thread can see it
  if (AutomationImage* old = pubAuto_.exchange(image.release(), std::memory_order_seq_cst))
    retireImage(old, [](void* q) noexcept { delete static_cast<AutomationImage*>(q); });
  collect();
  return Ok{};
}

Status Timeline::publishTempo(std::unique_ptr<TempoImage> image) {
  if (image == nullptr) return Error{ErrorCode::InvalidArgument, "Timeline: null tempo image", {}};
  if (TempoImage* old = pubTempo_.exchange(image.release(), std::memory_order_seq_cst))
    retireImage(old, [](void* q) noexcept { delete static_cast<TempoImage*>(q); });
  collect();
  return Ok{};
}

Status Timeline::publishAudio(std::unique_ptr<AudioSequenceImage> image) {  // T5.4
  if (image == nullptr) return Error{ErrorCode::InvalidArgument, "Timeline: null audio image", {}};
  if (image->numSlots() > clips_->numSlots())
    return Error{ErrorCode::InvalidArgument,
                 "Timeline: " + std::to_string(image->numSlots()) + " clip slots (maximum " +
                     std::to_string(clips_->numSlots()) + ")",
                 {}};
  // T6.x-fix-warp (M6 review H2, L15): grow the clip player's stretch pool to what this image's Complex clips need,
  // here off the audio thread (≈ 0.5 ms and 0.9 MiB per stereo stretcher at 48 kHz); never past its capacity. Pushed
  // before the image, so the audio thread adopts them no later than the block it takes the image.
  if (const dsp::StretchPool* pool = clips_->stretchPool()) {
    const ClipPlayer::StretchDemand d = ClipPlayer::stretchDemand(*image);
    std::lock_guard<std::mutex> lock(stretchMutex_);
    uint32_t room = pool->capacity() > stretchPlanned_[0] + stretchPlanned_[1]
                        ? pool->capacity() - stretchPlanned_[0] - stretchPlanned_[1]
                        : 0u;
    const uint32_t addStereo = std::min(room, d.stereo > stretchPlanned_[0] ? d.stereo - stretchPlanned_[0] : 0u);
    room -= addStereo;
    const uint32_t addMono = std::min(room, d.mono > stretchPlanned_[1] ? d.mono - stretchPlanned_[1] : 0u);
    if (addStereo + addMono > 0) {
      dsp::StretchPool::Slot* list = dsp::StretchPool::build(addStereo, addMono, cfg_.sampleRate, dsp::kComplexFrames);
      stretchPlanned_[0] += addStereo;
      stretchPlanned_[1] += addMono;
      dsp::StretchPool::push(pubStretch_, list);
    }
  }
  clips_->growFor(*image);  // OPT E1: before the audio thread can see it
  if (AudioSequenceImage* old = pubAudio_.exchange(image.release(), std::memory_order_seq_cst))
    retireImage(old, [](void* q) noexcept { delete static_cast<AudioSequenceImage*>(q); });
  collect();
  return Ok{};
}

bool Timeline::hazardous(const void* p) const noexcept {
  for (const Hazard& h : hazard_)
    if (h.cur.load(std::memory_order_seq_cst) == p || h.cand.load(std::memory_order_seq_cst) == p) return true;
  return false;
}

void Timeline::retireImage(void* old, void (*deleter)(void*) noexcept) {
  if (hazardous(old)) held_.emplace_back(old, deleter);  // the audio thread holds it: later (collect)
  else reclaimer_.retire(old, deleter);
}

size_t Timeline::collect() {
  // Held images the audio thread has let go of (it drops one when it takes a newer one, at a block start): to the
  // reclaimer, which frees them once the audio thread has passed a block (or at once while it is offline).
  for (size_t i = 0; i < held_.size();) {
    if (hazardous(held_[i].first)) {
      ++i;
      continue;
    }
    reclaimer_.retire(held_[i].first, held_[i].second);
    held_[i] = held_.back();
    held_.pop_back();
  }
  return reclaimer_.collect();
}

bool Timeline::post(const TransportCommand& command) noexcept { return commands_.tryPush(command); }  // RT-safe
bool Timeline::poll(TransportReport& report) noexcept { return reports_.tryPop(report); }             // RT-safe

// ---- Audio thread: commands and images ---------------------------------------------------------------------------

void Timeline::apply(const TransportCommand& cmd) noexcept {  // RT-safe
  const double sr = cfg_.sampleRate;
  auto locate = [&](Ticks t) noexcept {
    if (playing_) releasePending_ = true;
    pos_ = tempo_->tempo().ticksToSamples(t, sr);
    nextTick_ = t;
    tickLazy_ = false;
    seekPending_ = true;
  };
  switch (cmd.kind) {
    case TransportCommandKind::Record:  // T6.7: a new session; while playing with `here`, nothing else changes
      if (!recording_) ++recordSession_;
      recording_ = true;
      if (cmd.here && (playing_ || countIn_.active)) break;
      [[fallthrough]];
    case TransportCommandKind::Play:
      if (cmd.kind == TransportCommandKind::Play) recording_ = false;
      if (cmd.countInBars > 0) {
        locate(cmd.tick);
        startCountIn(cmd.tick, cmd.countInBars);
        break;
      }
      countIn_.active = false;
      locate(cmd.tick);
      playing_ = true;
      ++playbackPass_;
      loopWrapsInRun_ = 0;
      break;
    case TransportCommandKind::RecordOff:  // T6.7
      recording_ = false;
      break;
    case TransportCommandKind::SetPunch:  // T6.7
      punchEnabled_ = cmd.punchEnabled;
      punchIn_ = cmd.punchIn;
      punchOut_ = cmd.punchOut;
      updateLoopSamples();
      break;
    case TransportCommandKind::Stop:
      recording_ = false;  // T6.7
      if (playing_) releasePending_ = true;
      playing_ = false;
      countIn_.active = false;  // T6.6: cancels a count-in (the position stays where it would have started)
      break;
    case TransportCommandKind::Continue:
      countIn_.active = false;
      if (!playing_) {
        seekPending_ = true;
        ++playbackPass_;
        loopWrapsInRun_ = 0;
      }
      playing_ = true;
      break;
    case TransportCommandKind::Locate:
      locate(cmd.tick);
      if (playing_) ++playbackPass_;
      loopWrapsInRun_ = 0;
      break;
    case TransportCommandKind::SetLoop:
      loopEnabled_ = cmd.loopEnabled;
      loopStart_ = cmd.loopStart;
      loopEnd_ = cmd.loopEnd;
      updateLoopSamples();
      break;
  }
  snapshotDirty_ = true;
  holdValid_ = false;
  reportPending_ = true;
}

void Timeline::startCountIn(Ticks tick, uint32_t bars) noexcept {  // RT-safe
  // The transport holds at `tick` (located by the caller) for `bars` bars of the signature there, at the tempo there.
  if (playing_) releasePending_ = true;
  playing_ = false;
  const TimeSignature sig = tempo_->signatures().signatureAt(tick);
  const double bpm = tempo_->tempo().bpmAt(tick);
  const double quarters = static_cast<double>(bars) * static_cast<double>(ticksPerBar(sig)) / static_cast<double>(kPpq);
  const double exact = quarters * 60.0 / bpm * cfg_.sampleRate;
  countIn_.active = true;
  countIn_.frames = std::max<SampleTime>(1, std::llround(exact));
  countIn_.beats = bars * static_cast<uint32_t>(sig.numerator);
  countIn_.beatsPerBar = static_cast<uint32_t>(sig.numerator);
  countIn_.beatFrames = exact / static_cast<double>(countIn_.beats);
  countIn_.pos = 0;
  ++stats_.countIns;
}

void Timeline::pushRun(uint32_t frame, uint32_t len, SampleTime pos, TransportRun::Kind kind) noexcept {  // RT-safe
  bool wrap = false;
  if (kind == TransportRun::Song) {  // DR.6: the first Song run after a loop wrap (a locate / Play resets the count)
    wrap = loopWrapsInRun_ != 0 && loopWrapsInRun_ != wrapsInRuns_;
    wrapsInRuns_ = loopWrapsInRun_;
  }
  if (numRuns_ == kMaxRuns) {
    ++stats_.droppedRuns;
    return;
  }
  runs_[numRuns_++] = TransportRun{frame, len, pos, kind, wrap};
}

void Timeline::drainCommands() noexcept {  // RT-safe
  TransportCommand c;
  for (uint32_t i = 0; i < cfg_.commandCapacity && commands_.tryPop(c); ++i) {
    apply(c);
    ++commandsPosted_;
  }
}

void Timeline::updateLoopSamples() noexcept {  // RT-safe
  const TempoMap& tm = tempo_->tempo();
  loopStartSample_ = tm.ticksToSamples(loopStart_, cfg_.sampleRate);
  loopEndSample_ = tm.ticksToSamples(loopEnd_, cfg_.sampleRate);
  loopOn_ = loopEnabled_ && loopEnd_ > loopStart_ && loopEndSample_ > loopStartSample_;
  punch_.in = tm.ticksToSamples(punchIn_, cfg_.sampleRate);  // T6.7
  punch_.out = tm.ticksToSamples(punchOut_, cfg_.sampleRate);
  punch_.punch = punchEnabled_ && punch_.out > punch_.in;
}

// The published image of one kind, protected before it is dereferenced (see Timeline::Hazard): `cur` if nothing
// newer is published or the publisher keeps replacing it (then next block). RT-safe: at most 4 rounds.
template <class T>
const T* Timeline::acquireImage(std::atomic<T*>& pub, Hazard& h, const T* cur, const T* ifNull) noexcept {
  const T* p = pub.load(std::memory_order_seq_cst);
  for (int round = 0; round < 4; ++round) {
    const T* v = p != nullptr ? p : ifNull;
    if (v == cur) return cur;
    h.cand.store(p, std::memory_order_seq_cst);
    const T* q = pub.load(std::memory_order_seq_cst);
    if (q == p) return v;  // protected by cand until it is cur
    p = q;
  }
  h.cand.store(nullptr, std::memory_order_release);
  return cur;
}

void Timeline::pickUpImages() noexcept {  // RT-safe
  // Each kind: take the newest published image, swap to it (the swap still reads the old one), then the old one is
  // no longer held (cur) and may be retired.
  // AQ.21: clips built for a map newer than the playing one wait for it, and it for them (serials grow): both or none.
  const TempoImage* t = acquireImage(pubTempo_, hazard_[2], tempo_, defaultTempo_.get());
  const AudioSequenceImage* au =
      acquireImage(pubAudio_, hazard_[3], audio_, static_cast<const AudioSequenceImage*>(nullptr));
  // T5.4: an audio image is taken only once the voices of the one before have faded out (ClipPlayer::swapping); the
  // image they read stays protected (hazard 4) until then.
  bool takeClips = au != audio_ && !clips_->swapping();
  if (au != nullptr && au != audio_ && au->tempoSerial() > tempo_->serial()) {
    takeClips = takeClips && t->serial() >= au->tempoSerial();
    if (!takeClips) t = tempo_;
  }
  ClipPlayer::Move move;
  const bool clipsMove = t != tempo_ && swapTempo(t, takeClips, &move);
  hazard_[2].cur.store(tempo_, std::memory_order_seq_cst);
  hazard_[2].cand.store(nullptr, std::memory_order_release);
  const SequenceImage* s = acquireImage(pubSeq_, hazard_[0], seq_, static_cast<const SequenceImage*>(nullptr));
  const bool seqSwapped = s != seq_;
  if (seqSwapped) {
    swapSequence(s);
    if (s != nullptr)  // the tables with their notes: no unit of this block has run yet, none of the last still runs
      for (const TuningSwap& w : s->tunings()) *w.slot = *w.table;
  }
  hazard_[0].cur.store(seq_, std::memory_order_seq_cst);
  hazard_[0].cand.store(nullptr, std::memory_order_release);
  const AutomationImage* a = acquireImage(pubAuto_, hazard_[1], auto_, static_cast<const AutomationImage*>(nullptr));
  if (a != auto_) {
    if (auto_ != nullptr)  // the old image's audio-rate consumers read their params again
      for (const AutomationImage::Lane& l : auto_->lanes())
        if (l.tap != nullptr) *l.tap = nullptr;
    auto_ = a;
    automation_.attach(a);
    holdValid_ = false;
    ++stats_.automationSwaps;
    resolveLaneWarps();
  } else if (seqSwapped && (anyLaneWarp_ || (seq_ != nullptr && seq_->hasAutomationWarps()))) {
    resolveLaneWarps();  // GR.5: the lanes' warps live in the sequence image
  }
  hazard_[1].cur.store(auto_, std::memory_order_seq_cst);
  hazard_[1].cand.store(nullptr, std::memory_order_release);
  if (pubStretch_.load(std::memory_order_relaxed) != nullptr)  // T6.x-fix-warp: stretchers for the images to come
    clips_->adoptStretchers(pubStretch_.exchange(nullptr, std::memory_order_acq_rel));
  if (takeClips) {
    hazard_[4].cur.store(audio_, std::memory_order_seq_cst);  // before cur moves on: never unprotected
    clips_->setImage(au, pos_, playing_, clipsMove ? &move : nullptr);
    audio_ = au;
    ++stats_.audioSwaps;
  }
  hazard_[3].cur.store(audio_, std::memory_order_seq_cst);
  hazard_[3].cand.store(nullptr, std::memory_order_release);
  hazard_[4].cur.store(clips_->previousImage(), std::memory_order_seq_cst);
}

bool Timeline::swapTempo(const TempoImage* next, bool withClips, ClipPlayer::Move* move) noexcept {  // RT-safe
  // Keep the musical position: the next tick to play stays, its sample moves.
  const Ticks t = resolveTick();  // under the old map
  const bool moved = next->tempoKey() != tempo_->tempoKey();  // AQ.21: (a signature edit moves none: the clips play on)
  const SampleTime from = pos_, loopFrom = loopStartSample_;
  tempo_ = next;
  forgetLaneRests();  // (samples of the old map)
  if (moved) pos_ = next->tempo().ticksToSamples(t, cfg_.sampleRate);
  minNextDirty_ = true;
  updateLoopSamples();
  const bool clipsMove = moved && playing_ && withClips;
  if (clipsMove) {  // the Complex voices play on through it (ClipPlayer "Tempo changes"), a cue before a wrap stays one
    const SampleTime cue = clips_->cuePosition();
    move->from = from;
    move->cueTo = cue == INT64_MIN ? INT64_MIN : cue == from ? pos_ : cue == loopFrom ? loopStartSample_ : INT64_MIN;
  } else if (moved) {
    if (playing_) clips_->releaseAll(0);  // T5.4: the clips' sample positions moved with the map
    clips_->seek(pos_);
  }
  snapshotDirty_ = true;
  holdValid_ = false;
  lastTickSample_ = INT64_MIN;
  barStartTick_ = barEndTick_ = 0;  // the bar and tempo caches (computeSnapshot) are stale
  bpmFrom_ = bpmTo_ = 0;
  ++stats_.tempoSwaps;
  tempoRemapped_ = playing_;  // AP.8a (M3)
  if (playing_) resyncCurvesToTempo();  // T7.1: the running curve ramps get their new lengths
  return clipsMove;
}

void Timeline::swapSequence(const SequenceImage* next) noexcept {  // RT-safe
  const uint32_t newN = next != nullptr ? next->numTracks() : 0u;
  const uint32_t oldN = numTracks_;
  const uint32_t cap = cfg_.maxSoundingPerTrack;
  const Ticks now = resolveTick();
  bool identity = newN == oldN;
  for (uint32_t k = 0; identity && k < newN; ++k) identity = next->tracks()[k].id == tracks_[k].id;

  // Re-validates the sounding notes of `src` (old state) against the new image's track `j`, writing the survivors
  // into `dst.heap` (which may be src.heap itself). Note-offs for the others go to slot `j` at frame 0. A survivor
  // whose pitch changed (a re-resolved note: a tuning edit, a re-pitch) is retuned at frame 0 by a Pitch event that
  // also carries its new identity, instead of being cut (T2.6-fix3, M3 review H5).
  // T7.1: a kept note keeps its curve cursor when its curves did not change; otherwise (or when it is retuned and has
  // a pitch curve) it is re-synchronised at frame 0 to the new image's curve.
  // `oldTrack`: src's index in the old image (seq_ until the end of this function), which every sounding note is in:
  // it started from it, or the last swap kept it because it was there. The identity it sounds with is that note's.
  auto carry = [&](const TrackState& src, uint32_t oldTrack, TrackState& dst, uint32_t j) noexcept {
    uint32_t kept = 0;
    Ticks nextCurve = kNever;
    for (uint32_t i = 0; i < src.heapSize; ++i) {
      Sounding s = src.heap[i];
      Ticks passEnd = 0;
      const SequenceImage::Note* n = next->findOccurrence(j, s.noteId, s.on, &passEnd);
      if (n != nullptr) {
        // GR.4: s.on is the unwarped tick (findOccurrence's key); the off goes through the new image's warp.
        const TrackClock& k = dst.clock;
        s.off = offTick(k.song(s.on), k.song(std::min(s.on + n->length, passEnd)));
        // A new warp that moves the note's start to the playhead or later: the cursor plays it there again, so this
        // one ends (as a moved note; on an unwarped track a sounding note's start is always before the playhead).
        if ((s.off > now && k.song(s.on) < now) || !playing_) {
          const SequenceImage::Note* o = seq_->findOccurrence(oldTrack, s.noteId, s.on, nullptr);
          const bool retune =
              o == nullptr || std::bit_cast<uint32_t>(n->hz) != std::bit_cast<uint32_t>(s.hz) || !(n->pitch == o->pitch) ||
              std::bit_cast<uint32_t>(n->ratio) != std::bit_cast<uint32_t>(o->ratio) ||
              std::bit_cast<uint32_t>(n->harmonic) != std::bit_cast<uint32_t>(o->harmonic) ||
              n->unisonCount != o->unisonCount || n->unisonIndex != o->unisonIndex;
          const SequenceImage::NoteCurves nc = next->curvesOf(*n);
          const bool hadPitch = s.cnt[0] != 0, hasPitch = nc.pitchCount != 0;
          const bool hadGain = s.cnt[1] != 0, hasGain = nc.gainCount != 0;
          const bool hadExpr = s.anyExpression(), hasExpr = (nc.pressureCount | nc.timbreCount) != 0;  // VP.10b
          const bool curvesChanged =
              s.cnt[0] != nc.pitchCount || s.cnt[1] != nc.gainCount || s.cnt[2] != nc.pressureCount ||
              s.cnt[3] != nc.timbreCount ||
              (s.anyCurve() && static_cast<uint64_t>(seq_->curves()[s.curve].tick) != next->curveHash(nc));
          s.curve = nc.begin;
          s.cnt[0] = nc.pitchCount;
          s.cnt[1] = nc.gainCount;
          s.cnt[2] = nc.pressureCount;
          s.cnt[3] = nc.timbreCount;
          const CurveOut out{next, &k, j, 0, src.heapSize, pos_, src.heap, src.heapSize};
          const bool syncPitch = retune ? hasPitch : curvesChanged && (hadPitch || hasPitch);
          const bool syncGain = curvesChanged && (hadGain || hasGain);
          const bool syncExpr = curvesChanged && (hadExpr || hasExpr);
          // bug-live-shape: a new pitch (a retune) or pitch curve is glided onto, not stepped to (a drag that edits a
          // sounding note sends a stream of these).
          if (retune || syncPitch) swapGlide(out, s, *n, retune, now);
          if (syncGain) curveSync(out, s, CurveKind::Gain, CurveSync::Step, now);
          if (syncExpr) {  // VP.10b: steps to the new curves' values (the voice's param ramps smooth them)
            curveSync(out, s, CurveKind::Pressure, CurveSync::Step, now);
            curveSync(out, s, CurveKind::Timbre, CurveSync::Step, now);
          }
          if (syncPitch || syncGain || syncExpr) ++stats_.curveResyncs;
          if (s.anyCurve()) nextCurve = std::min(nextCurve, nextCurveTick(*next, k, s));
          dst.heap[kept++] = s;
          ++stats_.keptOnSwap;
          continue;
        }
      }
      emitOff(j, s, 0);
      ++stats_.stoppedOnSwap;
    }
    dst.heapSize = kept;
    dst.nextCurve = nextCurve;
    std::make_heap(dst.heap, dst.heap + kept, [](const Sounding& a, const Sounding& b) noexcept {
      return a.off != b.off ? a.off > b.off : laterOrder(a.order, b.order);
    });
  };

  // GR.4: a track's clock takes the new image's warp before its sounding notes are carried (their offs and curve
  // ticks are recomputed through it).
  auto setClock = [&](TrackClock& c, uint32_t j) noexcept {
    c = TrackClock{};
    if (next != nullptr && next->hasNoteWarps()) {
      c.warp = next->noteWarp(j);
      c.bar = next->noteWarp(j, WarpFollow::Bar);  // GL.1
      c.beat = next->noteWarp(j, WarpFollow::Beat);
    }
  };
  if (identity) {
    for (uint32_t k = 0; k < newN; ++k) {
      setClock(tracks_[k].clock, k);
      carry(tracks_[k], k, tracks_[k], k);
    }
  } else {
    // Sounding notes follow their track id into the other heap pool.
    const uint32_t side = heapPoolSide_ ^ 1u;
    for (uint32_t j = 0; j < cfg_.maxTracks; ++j) {
      TrackState& d = scratchTracks_[j];
      d = TrackState{};
      d.heap = heapPool_[side].data() + static_cast<size_t>(j) * cap;
      d.cur.nextOn = kNever;
    }
    std::vector<uint8_t>& matched = matchedScratch_;
    std::fill(matched.begin(), matched.end(), uint8_t{0});
    for (uint32_t j = 0; j < newN; ++j) {
      const uint32_t id = next->tracks()[j].id;
      scratchTracks_[j].id = id;
      setClock(scratchTracks_[j].clock, j);
      for (uint32_t i = 0; i < oldN; ++i) {
        if (matched[i] || tracks_[i].id != id) continue;
        matched[i] = 1;
        scratchTracks_[j].order = tracks_[i].order;
        carry(tracks_[i], i, scratchTracks_[j], j);
        break;
      }
    }
    for (uint32_t i = 0; i < oldN; ++i) {  // tracks that disappeared: offs in their old slot (ids are unique)
      if (matched[i]) continue;
      for (uint32_t h = 0; h < tracks_[i].heapSize; ++h) {
        emitOff(i, tracks_[i].heap[h], 0);
        ++stats_.orphanedNotes;
      }
    }
    tracks_.swap(scratchTracks_);
    heapPoolSide_ = side;
  }
  seq_ = next;
  seqCurves_ = next != nullptr && next->hasCurves();
  seqWarped_ = next != nullptr && next->hasNoteWarps();
  numTracks_ = newN;
  for (uint32_t k = newN; k < cfg_.maxTracks; ++k) {
    tracks_[k].heapSize = 0;
    tracks_[k].clock = TrackClock{};
    tracks_[k].cur = Cursor{};
    tracks_[k].cur.nextOn = kNever;
    tracks_[k].nextCurve = kNever;
    next_[k] = kNever;
  }
  seekAll(now);
  minNextDirty_ = true;
  ++stats_.sequenceSwaps;
}

// ---- Audio thread: the cursor ------------------------------------------------------------------------------------

void Timeline::setupPass0(Cursor& c) noexcept {  // RT-safe
  const SequenceImage::Clip& cl = seq_->clips()[c.clip];
  c.pass = 0;
  c.passStart = cl.start;
  c.passContent = cl.content0;
  c.passEnd = cl.firstPassEnd;
  c.note = cl.pass0Begin;
  c.noteEnd = cl.pass0End;
}

template <bool Warped>
void Timeline::computeNextOn(Cursor& c, TrackClock& k) noexcept {  // RT-safe; O(clips skipped), each pass at most once
  const auto clips = seq_->clips();
  const auto notes = seq_->notes();
  while (c.clip < c.clipEnd) {
    const SequenceImage::Clip& cl = clips[c.clip];
    if (c.note < c.noteEnd) {
      const Ticks t = c.passStart + (notes[c.note].start - c.passContent);
      if (t < c.passEnd) {
        if constexpr (Warped) {
          c.nextOnU = t;
          c.nextOn = k.warp.fwd(t, k.on);  // GR.4: the song tick it plays at
        } else {
          (void)k;
          c.nextOn = t;
        }
        return;
      }
    }
    // This pass is over. The next loop pass, if it has notes (otherwise every later pass is empty too).
    if (cl.loopLen > 0 && c.passEnd < cl.end && cl.loopBegin < cl.loopEnd) {
      ++c.pass;
      c.passStart = c.passEnd;
      c.passContent = cl.loopStart;
      c.passEnd = std::min(c.passStart + cl.loopLen, cl.end);
      c.note = cl.loopBegin;
      c.noteEnd = cl.loopEnd;
      continue;
    }
    if (++c.clip < c.clipEnd) setupPass0(c);
  }
  c.nextOn = kNever;
  c.nextOnU = kNever;
}

void Timeline::seek(uint32_t track, Ticks songTick) noexcept {  // RT-safe; O(log clips + log notes)
  TrackState& ts = tracks_[track];
  Cursor& c = ts.cur;
  c = Cursor{};
  c.nextOn = kNever;
  if (seq_ == nullptr || track >= seq_->numTracks()) return;
  // GR.4: the first note with R(u) >= songTick is the first with u >= inv(songTick) (R monotone).
  const bool warped = !ts.clock.warp.identity();
  const Ticks t = warped ? ts.clock.warp.inv(songTick, ts.clock.on) : songTick;
  const SequenceImage::Track& tr = seq_->tracks()[track];
  const auto clips = seq_->clips();
  const auto notes = seq_->notes();
  // The first clip ending after t (clips are sorted and disjoint, so their ends are sorted too).
  const auto* cb = clips.data() + tr.clipBegin;
  const auto* ce = clips.data() + tr.clipEnd;
  const auto* it = std::upper_bound(cb, ce, t, [](Ticks v, const SequenceImage::Clip& cl) noexcept { return v < cl.end; });
  c.clip = static_cast<uint32_t>(it - clips.data());
  c.clipEnd = tr.clipEnd;
  if (c.clip >= c.clipEnd) return;
  const SequenceImage::Clip& cl = clips[c.clip];
  auto firstAtOrAfter = [&](uint32_t lo, uint32_t hi, Ticks content) noexcept {
    return static_cast<uint32_t>(std::lower_bound(notes.data() + lo, notes.data() + hi, content,
                                                  [](const SequenceImage::Note& n, Ticks v) noexcept {
                                                    return n.start < v;
                                                  }) -
                                 notes.data());
  };
  setupPass0(c);
  if (t > cl.start) {
    if (cl.loopLen == 0 || t < cl.firstPassEnd) {
      c.note = firstAtOrAfter(cl.pass0Begin, cl.pass0End, cl.content0 + (t - cl.start));
    } else {
      const Ticks o = t - cl.firstPassEnd;
      const Ticks k = o / cl.loopLen;
      c.pass = 1 + k;
      c.passStart = cl.firstPassEnd + k * cl.loopLen;
      c.passContent = cl.loopStart;
      c.passEnd = std::min(c.passStart + cl.loopLen, cl.end);
      c.note = firstAtOrAfter(cl.loopBegin, cl.loopEnd, cl.loopStart + (o - k * cl.loopLen));
      c.noteEnd = cl.loopEnd;
    }
  }
  if (warped) computeNextOn<true>(c, ts.clock);
  else computeNextOn<false>(c, ts.clock);
}

void Timeline::seekAll(Ticks t) noexcept {  // RT-safe
  for (uint32_t k = 0; k < numTracks_; ++k) {
    seek(k, t);
    refreshNext(k);
  }
}

// T7.3 (Q278; timeline.h "Chase"): the notes of the pass under `t` that started before it and still sound there
// start at `frame` (song sample `sample`), each a fresh note-on with its pitch and gain read from its curves at t.
// Out of line and only called where the playhead jumped. O(log clips + (found + 1) · log notes) per track.
__declspec(noinline) void Timeline::chase(uint32_t track, Ticks t, uint32_t frame, SampleTime sample) noexcept {  // RT-safe
  const SequenceImage::Track& tr = seq_->tracks()[track];
  TrackState& ts = tracks_[track];
  const TrackClock& clock = ts.clock;
  // GR.4: the notes that began before song tick t and end after it, found in the unwarped frame: u_on < inv(t) iff
  // R(u_on) < t. (A note whose unwarped end is inv(t) itself while its warped end lies past t (t inside an expanded
  // tick) is not chased: it would sound for less than one unwarped tick.)
  const Ticks songT = t;
  if (!clock.warp.identity()) t = clock.warp.inv(t, clock.curve);
  const auto clips = seq_->clips();
  const auto* cb = clips.data() + tr.clipBegin;
  const auto* ce = clips.data() + tr.clipEnd;
  const auto* it = std::upper_bound(cb, ce, t, [](Ticks v, const SequenceImage::Clip& cl) noexcept { return v < cl.end; });
  if (it == ce || it->start >= t) return;  // no clip under t, or it starts here: nothing began earlier
  const SequenceImage::Clip& cl = *it;
  int64_t pass = 0;
  Ticks passStart = cl.start, passContent = cl.content0, passEnd = cl.firstPassEnd;
  uint32_t lo = cl.pass0Begin, hi = cl.pass0End;
  if (cl.loopLen != 0 && t >= cl.firstPassEnd) {
    const Ticks k = (t - cl.firstPassEnd) / cl.loopLen;
    pass = 1 + k;
    passStart = cl.firstPassEnd + k * cl.loopLen;
    passContent = cl.loopStart;
    passEnd = std::min(passStart + cl.loopLen, cl.end);
    lo = cl.loopBegin;
    hi = cl.loopEnd;
  }
  const uint32_t firstInstance = nextInstance_;
  uint32_t curved = 0;
  const uint32_t found = seq_->covering(cl, lo, hi, passContent + (t - passStart), chaseScratch_.data(),
                                        static_cast<uint32_t>(chaseScratch_.size()));
  const auto notes = seq_->notes();
  const TempoMap& tm = tempo_->tempo();
  for (uint32_t i = 0; i < found; ++i) {
    const SequenceImage::Note& n = notes[chaseScratch_[i]];
    const Ticks on = passStart + (n.start - passContent);  // unwarped (Sounding::on)
    const Ticks off = clock.song(std::min(on + n.length, passEnd));
    if (off <= songT || tm.ticksToSamples(off, cfg_.sampleRate) <= sample) continue;  // over within this sample
    const NoteRandom r = noteRandom(seq_->seed() ^ (playbackPass_ * 0x9E3779B97F4A7C15ull), n.id, pass);
    if (!(r.chance < n.chance)) {
      ++stats_.chanceSkips;
      continue;
    }
    if ((eventCount_[track] + 2 + ts.heapSize > cfg_.maxEventsPerTrack && !roomForNoteOn(track, ts.heapSize)) ||
        ts.heapSize >= cfg_.maxSoundingPerTrack) {
      ++stats_.droppedNoteOns;
      continue;
    }
    const float vel = std::clamp(n.velocity + r.velocity * n.velocityRange, 1.0f, 127.0f) * (1.0f / 127.0f);
    NoteEvent e = noteOn(frame, nextInstance_, n.hz, vel);
    setIdentity(e, n);
    const float release = std::clamp(n.releaseVelocity, 0.0f, 127.0f) * (1.0f / 127.0f);
    const SequenceImage::NoteCurves nc = seq_->curvesOf(n);
    const Sounding s{off, static_cast<uint32_t>(ts.order++), nextInstance_, on, on - n.start, n.id, n.hz, release, nc.begin,
                     {nc.pitchCount, nc.gainCount, nc.pressureCount, nc.timbreCount}, {}};
    if (!nc.any()) {
      pushEvent(track, e);
      heapPush(ts, s);
    } else {
      startCurvedNote(track, e, s, frame, sample, songT);
      ++curved;
    }
    ++stats_.noteOns;
    ++stats_.chasedNotes;
    if (noteLog_ != nullptr) [[unlikely]] noteLog_->push_back({nextInstance_, n.id});  // AP.7: offline only
    if (++nextInstance_ >= 0x80000000u) nextInstance_ = 1;  // AP.1: note-stage ids above
  }
  // T7.7: a chased voice that landed in a synced unison becomes a clone of its keeper (both started at this frame
  // from reset state, at the unison's gains: the copy removes what their pitch paths' rounding left).
  if (curved != 0) {
    const CurveOut o{seq_, &clock, track, frame, ts.heapSize, sample};
    for (uint32_t i = 0; i < ts.heapSize; ++i) {
      const Sounding& s = ts.heap[i];
      if (s.cnt[1] == 0 || s.instance - firstInstance >= nextInstance_ - firstInstance) continue;
      const SyncAt sy = syncAt(*seq_, s);
      if (sy.key == 0 || sy.copy == 0) continue;
      const uint32_t src = instanceOf(o, sy.copy);
      if (src != 0 && src != s.instance && pushCurveEvent(o, noteSync(frame, s.instance, src))) ++stats_.syncEvents;
    }
  }
  refreshNext(track);
}

void Timeline::chaseAll(Ticks t, uint32_t frame) noexcept {  // RT-safe
  if (seq_ == nullptr) return;
  for (uint32_t k = 0; k < numTracks_; ++k) chase(k, t, frame, pos_);
}

// ---- Audio thread: events ---------------------------------------------------------------------------------------

namespace {
struct LaterOff {
  template <class S>
  bool operator()(const S& a, const S& b) const noexcept {
    return a.off != b.off ? a.off > b.off : static_cast<int32_t>(a.order - b.order) > 0;  // (Timeline::laterOrder)
  }
};
}  // namespace

void Timeline::heapPush(TrackState& t, const Sounding& s) noexcept {  // RT-safe
  t.heap[t.heapSize++] = s;
  std::push_heap(t.heap, t.heap + t.heapSize, LaterOff{});
}

Timeline::Sounding Timeline::heapPop(TrackState& t) noexcept {  // RT-safe
  std::pop_heap(t.heap, t.heap + t.heapSize, LaterOff{});
  return t.heap[--t.heapSize];
}

void Timeline::refreshNext(uint32_t track) noexcept {  // RT-safe
  const TrackState& t = tracks_[track];
  next_[track] = std::min(std::min(t.cur.nextOn, t.heapSize != 0 ? t.heap[0].off : kNever), t.nextCurve);
  minNextDirty_ = true;
}

// ---- Audio thread: note curves (T7.1) ----------------------------------------------------------------------------

Ticks Timeline::nextCurveTick(const SequenceImage& image, const TrackClock& k, const Sounding& s) const noexcept {  // RT-safe
  const CurvePoint* p = image.curves().data() + s.curve;
  Ticks t = kNever;
  uint32_t o = 1;
  for (uint32_t i = 0; i < kCurveKinds; ++i) {
    const auto kind = static_cast<CurveKind>(i);
    const uint16_t c = s.count(kind), nx = s.next(kind);
    if (nx < c) t = std::min(t, p[o + nx].tick + s.shift);
    o += c;
  }
  return t == kNever ? kNever : k.song(t);  // GR.4: R is monotone, so R(min) = min(R)
}

double Timeline::TrackClock::unwarp(double y) const noexcept {  // RT-safe
  if (warp.identity()) return y;
  const pq::WarpSegment g = warp.segmentAtY(static_cast<Ticks>(std::floor(y)), curve);
  if (g.identity()) return y;
  return static_cast<double>(g.x0) + (y - static_cast<double>(g.y0)) * static_cast<double>(g.dx) / static_cast<double>(g.dy);
}

float Timeline::curveLocate(const SequenceImage& image, const TrackClock& k, Sounding& s, CurveKind kind, Ticks at,
                            SampleTime sample) const noexcept {  // RT-safe
  const std::span<const CurvePoint> curve{image.curves().data() + s.curve + s.offset(kind), s.count(kind)};
  const float empty = kCurveEmpty[static_cast<uint32_t>(kind)];
  uint32_t after = 0;
  // GR.4: the points that play at or before song tick `at` are those whose unwarped tick is <= lastAt(at).
  const Ticks cut = k.lastAt(at) - s.shift;
  float v = SequenceImage::curveValue(curve, cut, empty, &after);  // O(log points)
  s.next(kind) = static_cast<uint16_t>(after);
  if (!k.warp.identity()) {
    // Several unwarped ticks may play at `at` (a compressed piece): the value is the last point among them (the one
    // the playhead is on), else the curve where the first of them is (the playhead's own position).
    const Ticks first = k.warp.inv(at, k.curve) - s.shift;
    if (first < cut) {
      if (after > 0 && curve[after - 1].tick >= first) v = curve[after - 1].value;
      else v = SequenceImage::curveValue(curve, first, empty);
    }
  }
  if (sample != INT64_MIN && !curve.empty())
    v = SequenceImage::curveValueAt(
        curve, k.unwarp(tempo_->tempo().samplesToTicks(sample, cfg_.sampleRate)) - static_cast<double>(s.shift), empty);
  return v;
}

bool Timeline::pushCurveEvent(const CurveOut& o, const NoteEvent& e) noexcept {  // RT-safe
  // Room stays for every pending note-off (as for note-ons).
  if (eventCount_[o.track] + o.pendingOffs >= cfg_.maxEventsPerTrack || !pushEvent(o.track, e)) {
    ++stats_.droppedCurveEvents;
    return false;
  }
  ++stats_.curveEvents;
  return true;
}

void Timeline::curveRamp(const CurveOut& o, const Sounding& s, CurveKind kind, float value) noexcept {  // RT-safe
  const uint32_t next = s.next(kind);
  if (next >= s.count(kind)) return;
  const CurvePoint& p = o.image->curves()[s.curve + s.offset(kind) + next];
  if (std::bit_cast<uint32_t>(p.value) == std::bit_cast<uint32_t>(value)) return;  // flat: nothing moves
  const SampleTime d = tempo_->tempo().ticksToSamples(o.clock->song(p.tick + s.shift), cfg_.sampleRate) - o.sample;
  const auto ramp = static_cast<uint32_t>(std::clamp<SampleTime>(d, 0, 0xFFFFFFFFll));
  pushCurveEvent(o, curveEvent(kind, o.frame, s, p.value, ramp));
}

NoteEvent Timeline::curveEvent(CurveKind kind, uint32_t frame, const Sounding& s, float value,
                               uint32_t ramp) noexcept {  // RT-safe
  switch (kind) {
    case CurveKind::Pitch: return notePitch(frame, s.instance, curveHz(s.hz, value), ramp);
    case CurveKind::Gain: return noteGain(frame, s.instance, value, ramp);
    case CurveKind::Pressure: return noteExpression(NoteEventKind::Pressure, frame, s.instance, value, ramp);
    default: return noteExpression(NoteEventKind::Timbre, frame, s.instance, value, ramp);
  }
}

Timeline::SyncAt Timeline::syncAt(const SequenceImage& image, const Sounding& s) const noexcept {  // RT-safe
  if (s.nxt[1] == 0) return {};
  const CurvePoint* p = image.curves().data() + s.curve + 1 + s.cnt[0] + (s.nxt[1] - 1u);
  SyncAt out;
  out.key = p->sync;
  if (s.nxt[1] >= 2 && p[-1].tick == p->tick) out.copy = p[-1].sync;
  return out;
}

uint32_t Timeline::instanceOf(const CurveOut& o, uint32_t noteId) const noexcept {  // RT-safe
  const Sounding* heap = o.heap != nullptr ? o.heap : tracks_[o.track].heap;
  const uint32_t n = o.heap != nullptr ? o.heapSize : tracks_[o.track].heapSize;
  uint32_t best = 0;
  uint32_t order = 0;
  for (uint32_t i = 0; i < n; ++i)
    if (heap[i].noteId == noteId && (best == 0 || laterOrder(heap[i].order, order))) {
      best = heap[i].instance;
      order = heap[i].order;
    }
  return best;
}

void Timeline::curveSync(const CurveOut& o, Sounding& s, CurveKind kind, CurveSync mode, Ticks at) noexcept {  // RT-safe
  if (s.count(kind) == 0 && mode != CurveSync::Step) return;
  bool step = mode == CurveSync::Step;
  uint32_t arriving = 0;
  if (mode == CurveSync::Breakpoint)  // the value the running ramp ends on
    arriving = std::bit_cast<uint32_t>(o.image->curves()[s.curve + s.offset(kind) + s.next(kind)].value);
  const float value = curveLocate(*o.image, *o.clock, s, kind, at, mode == CurveSync::Breakpoint ? INT64_MIN : o.sample);
  if (mode == CurveSync::Breakpoint) step = std::bit_cast<uint32_t>(value) != arriving;  // a jump
  if (kind == CurveKind::Gain && mode != CurveSync::Resume) {
    // T7.7 (timeline.h "Synced unisons"): the step onto this point happens with the Syncs of its key, or not at all.
    if (const SyncAt sy = syncAt(*o.image, s); sy.key != 0) {
      const uint32_t key = sy.key == s.noteId ? s.instance : instanceOf(o, sy.key);
      if (key != 0) {
        if (sy.copy != 0 && key != s.instance && pushCurveEvent(o, noteSync(o.frame, s.instance, key)))
          ++stats_.syncEvents;
        pushCurveEvent(o, noteGainIfSynced(o.frame, s.instance, value, key));
      }
      step = false;
    }
  }
  if (step) pushCurveEvent(o, curveEvent(kind, o.frame, s, value, 0));
  curveRamp(o, s, kind, value);
}

__declspec(noinline) void Timeline::swapGlide(const CurveOut& o, Sounding& s, const SequenceImage::Note& n, bool retune,
                                              Ticks at) noexcept {  // RT-safe
  // The glide's frames: kSwapGlideSeconds, inside this block (the curve's own ramp follows as an event of the block,
  // so no note needs state for it), and no further than the curve's next point (the playback takes over there).
  const uint32_t room = blockFrames_ > 1 ? blockFrames_ - 1 : 0;
  SampleTime g = std::min<SampleTime>(static_cast<SampleTime>(cfg_.sampleRate * kSwapGlideSeconds), room);
  (void)curveLocate(*o.image, *o.clock, s, CurveKind::Pitch, at, INT64_MIN);  // the cursor: pitchNext = the first point after `at`
  const bool point = s.nxt[0] < s.cnt[0];
  SampleTime toNext = INT64_MAX;
  if (point) {
    const CurvePoint& p = o.image->curves()[s.curve + 1 + s.nxt[0]];
    toNext = tempo_->tempo().ticksToSamples(o.clock->song(p.tick + s.shift), cfg_.sampleRate) - o.sample;
  }
  g = std::clamp<SampleTime>(std::min(g, toNext), 0, g);
  // The follow-up waits for the block's end (deferred_: the track's events must stay in frame order); none left: the
  // step of before.
  if (point && g < toNext && deferredCount_ >= kMaxDeferred) g = 0;
  // Where the new curve is when the glide ends (the note's own Hz without a curve).
  const float cents =
      s.cnt[0] != 0
          ? SequenceImage::curveValueAt(o.image->pitchCurve(n),
                                        o.clock->unwarp(tempo_->tempo().samplesToTicks(o.sample + g, cfg_.sampleRate)) - static_cast<double>(s.shift), 0.0f)
          : 0.0f;
  const float hz = cents != 0.0f ? curveHz(n.hz, cents) : n.hz;
  NoteEvent e = notePitch(o.frame, s.instance, hz, static_cast<uint32_t>(g));
  if (retune) {  // the identity moves at once, the Hz glides
    e.flags = kNoteEventRetune;
    setIdentity(e, n);
    if (pushEvent(o.track, e)) ++stats_.retunedOnSwap;
    s.hz = n.hz;
  } else {
    pushCurveEvent(o, e);
  }
  // From the glide's end on, the curve's own ramp to its next point (when that is later: else the playback's
  // breakpoint at it continues). At frame 0 (no glide) it goes out now, after the step.
  if (!point || g >= toNext) return;
  if (g == 0) {
    curveRamp(o, s, CurveKind::Pitch, cents);
    return;
  }
  const CurvePoint& p = o.image->curves()[s.curve + 1 + s.nxt[0]];
  if (std::bit_cast<uint32_t>(p.value) == std::bit_cast<uint32_t>(cents)) return;  // flat from there: the glide holds it
  const SampleTime d = tempo_->tempo().ticksToSamples(o.clock->song(p.tick + s.shift), cfg_.sampleRate) - (o.sample + g);
  deferred_[deferredCount_++] = {o.track, notePitch(o.frame + static_cast<uint32_t>(g), s.instance, curveHz(s.hz, p.value),
                                                    static_cast<uint32_t>(std::clamp<SampleTime>(d, 0, 0xFFFFFFFFll)))};
}

void Timeline::insertDeferred() noexcept {  // RT-safe
  for (uint32_t i = 0; i < deferredCount_; ++i) {
    const Deferred& df = deferred_[i];
    uint32_t& n = eventCount_[df.track];
    if (n >= cfg_.maxEventsPerTrack) {  // (the voice holds the glide's end until the next breakpoint: it heals there)
      ++stats_.droppedCurveEvents;
      continue;
    }
    NoteEvent* ev = events_.data() + static_cast<size_t>(df.track) * cfg_.maxEventsPerTrack;
    uint32_t at = n;
    while (at > 0 && ev[at - 1].frame > df.e.frame) {  // after every event of its frame or earlier
      ev[at] = ev[at - 1];
      --at;
    }
    ev[at] = df.e;
    ++n;
    anyEvents_ = true;
    ++stats_.curveEvents;
  }
  deferredCount_ = 0;
}

// Out of line (as playCurves): the sequencer's loop over notes without curves stays as small as it was.
__declspec(noinline) void Timeline::startCurvedNote(uint32_t track, NoteEvent e, Sounding s, uint32_t frame,
                                                    SampleTime sample, Ticks at) noexcept {  // RT-safe
  TrackState& tr = tracks_[track];
  const TrackClock& k = tr.clock;
  const float cents = curveLocate(*seq_, k, s, CurveKind::Pitch, at), gain = curveLocate(*seq_, k, s, CurveKind::Gain, at);
  if (cents != 0.0f) e.hz = curveHz(s.hz, cents);
  e.gain = gain;
  pushEvent(track, e);
  const CurveOut o{seq_, &k, track, frame, tr.heapSize + 1, sample};  // + 1: this note's own off
  curveRamp(o, s, CurveKind::Pitch, cents);
  curveRamp(o, s, CurveKind::Gain, gain);
  if (s.anyExpression()) {  // VP.10b: the note-on carries no expression: a step to the curve's value right after it
    for (const CurveKind ck : {CurveKind::Pressure, CurveKind::Timbre}) {
      if (s.count(ck) == 0) continue;
      const float v = curveLocate(*seq_, k, s, ck, at);
      if (std::bit_cast<uint32_t>(v) != std::bit_cast<uint32_t>(kCurveEmpty[static_cast<uint32_t>(ck)]))
        pushCurveEvent(o, curveEvent(ck, frame, s, v, 0));
      curveRamp(o, s, ck, v);
    }
  }
  tr.nextCurve = std::min(tr.nextCurve, nextCurveTick(*seq_, k, s));
  heapPush(tr, s);
}

__declspec(noinline) void Timeline::playCurves(uint32_t track, Ticks at, uint32_t frame, SampleTime sample,
                                               CurveSync mode) noexcept {  // RT-safe
  TrackState& tr = tracks_[track];
  const CurvePoint* curves = seq_->curves().data();
  const CurveOut o{seq_, &tr.clock, track, frame, tr.heapSize, sample};
  const Ticks cut = tr.clock.lastAt(at);  // GR.4: a point plays at or before `at` iff its unwarped tick <= cut
  Ticks mn = kNever;
  for (uint32_t i = 0; i < tr.heapSize; ++i) {
    Sounding& s = tr.heap[i];  // the cursor is not part of the heap order
    if (!s.anyCurve()) continue;
    const CurvePoint* p = curves + s.curve + 1;
    if (s.nxt[0] < s.cnt[0] && p[s.nxt[0]].tick + s.shift <= cut) curveSync(o, s, CurveKind::Pitch, mode, at);
    if (s.nxt[1] < s.cnt[1] && p[s.cnt[0] + s.nxt[1]].tick + s.shift <= cut) curveSync(o, s, CurveKind::Gain, mode, at);
    if (s.anyExpression()) {  // VP.10b
      const CurvePoint* q = p + s.cnt[0] + s.cnt[1];
      if (s.nxt[2] < s.cnt[2] && q[s.nxt[2]].tick + s.shift <= cut)
        curveSync(o, s, CurveKind::Pressure, mode, at);
      if (s.nxt[3] < s.cnt[3] && q[s.cnt[2] + s.nxt[3]].tick + s.shift <= cut)
        curveSync(o, s, CurveKind::Timbre, mode, at);
    }
    mn = std::min(mn, nextCurveTick(*seq_, tr.clock, s));
  }
  tr.nextCurve = mn;
}

void Timeline::resyncCurvesToTempo() noexcept {  // RT-safe
  const Ticks now = resolveTick();
  for (uint32_t k = 0; k < numTracks_; ++k) {
    TrackState& tr = tracks_[k];
    if (tr.nextCurve == kNever) continue;
    for (uint32_t i = 0; i < tr.heapSize; ++i) {
      Sounding& s = tr.heap[i];
      if (!s.anyCurve()) continue;
      const CurveOut o{seq_, &tr.clock, k, 0, tr.heapSize, pos_};
      for (uint32_t c = 0; c < kCurveKinds; ++c) curveSync(o, s, static_cast<CurveKind>(c), CurveSync::Resume, now);
      ++stats_.curveResyncs;
    }
    refreshNext(k);
  }
}

__declspec(noinline) bool Timeline::roomForNoteOn(uint32_t track, uint32_t sounding) noexcept {  // RT-safe
  const uint32_t cap = cfg_.maxEventsPerTrack;
  uint32_t& n = eventCount_[track];
  if (n + 2 + sounding <= cap) return true;
  const uint32_t need = n + 2 + sounding - cap;
  NoteEvent* ev = events_.data() + static_cast<size_t>(track) * cap;
  auto plain = [](const NoteEvent& e) noexcept {
    return (e.kind == NoteEventKind::Pitch || e.kind == NoteEventKind::Gain || e.kind == NoteEventKind::Pressure ||
            e.kind == NoteEventKind::Timbre) && e.flags == 0;
  };
  // The `need` newest plain curve events lie in [first, n); every plain one there goes.
  uint32_t first = n, found = 0;
  for (uint32_t i = n; i-- > 0 && found < need;)
    if (plain(ev[i])) {
      ++found;
      first = i;
    }
  if (found < need) return false;
  uint32_t w = first;
  for (uint32_t i = first; i < n; ++i)
    if (!plain(ev[i])) ev[w++] = ev[i];
  n = w;
  stats_.droppedCurveEvents += need;
  return true;
}

bool Timeline::pushEvent(uint32_t track, const NoteEvent& e) noexcept {  // RT-safe
  uint32_t& n = eventCount_[track];
  if (n >= cfg_.maxEventsPerTrack) return false;
  events_.data()[static_cast<size_t>(track) * cfg_.maxEventsPerTrack + n] = e;
  ++n;
  anyEvents_ = true;
  return true;
}

void Timeline::emitOff(uint32_t track, const Sounding& s, uint32_t frame) noexcept {  // RT-safe
  if (pushEvent(track, noteOff(frame, s.instance, s.releaseVelocity))) ++stats_.noteOffs;
}

void Timeline::setIdentity(NoteEvent& e, const SequenceImage::Note& n) noexcept {  // RT-safe
  e.ratio = n.ratio;
  e.harmonic = n.harmonic;
  e.noteDegree = n.keyDegree;
  e.key = n.key;
  e.unisonCount = n.unisonCount;  // T7.3
  e.unisonIndex = n.unisonIndex;
  if (n.pitch.tuning != 0) {  // T2.6: a note following a tuning signal (T2.6-fix3: which node, and how)
    e.tuning = static_cast<float>(n.pitch.node);
    if (n.pitch.kind == PitchFollowKind::Degree) {
      e.degree = static_cast<float>(n.pitch.degree);
      e.equave = static_cast<float>(n.pitch.equave);
    }
  }
}

Ticks Timeline::offTick(Ticks on, Ticks off) const noexcept {  // RT-safe
  const TempoMap& tm = tempo_->tempo();
  const double sr = cfg_.sampleRate;
  if (tm.ticksToSamples(off, sr) > tm.ticksToSamples(on, sr)) return off;  // the common case: one conversion each
  return std::max(off, tm.firstTickAtOrAfterSample(tm.ticksToSamples(on, sr) + 1, sr));
}

void Timeline::releaseAll(uint32_t frame) noexcept {  // RT-safe
  clips_->releaseAll(frame);  // T5.4: sounding clips fade out from `frame`
  for (uint32_t k = 0; k < cfg_.maxTracks; ++k) releaseTrack(k, frame);
}

void Timeline::releaseTrack(uint32_t k, uint32_t frame) noexcept {  // RT-safe
  TrackState& t = tracks_[k];
  while (t.heapSize != 0) emitOff(k, heapPop(t), frame);
  t.nextCurve = kNever;
  next_[k] = t.cur.nextOn;
  minNextDirty_ = true;
}

template <bool Curves, bool Warped>
void Timeline::playTrackImpl(uint32_t track, uint32_t frame, SampleTime s0, uint32_t len, Ticks t0,
                             Ticks t1) noexcept {  // RT-safe
  TrackState& tr = tracks_[track];
  Cursor& c = tr.cur;
  const auto notes = seq_->notes();
  const TempoMap& tm = tempo_->tempo();
  const double sr = cfg_.sampleRate;
  const uint32_t cap = cfg_.maxEventsPerTrack;
  const uint32_t maxSounding = cfg_.maxSoundingPerTrack;
  auto frameOf = [&](Ticks t) noexcept {
    const SampleTime d = tm.ticksToSamples(std::max(t, t0), sr) - s0;
    return frame + static_cast<uint32_t>(std::clamp<SampleTime>(d, 0, static_cast<SampleTime>(len) - 1));
  };
  // Note-ons looked at (played, skipped or dropped) in this call; past the limit the rest of the range is skipped
  // by a seek, so a pathological pile of notes in one block costs bounded time.
  uint32_t looked = 0;
  const uint32_t lookLimit = 4 * cap;
  bool collapsed = false;  // T7.1: the breakpoint limit was hit (see "Note curves" in timeline.h)
  for (;;) {
    const Ticks on = c.nextOn;
    const Ticks off = tr.heapSize != 0 ? tr.heap[0].off : kNever;
    // T7.1: the track's next breakpoint (an image without curves has none: nextCurve is kNever).
    const Ticks cv = Curves && !collapsed ? tr.nextCurve : kNever;
    if (off <= on && off <= cv) {  // offs first at equal ticks
      if (off >= t1) break;
      emitOff(track, heapPop(tr), frameOf(off));
      continue;
    }
    if constexpr (Curves) {
      if (cv <= on) {  // then the breakpoints of sounding notes, then ons
        if (cv >= t1) break;
        if (++looked > lookLimit) {  // too many in one block: one step per note at the block's last tick (below)
          ++stats_.curveCollapses;
          collapsed = true;
          continue;
        }
        const uint32_t f = frameOf(cv);
        playCurves(track, cv, f, s0 + (f - frame), CurveSync::Breakpoint);
        continue;
      }
    }
    if (on >= t1) break;
    if (++looked > lookLimit) {
      ++stats_.droppedNoteOns;
      seek(track, t1);  // nextOn ≥ t1 now: only note-offs remain in this range
      continue;
    }
    const SequenceImage::Note& n = notes[c.note];
    const NoteRandom r = noteRandom(seq_->seed() ^ (playbackPass_ * 0x9E3779B97F4A7C15ull), n.id, c.pass);
    if (!(r.chance < n.chance)) {
      ++stats_.chanceSkips;
    } else if (eventCount_[track] + 2 + tr.heapSize > cap && !roomForNoteOn(track, tr.heapSize)) {
      // keep room for every pending note-off (T7.16b: curve events of the block make room first)
      ++stats_.droppedNoteOns;
    } else {
      const uint32_t f = frameOf(on);
      // GR.4: the occurrence's unwarped ticks (Sounding::on, shift; its pass end) and its song-tick note-off.
      const Ticks onU = Warped ? c.nextOnU : on;
      const Ticks offU = std::min(onU + n.length, c.passEnd);
      const Ticks offSong = Warped ? tr.clock.warp.fwd(offU, tr.clock.off) : offU;
      if (tr.heapSize >= maxSounding) {  // cut the earliest-ending note to make room
        emitOff(track, heapPop(tr), f);
        ++stats_.earlyOffs;
      }
      const float vel = std::clamp(n.velocity + r.velocity * n.velocityRange, 1.0f, 127.0f) * (1.0f / 127.0f);
      NoteEvent e = noteOn(f, nextInstance_, n.hz, vel);
      setIdentity(e, n);
      // T7.1: a note with curves takes its own (out-of-line) path. T7.3: the plain note is pushed BEFORE its off tick
      // is computed, as before curves existed — computing it first kept the 56-byte event alive across the tempo-map
      // calls and cost every note-on ~2.5 ns (bench busy/16ths x64).
      bool curved = false;
      if constexpr (Curves) {
        const SequenceImage::NoteCurves nc = seq_->curvesOf(n);
        if (nc.any()) [[unlikely]] {
          curved = true;
          startCurvedNote(track, e,
                          Sounding{offTick(on, offSong), static_cast<uint32_t>(tr.order++),
                                   nextInstance_, onU, onU - n.start, n.id, n.hz, std::clamp(n.releaseVelocity, 0.0f, 127.0f) * (1.0f / 127.0f),
                                   nc.begin, {nc.pitchCount, nc.gainCount, nc.pressureCount, nc.timbreCount}, {}},
                          f, s0 + (f - frame), on);
        }
      }
      if (!curved) {
        pushEvent(track, e);
        heapPush(tr, Sounding{offTick(on, offSong), static_cast<uint32_t>(tr.order++),
                              nextInstance_, onU, onU - n.start, n.id, n.hz, std::clamp(n.releaseVelocity, 0.0f, 127.0f) * (1.0f / 127.0f), 0, {}, {}});
      }
      ++stats_.noteOns;
      if (noteLog_ != nullptr) [[unlikely]] noteLog_->push_back({nextInstance_, n.id});  // AP.7: offline only
      if (++nextInstance_ >= 0x80000000u) nextInstance_ = 1;  // T6.4 + AP.1: stage notes (0x80…0xDF), live (0xE…), auditions (0xF…) above
    }
    ++c.note;
    computeNextOn<Warped>(c, tr.clock);
  }
  if (collapsed) {  // after every other event of the range: this is its last frame
    const uint32_t f = frameOf(t1 - 1);
    playCurves(track, t1 - 1, f, s0 + (f - frame), CurveSync::Step);
  }
  refreshNext(track);
}

// ---- Audio thread: the block ------------------------------------------------------------------------------------

Ticks Timeline::resolveTick() noexcept {  // RT-safe
  if (tickLazy_) {
    nextTick_ = tempo_->tempo().firstTickAtOrAfterSample(pos_, cfg_.sampleRate);
    tickLazy_ = false;
  }
  return nextTick_;
}

Ticks Timeline::position() const noexcept {  // RT-safe
  return tickLazy_ ? tempo_->tempo().firstTickAtOrAfterSample(pos_, cfg_.sampleRate) : nextTick_;
}

void Timeline::refreshMinNext() noexcept {  // RT-safe; O(tracks), only after something changed
  if (!minNextDirty_) return;
  Ticks m = kNever;
  for (uint32_t k = 0; k < numTracks_; ++k) m = std::min(m, next_[k]);
  minNextSample_ = m == kNever ? INT64_MAX : tempo_->tempo().ticksToSamples(m, cfg_.sampleRate);
  minNextDirty_ = false;
}

void Timeline::playBlock(uint32_t from, uint32_t frames) noexcept {  // RT-safe
  const TempoMap& tm = tempo_->tempo();
  const double sr = cfg_.sampleRate;
  const bool notes = seq_ != nullptr && numTracks_ != 0;
  for (uint32_t f = from; f < frames;) {
    uint32_t len = frames - f;
    const bool wrap = loopOn_ && pos_ < loopEndSample_ && pos_ + len >= loopEndSample_;
    if (wrap) len = static_cast<uint32_t>(loopEndSample_ - pos_);
    const SampleTime s1 = pos_ + len;
    bool ticked = false;
    Ticks t1 = 0;
    if (notes) {
      // The earliest pending event of any track, as a sample: t < firstTickAtOrAfterSample(s1) ⟺ ticksToSamples(t)
      // < s1, so a run without events costs one compare, whatever the number of tracks (and no tick conversion).
      refreshMinNext();
      if (minNextSample_ < s1) {
        const Ticks t0 = resolveTick();
        t1 = std::max(tm.firstTickAtOrAfterSample(s1, sr), t0);
        ticked = true;
        if (t1 > t0) {
          const Ticks* nx = next_.data();
          if (seqWarped_) {  // GR.4: per track, its warp decides (an image without warps runs the loops below)
            for (uint32_t k = 0; k < numTracks_; ++k) {
              if (nx[k] >= t1) continue;
              const bool w = !tracks_[k].clock.warp.identity();
              if (seqCurves_) {
                if (w) playTrackImpl<true, true>(k, f, pos_, len, t0, t1);
                else playTrackImpl<true, false>(k, f, pos_, len, t0, t1);
              } else {
                if (w) playTrackImpl<false, true>(k, f, pos_, len, t0, t1);
                else playTrackImpl<false, false>(k, f, pos_, len, t0, t1);
              }
            }
          } else if (seqCurves_) {
            for (uint32_t k = 0; k < numTracks_; ++k)
              if (nx[k] < t1) playTrackImpl<true, false>(k, f, pos_, len, t0, t1);
          } else {  // an image without curves: the loop as it was before them (no dispatch per track)
            for (uint32_t k = 0; k < numTracks_; ++k)
              if (nx[k] < t1) playTrackImpl<false, false>(k, f, pos_, len, t0, t1);  // idle tracks: one compare each
          }
        }
      }
    }
    clips_->play(f, pos_, len);  // T5.4
    // T6.5b: the last look-ahead before a loop wrap primes the Complex voices the loop start needs (ClipPlayer::cue).
    if (loopOn_ && pos_ < loopEndSample_ && loopEndSample_ - s1 <= clips_->cueLead()) clips_->cue(loopStartSample_, len, true);
    renderAutomation(f, pos_, len, f == 0 && len == frames);
    pushRun(f, len, pos_, TransportRun::Song);  // T6.6: the metronome's beats
    f += len;
    if (wrap) {
      ++stats_.loopWraps;
      ++playbackPass_;
      ++loopWrapsInRun_;
      pos_ = loopStartSample_;
      nextTick_ = loopStart_;
      tickLazy_ = false;
      if (f < frames) {
        releaseAll(f);
        seekAll(loopStart_);
        chaseAll(loopStart_, f);  // T7.3
        clips_->seek(pos_);
      } else {  // the wrap sample is the next block's frame 0
        releasePending_ = true;
        seekPending_ = true;
      }
    } else {
      pos_ = s1;
      nextTick_ = t1;
      tickLazy_ = !ticked;  // firstTickAtOrAfterSample(pos_), computed when needed
    }
  }
}

void Timeline::renderAutomation(uint32_t frame, SampleTime s0, uint32_t len, bool wholeBlock) noexcept {  // RT-safe
  if (automation_.numLanes() == 0) return;
  const TempoMap& tm = tempo_->tempo();
  const double sr = cfg_.sampleRate;
  const double tA = s0 == lastTickSample_ ? lastTickValue_ : tm.samplesToTicks(s0, sr);
  const double tB = tm.samplesToTicks(s0 + len, sr);
  lastTickSample_ = s0 + len;
  lastTickValue_ = tB;
  automation_.render(tickSpan(s0, len, tA, tB), frame, len, wholeBlock);
  // T6.2 / T6.2b: the lanes of compensated targets, at the song samples `shift` frames earlier (per sample: their taps
  // too). Two tick conversions per shifted lane per run.
  // M6 review M1: after a loop wrap, the frames whose shifted sample lies before the loop start take it from the end
  // of the pass the delay lines replay then (a run splits at most once per pass it reaches back).
  // GR.5: warped lanes (their own ticks) render here too, shift first (in samples), then the warp (renderSeparateLane).
  const AutomationImage& img = *automation_.image();
  const SampleTime loopLen = loopEndSample_ - loopStartSample_;
  for (uint32_t j = 0; j < numSeparate_; ++j) {
    const uint32_t l = separate_[j];
    const auto shift = static_cast<SampleTime>(img.lanes()[l].shift);
    if (shift == 0 || loopWrapsInRun_ == 0 || !loopOn_ || s0 - shift >= loopStartSample_) {
      const SampleTime s = s0 - shift;
      if (wholeBlock && s >= laneRest_[l].from && s + len <= laneRest_[l].to) continue;  // at rest
      renderSeparateLane(l, s, len, frame, wholeBlock);
      continue;
    }
    for (uint32_t i = 0; i < len;) {
      SampleTime s = s0 + i - shift;
      for (uint64_t back = 0; s < loopStartSample_ && back < loopWrapsInRun_; ++back) s += loopLen;
      // Up to the end of that pass (s < loopEnd after a step back), or to the loop start of this one.
      const SampleTime room = s0 + i - shift < loopStartSample_ ? std::min(loopEndSample_ - s, loopStartSample_ - (s0 + i - shift))
                                                               : static_cast<SampleTime>(len - i);
      const auto n = static_cast<uint32_t>(std::min<SampleTime>(room, len - i));
      renderSeparateLane(l, s, n, frame + i, wholeBlock && n == len);
      i += n;
    }
  }
}

void Timeline::renderSeparateLane(uint32_t l, SampleTime s, uint32_t n, uint32_t frame,
                                  bool wholeBlock) noexcept {  // RT-safe
  const TempoMap& tm = tempo_->tempo();
  const double sr = cfg_.sampleRate;
  const TimeWarp& w = laneWarp_[l];
  laneRest_[l] = {};
  if (w.identity()) {  // a shifted lane: two tick conversions per run (T6.2b), none while it rests (laneRest_)
    const double rest = automation_.renderLane(l, tickSpan(s, n, tm.samplesToTicks(s, sr), tm.samplesToTicks(s + n, sr)),
                                               frame, n, wholeBlock);
    if (rest == std::numeric_limits<double>::infinity()) laneRest_[l] = {s, INT64_MAX};
    else if (rest > 0.0) laneRest_[l] = {s, tm.ticksToSamples(static_cast<Ticks>(rest), sr) - 1};  // (a point's tick)
    return;
  }
  // GR.5: the lane's points are in unwarped ticks: a sample at song tick y reads the lane at R⁻¹(y), linear on each
  // piece of the warp. The run splits where the piece changes (the sample of its end knot, fwd of a knot being exact)
  // and each part is the lane's ordinary run at affinely mapped ticks: per part one piece lookup (cursor: O(1)
  // forward) and two tick conversions; no per-sample work beyond what the lane's own render does.
  WarpCursor& cur = laneCursor_[l];
  double y = tm.samplesToTicks(s, sr);
  for (uint32_t i = 0; i < n;) {
    const pq::WarpSegment g = w.segmentAtY(static_cast<Ticks>(std::floor(y)), cur);
    uint32_t m = n - i;
    if (g.yEnd != kNoWarpKnot) {
      SampleTime e = tm.ticksToSamples(g.yEnd, sr);  // the first sample at or after the piece's end: e or e + 1
      if (tm.samplesToTicks(e, sr) < static_cast<double>(g.yEnd)) ++e;
      if (e < s + i + m) m = e > s + i ? static_cast<uint32_t>(e - (s + i)) : 1u;
    }
    const double yB = tm.samplesToTicks(s + i + m, sr);
    TickSpan ts = tickSpan(s + i, m, y, yB);
    if (!g.identity()) {
      const double k = static_cast<double>(g.dx) / static_cast<double>(g.dy);
      warpMap_ = {static_cast<double>(g.x0), static_cast<double>(g.y0), k};
      if (ts.perSample != nullptr) {  // a ramping tempo: the per-sample ticks, mapped
        for (uint32_t f = 0; f < m; ++f) warpTickBuf_[f] = warpMap_.x0 + (ts.perSample[f] - warpMap_.y0) * k;
        ts.perSample = warpTickBuf_.data();
      } else {
        ts.first = warpMap_.x0 + (ts.first - warpMap_.y0) * k;
        ts.step *= k;
        ts.exact = [](const void* user, double* out, uint32_t cnt) noexcept {  // RT-safe
          const Timeline& tl = *static_cast<const Timeline*>(user);
          const WarpMap& wm = tl.warpMap_;
          for (uint32_t f = 0; f < cnt; ++f)
            out[f] = wm.x0 + (tl.tempo_->tempo().samplesToTicks(tl.exactFrom_ + f, tl.cfg_.sampleRate) - wm.y0) * wm.k;
        };
      }
    }
    automation_.renderLane(l, ts, frame + i, m, wholeBlock && m == n);
    i += m;
    y = yB;
  }
}

void Timeline::holdAutomation(uint32_t frame, uint32_t len, bool wholeBlock) noexcept {  // RT-safe
  if (automation_.numLanes() == 0) return;
  const Ticks t = resolveTick();
  forgetLaneRests();
  automation_.renderHold(static_cast<double>(t), frame, len, wholeBlock);
  if (!anyLaneWarp_) return;
  for (uint32_t j = 0; j < numSeparate_; ++j) {  // GR.5: warped lanes hold their value at R⁻¹ of the playhead
    const uint32_t l = separate_[j];
    const TimeWarp& w = laneWarp_[l];
    if (w.identity()) continue;
    const pq::WarpSegment g = w.segmentAtY(t, laneCursor_[l]);
    const double x = g.identity() ? static_cast<double>(t)
                                  : static_cast<double>(g.x0) + static_cast<double>(t - g.y0) * static_cast<double>(g.dx) /
                                                                     static_cast<double>(g.dy);
    automation_.renderHoldLane(l, x, frame, len, wholeBlock);
  }
}

void Timeline::forgetLaneRests() noexcept {  // RT-safe
  for (uint32_t j = 0; j < numSeparate_; ++j) laneRest_[separate_[j]] = {};
}

void Timeline::resolveLaneWarps() noexcept {  // RT-safe; O(lanes · log tracks), on an image swap
  const bool had = anyLaneWarp_;
  anyLaneWarp_ = false;
  laneWarpReach_ = 0;
  numSeparate_ = 0;
  const uint32_t n = automation_.numLanes();
  if (n == 0) return;
  const auto lanes = auto_->lanes();
  const bool warps = seq_ != nullptr && seq_->hasAutomationWarps();
  for (uint32_t l = 0; l < n; ++l) {
    TimeWarp w;
    if (warps) w = seq_->automationWarpOf(lanes[l].warpTrack);  // GR.6: tracks, other lane owners, the song
    laneWarp_[l] = w;
    laneCursor_[l].reset();
    const bool warped = !w.identity();
    anyLaneWarp_ |= warped;
    for (const WarpSpan& sp : w.spans()) laneWarpReach_ = std::max(laneWarpReach_, sp.period);
    const bool sep = warped || lanes[l].shift != 0;
    automation_.setSeparate(l, sep);
    laneRest_[l] = {};
    if (sep) separate_[numSeparate_++] = l;
  }
  if (had || anyLaneWarp_) holdValid_ = false;  // the held values moved with the warps
}

TickSpan Timeline::tickSpan(SampleTime s0, uint32_t len, double tA, double tB) noexcept {  // RT-safe
  const TempoMap& tm = tempo_->tempo();
  const double sr = cfg_.sampleRate;
  TickSpan ts;
  ts.first = tA;
  if (tempo_->constantBetween(tA, tB)) {
    ts.step = (tB - tA) / static_cast<double>(len);
    exactFrom_ = s0;
    ts.exact = [](const void* user, double* out, uint32_t n) noexcept {  // RT-safe
      const Timeline& tl = *static_cast<const Timeline*>(user);
      for (uint32_t i = 0; i < n; ++i) out[i] = tl.tempo_->tempo().samplesToTicks(tl.exactFrom_ + i, tl.cfg_.sampleRate);
    };
    ts.user = this;
  } else {
    for (uint32_t i = 0; i < len; ++i) tickBuf_[i] = tm.samplesToTicks(s0 + i, sr);
    ts.perSample = tickBuf_.data();
  }
  return ts;
}

void Timeline::computeSnapshot() noexcept {  // RT-safe
  const TempoMap& tm = tempo_->tempo();
  const TimeSigMap& sm = tempo_->signatures();
  const double sr = cfg_.sampleRate;
  // Playing: the exact time of frame 0 (within half a sample of a located tick); stopped: the held tick.
  const double exact = playing_ ? tm.samplesToTicks(pos_, sr) : static_cast<double>(resolveTick());
  const Ticks t = static_cast<Ticks>(std::floor(exact));
  TransportSnapshot& s = snapshot_;
  s.playing = playing_;
  if (t >= bpmFrom_ && t < bpmTo_) {  // tempo cache: a lookup only on leaving a constant segment, or while ramping
    s.bpm = bpmConst_;
  } else {
    s.bpm = tm.bpmAt(t);
    Ticks from = 0, to = 0;
    if (tempo_->segmentAt(t, &from, &to)) {
      bpmFrom_ = from;
      bpmTo_ = to;
      bpmConst_ = s.bpm;
    } else {
      bpmFrom_ = bpmTo_ = 0;
    }
  }
  s.beat = exact / static_cast<double>(kPpq);
  s.beatsPerFrame = playing_ ? s.bpm / (60.0 * sr) : 0.0;
  if (t < barStartTick_ || t >= barEndTick_) {  // bar cache: a bar lookup only when the playhead leaves the bar
    const BarBeatTick bbt = sm.ticksToBarBeat(t);
    barStartTick_ = sm.barToTicks(bbt.bar);
    barEndTick_ = sm.barToTicks(bbt.bar + 1);
    beatsPerBar_ = static_cast<double>(barEndTick_ - barStartTick_) / static_cast<double>(kPpq);
    barSig_ = sm.signatureAt(barStartTick_);
  }
  s.beatsPerBar = beatsPerBar_;
  s.barNumerator = barSig_.numerator;
  s.barDenominator = barSig_.denominator;
  s.barStartBeat = static_cast<double>(barStartTick_) / static_cast<double>(kPpq);
  s.songSample = pos_;  // SW.1 (review SW-B-02): frame 0's song sample (locate and loop wraps set pos_)
  s.loopActive = loopOn_;
  s.loopStartBeat = static_cast<double>(loopStart_) / static_cast<double>(kPpq);
  s.loopEndBeat = static_cast<double>(loopEnd_) / static_cast<double>(kPpq);
  s.loopStartSample = loopStartSample_;
  s.loopEndSample = loopEndSample_;
}

void Timeline::process(int64_t sampleTime, uint32_t frames) noexcept {  // RT-safe
  if (sampleTime == lastSampleTime_) return;  // this block was processed already (another hook)
  lastSampleTime_ = sampleTime;
  frames = std::min(frames, cfg_.maxBlockFrames);
  blockFrames_ = frames;
  if (anyEvents_) {
    std::memset(eventCount_.data(), 0, sizeof(uint32_t) * eventCount_.size());
    anyEvents_ = false;
  }
  clips_->beginBlock(frames);
  numRuns_ = 0;
  tempoRemapped_ = false;
  drainCommands();
  pickUpImages();
  if (releasePending_) {
    releaseAll(0);
    releasePending_ = false;
  }
  if (seekPending_) {
    tempoRemapped_ = false;  // a locate as well: the stages re-seek
    seekAll(resolveTick());
    if (playing_) chaseAll(resolveTick(), 0);  // T7.3: the notes under the new position
    clips_->seek(pos_);
    seekPending_ = false;
  } else if (restartAny_ && playing_ && seq_ != nullptr) {  // AF.2 (a seek has just done it for every track)
    for (uint32_t k = 0; k < numTracks_; ++k)
      if (restart_[k] != 0) {
        releaseTrack(k, 0);
        chase(k, resolveTick(), 0, pos_);
      }
  }
  if (restartAny_) {
    std::fill(restart_.begin(), restart_.end(), uint8_t{0});
    restartAny_ = false;
  }
  if (playing_ || snapshotDirty_) {
    computeSnapshot();
    snapshotDirty_ = false;
  }
  if (reportPending_ || ((playing_ || countIn_.active) && framesSinceReport_ >= cfg_.reportEveryFrames)) {
    framesSinceReport_ = 0;
    TransportReport r;
    r.block = stats_.blocks;
    r.tick = resolveTick();
    r.songSample = pos_;
    r.bpm = snapshot_.bpm;
    r.loopWraps = stats_.loopWraps;
    r.playing = playing_;
    r.commands = commandsPosted_;
    if (countIn_.active) {  // T6.6
      r.countingIn = true;
      r.countInBeats = countIn_.beats;
      r.countInBeatsPerBar = countIn_.beatsPerBar;
      r.countInBeat = std::min(countIn_.beats - 1,
                               static_cast<uint32_t>(static_cast<double>(countIn_.pos) / countIn_.beatFrames));
    }
    r.recording = recording_;  // T6.7
    r.recordSession = recordSession_;
    r.frame = sampleTime;  // VS.26
    r.hostTime = host_;
    r.lateFrames = late_;
    r.playsFrom = countIn_.active ? sampleTime + (countIn_.frames - countIn_.pos) : sampleTime;
    if (loopOn_) r.loopStart = loopStart_, r.loopEnd = loopEnd_;
    if (!reports_.tryPush(r)) ++stats_.droppedReports;
    reportPending_ = false;
  }
  if (frames != 0) {
    uint32_t from = 0;
    if (countIn_.active) {  // T6.6: count frames in; the transport starts at the frame where the bars end
      const SampleTime left = countIn_.frames - countIn_.pos;
      const uint32_t n = left >= static_cast<SampleTime>(frames) ? frames : static_cast<uint32_t>(left);
      pushRun(0, n, countIn_.pos, TransportRun::CountIn);
      clips_->cue(pos_, n);  // T6.5b: the Complex voices the start needs prime during the count-in
      countIn_.pos += n;
      if (countIn_.pos >= countIn_.frames) {
        countIn_.active = false;
        clips_->seek(pos_);  // T6.5b: adopts the cue
        playing_ = true;
        ++playbackPass_;
        loopWrapsInRun_ = 0;
        snapshotDirty_ = true;
        reportPending_ = true;
        from = n;
        if (from < frames) chaseAll(resolveTick(), from);  // T7.3: the notes under the start
        else seekPending_ = true;                          // the start is the next block's frame 0
        if (from > 0) {  // the frames before the start hold, as while stopped
          if (clips_->liveVoices() != 0) clips_->idle(from);
          if (!holdValid_) holdAutomation(0, from, false);
        }
      }
    }
    if (playing_) {
      playBlock(from, frames);
      holdValid_ = false;
    } else {
      if (clips_->liveVoices() != 0) clips_->idle(frames);  // T5.4: fades after a stop
      clips_->cue(pos_, frames);  // T6.5b: Play from here starts the Complex voices primed (ClipPlayer::cue)
      if (!holdValid_) {
        holdAutomation(0, frames, true);
        holdValid_ = true;  // renderHold(wholeBlock) filled whole buffers: nothing to do until something changes
      }
    }
  }
  // PX.8: the first jump of the song position inside this block (a loop wrap; the start where a count-in ends), so the
  // per-frame transport ramps (transport.beat / barPhase / playing) jump at its frame, not at the next block.
  snapshot_.jumpFrame = TransportSnapshot::kNoJump;
  for (uint32_t i = 0; i < numRuns_; ++i) {
    const TransportRun& r = runs_[i];
    if (r.kind != TransportRun::Song || r.frame == 0) continue;
    const TempoMap& tm = tempo_->tempo();
    const double tick = tm.samplesToTicks(r.pos, cfg_.sampleRate);
    snapshot_.jumpFrame = r.frame;
    snapshot_.jumpBeat = tick / static_cast<double>(kPpq);
    snapshot_.jumpBeatsPerFrame = tm.bpmAt(static_cast<Ticks>(std::floor(tick))) / (60.0 * cfg_.sampleRate);
    break;
  }
  if (deferredCount_ != 0) insertDeferred();  // bug-live-shape: a swap's glides hand over to their curves
  clips_->endBlock();
  framesSinceReport_ += frames;
  ++stats_.blocks;
  if (!clips_->deferred()) quiescent();  // MT.6: deferred, the clip slots' tasks still read images and samples
}

void Timeline::quiescent() noexcept {  // RT-safe
  reclaimer_.quiescent(reader_);
  if (sampleReclaimer_ != nullptr) sampleReclaimer_->quiescent(sampleReader_);
}

bool Timeline::subBlocksAhead(uint32_t frames) const noexcept {  // RT-safe
  if (countIn_.active) return countIn_.frames - countIn_.pos <= static_cast<SampleTime>(frames);
  if (!playing_) return false;
  const SampleTime end = pos_ + static_cast<SampleTime>(frames);
  if (loopOn_ && pos_ < loopEndSample_ && end >= loopEndSample_) return true;  // a wrap (playBlock's condition)
  const AutomationImage* img = automation_.image();
  if (img == nullptr || !img->anyMotion()) return false;
  const SampleTime from = pos_ - static_cast<SampleTime>(img->maxShift());
  if (loopOn_ && loopWrapsInRun_ != 0 && from < loopStartSample_ && pos_ >= loopStartSample_) return true;
  const TempoMap& tm = tempo_->tempo();
  const double sr = cfg_.sampleRate;
  // GR.5: a warp moves a tick by less than its period (identity at every cycle edge): widen by the longest one.
  const auto reach = static_cast<double>(laneWarpReach_);
  return img->movesIn(tm.samplesToTicks(from, sr) - reach, tm.samplesToTicks(end, sr) + reach);
}

double Timeline::laneTick(const TimeWarp& w, double y, WarpCursor& cur) noexcept {  // RT-safe
  if (w.identity()) return y;
  const pq::WarpSegment g = w.segmentAtY(static_cast<Ticks>(std::floor(y)), cur);
  if (g.identity()) return y;
  return static_cast<double>(g.x0) + (y - static_cast<double>(g.y0)) * (static_cast<double>(g.dx) / static_cast<double>(g.dy));
}

uint32_t Timeline::cutAhead(uint32_t frames, uint32_t least) const noexcept {  // RT-safe
  if (!playing_ || countIn_.active) return 0;
  const SampleTime lap = loopEndSample_ - loopStartSample_;
  const bool laps = loopOn_ && lap >= static_cast<SampleTime>(kEngineSubBlockFrames);
  const bool wraps = laps && pos_ < loopEndSample_ && loopEndSample_ - pos_ < static_cast<SampleTime>(frames);
  const SampleTime room = wraps ? loopEndSample_ - pos_ : static_cast<SampleTime>(frames);  // there the next block begins anyway
  SampleTime first = room;  // the first step, in frames from here
  const AutomationImage* img = automation_.image();
  const TempoMap& tm = tempo_->tempo();
  const double sr = cfg_.sampleRate;
  if (img != nullptr)
    for (const AutomationImage::Steps& g : img->steps()) {
      if (g.lane >= laneWarp_.size()) continue;
      const TimeWarp& w = laneWarp_[g.lane];
      WarpCursor cur;
      SampleTime s = pos_ - static_cast<SampleTime>(g.shift);  // what these lanes read at the block's first frame
      if (g.shift != 0 && loopOn_ && loopWrapsInRun_ != 0 && s < loopStartSample_) {
        // As renderAutomation: the end of an earlier pass, until the shifted sample enters the next one.
        const auto back = static_cast<uint64_t>((loopStartSample_ - s + lap - 1) / lap);
        s += static_cast<SampleTime>(std::min<uint64_t>(back, loopWrapsInRun_)) * lap;
        if (laps && s >= loopStartSample_) first = std::min(first, loopEndSample_ - s);
      }
      if (g.begin == g.end) continue;
      const Ticks step = img->stepAfter(g, laneTick(w, tm.samplesToTicks(s, sr), cur));
      if (step == AutomationImage::kNoStep) continue;
      // The nearest sample: a lane has stepped in the first one that is not before the tick. fwd() rounds a groove's tick down,
      // by less than a tick: by one frame at most.
      const Ticks heard = w.identity() ? step : w.fwd(step, cur);
      SampleTime at = tm.ticksToSamples(heard, sr);
      if (tm.samplesToTicks(at, sr) < static_cast<double>(heard)) ++at;
      if (!w.identity() && laneTick(w, tm.samplesToTicks(at, sr), cur) < static_cast<double>(step)) ++at;
      first = std::min(first, at - s);
    }
  const SampleTime cut = first < room ? std::max(first, static_cast<SampleTime>(least)) : room;
  return cut < room ? static_cast<uint32_t>(cut) : wraps ? static_cast<uint32_t>(room) : 0u;
}

void Timeline::writeAutomatedParams(std::span<float> params) noexcept {  // RT-safe
  const uint32_t n = automation_.numLanes();
  const auto lanes = n != 0 ? automation_.image()->lanes() : std::span<const AutomationImage::Lane>{};
  bool changed = false;
  for (uint32_t l = 0; l < n; ++l) {
    const uint32_t t = automation_.target(l);
    if (t < params.size()) {  // M4 review L1: only a changed value counts as a write (a held lane changes nothing)
      // (a shifted lane's buffer is rendered shifted: renderAutomation; a constant one's needs no look into it)
      const float v = automation_.constant(l) ? automation_.constantValue(l) : automation_.buffer(l)[0];
      changed |= std::bit_cast<uint32_t>(params[t]) != std::bit_cast<uint32_t>(v);
      params[t] = v;
    }
    if (lanes[l].tap != nullptr) *lanes[l].tap = automation_.constant(l) ? nullptr : automation_.buffer(l);
  }
  if (changed) ++paramWrites_;
}

void Timeline::onBlockHook(void* self, int64_t sampleTime, uint32_t frames, TransportSnapshot& transport,
                           std::span<float> params) noexcept {  // RT-safe
  Timeline& tl = *static_cast<Timeline*>(self);
  tl.process(sampleTime, frames);
  transport = tl.snapshot_;
  tl.writeAutomatedParams(params);
}

void Timeline::onEventSource(void* slot, int64_t sampleTime, uint32_t frames, EventBuffer& out) noexcept {  // RT-safe
  const SourceSlot& s = *static_cast<const SourceSlot*>(slot);
  s.timeline->process(sampleTime, frames);
  const EventList l = s.timeline->events(s.track);
  for (uint32_t i = 0; i < l.count; ++i) out.push(l.events[i]);
}

}  // namespace pq::engine
