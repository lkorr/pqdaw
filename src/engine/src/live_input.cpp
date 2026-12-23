// Live note input (T6.4): pq/engine/live_input.h describes it.
#include "pq/engine/live_input.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace pq::engine {

namespace {
constexpr uint32_t kLiveNoteBase = 0xE0000000u;  // live note ids: kLiveNoteBase | n, n < 2^28
constexpr double kClockGain = 1.0 / 64.0;         // clock filter: the share of a callback's measured error taken
constexpr double kClockJump = 0.010;              // seconds: a larger error re-anchors (a reopened device, a stall)
constexpr uint16_t kNullRpn = 0x3FFF;             // RPN 127 / 127: none selected
constexpr uint16_t kRpnBendRange = 0x0000;        // RPN 0: pitch bend sensitivity
constexpr uint16_t kRpnMpe = 0x0006;              // RPN 6: MPE Configuration Message (VP.10)
}  // namespace

// ---- LivePorts ---------------------------------------------------------------------------------------------------

LivePorts::LivePorts(uint32_t ringCapacity) {
  const uint32_t cap = std::bit_ceil(std::max(ringCapacity, 2u));
  for (auto& r : rings_) r = std::make_unique<SpscRing<RawMidi>>(cap);
}

bool LivePorts::push(uint32_t port, const RawMidi& m) noexcept {  // RT-safe (wait-free)
  if (port >= kLiveSources) return false;
  const bool ok = rings_[port]->tryPush(m);
  if (!ok) overflow_[port].fetch_add(1, std::memory_order_release);
  activity_.fetch_add(1, std::memory_order_release);  // after the push: the consumer that sees it sees the message
  return ok;
}

// ---- CaptureRing (T6.9) --------------------------------------------------------------------------------------------

CaptureRing::CaptureRing(uint32_t capacity) {
  const uint32_t cap = std::bit_ceil(std::max(capacity, 2u));
  slots_ = std::make_unique<Slot[]>(cap);
  mask_ = cap - 1;
  points_ = std::make_unique<CapturedPoint[]>(kCapturePoints);
  pointMask_ = kCapturePoints - 1;
}

uint64_t CaptureRing::begin(int64_t engineTime, int64_t songSample, float velocity, float bendCents,
                            const tuning::PitchId& id, const RawMidi& raw, float pressure, float timbre) noexcept {  // RT-safe
  const uint64_t seq = written_.load(std::memory_order_relaxed);  // the only writer
  begun_.store(seq + 1, std::memory_order_relaxed);  // seqlock: a reader that sees what follows sees this
  std::atomic_thread_fence(std::memory_order_release);
  Slot& s = slots_[seq & mask_];
  s.engineTime = engineTime;
  s.songSample = songSample;
  s.velocity = velocity;
  s.bendCents = bendCents;
  s.pressure = pressure;
  s.timbre = timbre;
  s.id = id;
  s.raw = raw;
  s.release.store(0.0f, std::memory_order_relaxed);
  s.end.store(kCaptureOpen, std::memory_order_relaxed);
  written_.store(seq + 1, std::memory_order_release);
  return seq;
}

void CaptureRing::end(uint64_t seq, int64_t engineTime, float release) noexcept {  // RT-safe
  if (written_.load(std::memory_order_relaxed) - seq > mask_ + 1u) return;  // overwritten by a later note
  Slot& s = slots_[seq & mask_];
  s.release.store(release, std::memory_order_relaxed);
  s.end.store(std::max(engineTime, s.engineTime + 1), std::memory_order_release);
}

void CaptureRing::read(uint64_t from, std::vector<CapturedNote>& out) const {
  const uint64_t cap = uint64_t{mask_} + 1;
  const uint64_t w = written_.load(std::memory_order_acquire);
  const uint64_t lo = std::max(from, w > cap ? w - cap : 0);
  if (lo >= w) return;
  const size_t first = out.size();
  out.reserve(first + static_cast<size_t>(w - lo));
  for (uint64_t q = lo; q < w; ++q) {
    const Slot& s = slots_[q & mask_];
    CapturedNote n;
    n.seq = q;
    n.endTime = s.end.load(std::memory_order_acquire);
    n.release = s.release.load(std::memory_order_relaxed);
    n.engineTime = s.engineTime;
    n.songSample = s.songSample;
    n.velocity = s.velocity;
    n.bendCents = s.bendCents;
    n.pressure = s.pressure;
    n.timbre = s.timbre;
    n.id = s.id;
    n.raw = s.raw;
    out.push_back(n);
  }
  // Seqlock-style validation: the writer may have overwritten the oldest slots while they were copied (writing note q
  // overwrites q − cap): only notes from (the notes begun now) − cap on are whole.
  std::atomic_thread_fence(std::memory_order_acquire);
  const uint64_t b = begun_.load(std::memory_order_relaxed);
  const uint64_t keep = b > cap ? b - cap : 0;
  size_t drop = 0;
  while (first + drop < out.size() && out[first + drop].seq < keep) ++drop;
  out.erase(out.begin() + static_cast<std::ptrdiff_t>(first), out.begin() + static_cast<std::ptrdiff_t>(first + drop));
}

void CaptureRing::point(uint64_t seq, int64_t engineTime, CaptureMove kind, float value) noexcept {  // RT-safe
  const uint64_t q = pointsWritten_.load(std::memory_order_relaxed);  // the only writer
  if (q > pointMask_) {  // L17: overwriting the oldest point: its note's curve is no longer whole
    const uint64_t lost = points_[q & pointMask_].note + 1;
    if (lost > lostBefore_.load(std::memory_order_relaxed)) lostBefore_.store(lost, std::memory_order_release);
  }
  pointsBegun_.store(q + 1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  points_[q & pointMask_] = CapturedPoint{seq, engineTime, value, kind};
  pointsWritten_.store(q + 1, std::memory_order_release);
}

void CaptureRing::readPoints(uint64_t fromNote, std::vector<CapturedPoint>& out) const {
  const uint64_t cap = uint64_t{pointMask_} + 1;
  const uint64_t w = pointsWritten_.load(std::memory_order_acquire);
  const uint64_t lo = w > cap ? w - cap : 0;
  const size_t first = out.size();
  std::vector<uint64_t> at;  // each copied point's sequence number (for the validation below)
  for (uint64_t q = lo; q < w; ++q) {
    const CapturedPoint p = points_[q & pointMask_];
    if (p.note < fromNote) continue;
    out.push_back(p);
    at.push_back(q);
  }
  std::atomic_thread_fence(std::memory_order_acquire);
  const uint64_t b = pointsBegun_.load(std::memory_order_relaxed);
  const uint64_t keep = b > cap ? b - cap : 0;
  size_t drop = 0;
  while (drop < at.size() && at[drop] < keep) ++drop;
  out.erase(out.begin() + static_cast<std::ptrdiff_t>(first), out.begin() + static_cast<std::ptrdiff_t>(first + drop));
}

// ---- LiveRouteImage ----------------------------------------------------------------------------------------------

namespace {
constexpr uint32_t controlKey(ControlSource kind, uint8_t number) noexcept {
  return (static_cast<uint32_t>(kind) << 8) | number;
}
}  // namespace

Result<std::unique_ptr<const LiveRouteImage>> LiveRouteImage::build(const LiveRouteDesc& desc) {
  auto img = std::unique_ptr<LiveRouteImage>(new LiveRouteImage());
  img->tables_.reserve(desc.tracks.size());
  img->captures_.reserve(desc.tracks.size());
  for (const LiveTrackDesc& t : desc.tracks) {
    img->captures_.push_back(t.capture);
    if (t.keys.size() != 128) return Error{ErrorCode::InvalidArgument, "live route: a key table must have 128 entries", {}};
    if (!t.keyboard.empty() && t.keyboard.size() != kKeyboardKeys)
      return Error{ErrorCode::InvalidArgument, "live route: a keyboard table has the wrong size", {}};
    if (t.channel > kLiveChannels) return Error{ErrorCode::InvalidArgument, "live route: channel out of range", {}};
    std::vector<LivePitch> table = t.keys;
    table.insert(table.end(), t.keyboard.begin(), t.keyboard.end());
    img->tables_.push_back(std::move(table));
  }
  for (uint32_t s = 0; s < kLiveSources; ++s) {
    const float semis = desc.bendSemitones[s];
    img->bendCents_[s] = (semis > 0.0f && std::isfinite(semis) ? semis : 2.0f) * 100.0f;
    img->mpe_[s] = s == kLiveKeyboard || static_cast<uint8_t>(desc.mpe[s]) > static_cast<uint8_t>(LiveMpe::On)
                       ? LiveMpe::Off
                       : desc.mpe[s];
    img->portSerial_[s] = desc.portSerial[s];
    for (uint32_t c = 0; c < kLiveChannels; ++c) {
      Range& r = img->ranges_[s * kLiveChannels + c];
      r.begin = static_cast<uint32_t>(img->targetList_.size());
      for (size_t i = 0; i < desc.tracks.size(); ++i) {
        const LiveTrackDesc& t = desc.tracks[i];
        if ((t.sources & (1u << s)) == 0 || (t.channel != 0 && t.channel != c + 1)) continue;
        const LivePitch* keys = img->tables_[i].data();
        img->targetList_.push_back({t.slot, keys, t.keyboard.empty() ? nullptr : keys + 128, t.capture.get()});
      }
      r.end = static_cast<uint32_t>(img->targetList_.size());
    }
  }
  // VP.9: the control mappings, sorted by (kind, number) for the per-message search.
  for (const LiveControlDesc& c : desc.controls) {
    if (!c.state) return Error{ErrorCode::InvalidArgument, "live route: a control mapping without its state", {}};
    if (c.channel > kLiveChannels || static_cast<uint8_t>(c.kind) > static_cast<uint8_t>(ControlSource::NoteVelocity) ||
        c.number > 127 || !std::isfinite(c.min) || !std::isfinite(c.max))
      return Error{ErrorCode::InvalidArgument, "live route: a control mapping out of range", {}};
  }
  img->controls_ = desc.controls;
  std::stable_sort(img->controls_.begin(), img->controls_.end(), [](const LiveControlDesc& a, const LiveControlDesc& b) {
    return controlKey(a.kind, a.number) < controlKey(b.kind, b.number);
  });
  img->controlKeys_.reserve(img->controls_.size());
  for (const LiveControlDesc& c : img->controls_) img->controlKeys_.push_back(controlKey(c.kind, c.number));
  // VP.13b (L13 / L11): dense indices for the audio thread's per-block dedup.
  std::vector<uint32_t> params;
  for (const LiveControlDesc& c : img->controls_)
    if (c.param != kNoControlParam) params.push_back(c.param);
  std::sort(params.begin(), params.end());
  params.erase(std::unique(params.begin(), params.end()), params.end());
  for (size_t i = 0; i < img->controls_.size(); ++i) {
    LiveControlDesc& c = img->controls_[i];
    c.feedIndex = static_cast<uint32_t>(i);
    c.writeIndex = c.param == kNoControlParam ? 0xFFFFFFFFu
        : static_cast<uint32_t>(std::lower_bound(params.begin(), params.end(), c.param) - params.begin());
  }
  return std::unique_ptr<const LiveRouteImage>(std::move(img));
}

std::span<const LiveControlDesc> LiveRouteImage::controls(ControlSource kind, uint8_t number) const noexcept {  // RT-safe
  const uint32_t k = controlKey(kind, number);
  const auto lo = std::lower_bound(controlKeys_.begin(), controlKeys_.end(), k);
  const auto hi = std::upper_bound(lo, controlKeys_.end(), k);
  return {controls_.data() + (lo - controlKeys_.begin()), static_cast<size_t>(hi - lo)};
}

// ---- LiveInput: UI thread ------------------------------------------------------------------------------------------

LiveInput::LiveInput(const LiveInputConfig& config, std::shared_ptr<LivePorts> ports)
    : cfg_(config),
      ports_(ports ? std::move(ports) : std::make_shared<LivePorts>()),
      record_(std::bit_ceil(std::max(config.recordRing, 2u))),
      control_(std::bit_ceil(std::max(config.controlRing, 2u))) {
  controlWrites_.resize(std::max(config.maxControlWrites, 1u));
  writeStamp_.assign(controlWrites_.size(), 0);
  writeAt_.assign(controlWrites_.size(), 0);
  feedStamp_.assign(controlWrites_.size(), 0);
  feedAt_.assign(controlWrites_.size(), 0);
  feed_.resize(controlWrites_.size());
  cfg_.maxHeld = std::max(cfg_.maxHeld, 1u);
  cfg_.maxPending = std::max(cfg_.maxPending, 1u);
  held_.resize(cfg_.maxHeld);
  pending_.resize(static_cast<size_t>(cfg_.maxPending) + cfg_.maxHeld);
  ticksPerFrame_ = cfg_.clockHz / cfg_.sampleRate;
  framesPerTick_ = cfg_.sampleRate / cfg_.clockHz;
  bendRamp_ = static_cast<uint32_t>(std::lround(cfg_.bendRampMs * 1e-3 * cfg_.sampleRate));
  staleFrames_ = static_cast<int64_t>(cfg_.staleSeconds * cfg_.sampleRate);
  captureSpacing_ = std::max<int64_t>(1, std::llround(kCapturePointSpacing * cfg_.sampleRate));
  for (uint32_t s = 0; s < kLiveSources; ++s) seenOverflow_[s] = ports_->overflows(s);
  seenActivity_ = ports_->activity();
  portCents_.fill(200.0f);
  rpn_.fill(kNullRpn);
  chanTimbre_.fill(kDefaultTimbre);  // VP.10b
  mpe_[kLiveKeyboard].mode = LiveMpe::Off;
}

LiveInput::~LiveInput() = default;

void LiveInput::publish(std::unique_ptr<const LiveRouteImage> image) {  // UI thread
  current_.store(image.get(), std::memory_order_release);
  const uint64_t e = epoch_.fetch_add(1, std::memory_order_acq_rel) + 1;
  if (owned_) retired_.push_back({std::move(owned_), e});
  owned_ = std::move(image);
}

void LiveInput::collect(bool audioStopped) {  // UI thread
  const uint64_t done = done_.load(std::memory_order_acquire);
  std::erase_if(retired_, [&](const Retired& r) { return audioStopped || r.until <= done; });
}

// ---- LiveInput: audio thread ---------------------------------------------------------------------------------------

int64_t LiveInput::engineTimeOf(int64_t stamp) const noexcept {  // RT-safe
  if (!anchored_) return blockStart_;
  return anchorTime_ + static_cast<int64_t>(std::llround((static_cast<double>(stamp) - anchorHost_) * framesPerTick_));
}

void LiveInput::updateClock(const Block& b) noexcept {  // RT-safe
  if (b.hostTime == 0 || (anchored_ && b.hostTime == lastHost_)) return;  // no stamp / the same device callback
  lastHost_ = b.hostTime;
  const int64_t devStart = b.start - b.hostOffset;  // engine time of the callback's first frame
  const auto host = static_cast<double>(b.hostTime);
  if (anchored_) {
    const double predicted = anchorHost_ + static_cast<double>(devStart - anchorTime_) * ticksPerFrame_;
    const double err = host - predicted;
    if (std::fabs(err) <= kClockJump * cfg_.clockHz) {
      anchorTime_ = devStart;
      anchorHost_ = predicted + err * kClockGain;
      return;
    }
  }
  anchored_ = true;  // first stamp, or a jump: re-anchor at this callback
  anchorTime_ = devStart;
  anchorHost_ = host;
}

bool LiveInput::queue(int64_t time, uint32_t slot, const NoteEvent& e, bool off) noexcept {  // RT-safe
  // Room for every held note's note-off is kept: other events only while fewer than maxPending are queued.
  if (numPending_ >= (off ? static_cast<uint32_t>(pending_.size()) : cfg_.maxPending)) return false;
  pending_[numPending_++] = Pending{time, slot, 0, e};
  if (off) ++numPendingOffs_;
  return true;
}

// VP.13b (M10): see "MPE rates" in the header.
bool LiveInput::queueMove(Held& h, uint32_t k, int64_t time, const NoteEvent& e) noexcept {  // RT-safe
  if (const uint32_t at = h.moved[k]; at < numPending_) {
    Pending& p = pending_[at];
    if (p.done == 0 && p.slot == h.slot && p.e.kind == e.kind && p.e.noteId == e.noteId && time >= p.time &&
        (p.time - blockStart_) / blockFrames_ == (time - blockStart_) / blockFrames_ &&
        (e.kind != NoteEventKind::Pitch || time - p.time <= static_cast<int64_t>(bendRamp_))) {
      p.e = e;  // the newest value, gliding from the replaced event's time
      ++stats_.coalesced;
      return true;
    }
  }
  if (!queue(time, h.slot, e, false)) return false;
  h.moved[k] = numPending_ - 1;
  return true;
}

// VP.13b (M11): a movement record only below 3/4 of the ring: the rest is kept for On / Off.
void LiveInput::pushMove(const LiveNoteRecord& r) noexcept {  // RT-safe
  if (record_.sizeApprox() >= record_.capacity() - record_.capacity() / 4 || !record_.tryPush(r)) ++stats_.recordDrops;
}

// VP.13b (L17): a capture point, thinned to one per (note, kind) per captureSpacing_ (newest value wins).
void LiveInput::capturePoint(Held& h, uint32_t k, int64_t time, float value) noexcept {  // RT-safe
  if (h.capture == nullptr) return;
  const auto bit = static_cast<uint8_t>(1u << k);
  if (time - h.capLast[k] >= captureSpacing_) {
    h.capture->point(h.captureSeq, time, static_cast<CaptureMove>(k), value);
    h.capLast[k] = time;
    h.capDirty = static_cast<uint8_t>(h.capDirty & ~bit);
    return;
  }
  h.capAt[k] = time;
  h.capVal[k] = value;
  h.capDirty = static_cast<uint8_t>(h.capDirty | bit);
  captureDirty_ = true;
}

void LiveInput::flushCapture(Held& h) noexcept {  // RT-safe
  if (h.capDirty == 0) return;
  if (h.capture != nullptr)
    for (uint32_t k = 0; k < 3; ++k)
      if ((h.capDirty & (1u << k)) != 0) {
        h.capture->point(h.captureSeq, h.capAt[k], static_cast<CaptureMove>(k), h.capVal[k]);
        h.capLast[k] = h.capAt[k];
      }
  h.capDirty = 0;
}

void LiveInput::record(LiveNoteRecord::Kind kind, uint32_t slot, int64_t time, float velocity, const LivePitch* pitch,
                       const RawMidi& m, const Block& b, float pressure, float timbre) noexcept {  // RT-safe
  if (!recording_.load(std::memory_order_relaxed)) return;
  LiveNoteRecord r;
  r.kind = kind;
  r.slot = slot;
  r.engineTime = time;
  r.songSample = b.playing ? b.songSample + (time - b.start) : -1;
  r.velocity = velocity;
  const uint32_t src = m.port < kLiveSources ? m.port : 0;
  r.bendCents = channelBend(src, m.status & 15u);
  r.pressure = pressure;
  r.timbre = timbre;
  if (pitch != nullptr) r.pitch = *pitch;
  r.raw = m;
  if (!record_.tryPush(r)) ++stats_.recordDrops;
}

void LiveInput::releaseHeld(uint32_t i, float releaseVelocity, int64_t time, const RawMidi* m, const Block& b) noexcept {  // RT-safe
  flushCapture(held_[i]);  // VP.13b (L17): its last movement before its end
  const Held h = held_[i];
  time = std::max(time, h.start);  // a panic / an overflow at the block's start: its note-on may play later than that
  if (queue(time, h.slot, engine::noteOff(0, h.noteId, releaseVelocity), true)) ++stats_.noteOffs;
  if (m != nullptr) record(LiveNoteRecord::Kind::Off, h.slot, time, releaseVelocity * 127.0f, nullptr, *m, b);
  if (h.capture != nullptr) h.capture->end(h.captureSeq, time, releaseVelocity * 127.0f);  // T6.9
  held_[i] = held_[--numHeld_];
}

void LiveInput::onNoteOff(uint32_t source, uint32_t channel, uint32_t key, float releaseVelocity, int64_t time,
                          const RawMidi& m, const Block& b) noexcept {  // RT-safe
  const bool pedal = sustain_[source * kLiveChannels + channel] != 0;
  for (uint32_t i = numHeld_; i-- > 0;) {
    Held& h = held_[i];
    if (h.source != source || h.channel != channel || h.key != key || h.sustained) continue;
    if (pedal) h.sustained = true;  // the pedal holds it: released when the pedal goes up
    else releaseHeld(i, releaseVelocity, time, &m, b);
  }
}

void LiveInput::releaseSource(uint32_t source, int64_t time, const Block& b) noexcept {  // RT-safe
  for (uint32_t i = numHeld_; i-- > 0;)
    if (held_[i].source == source) {
      releaseHeld(i, 0.5f, time, nullptr, b);
      ++stats_.overflowReleases;
    }
  // M6 review L1: its controllers are unknown now (messages were lost, or the port went away and its index may come
  // back as another device): the pedal up and the wheel centred.
  for (uint32_t c = 0; c < kLiveChannels; ++c) {
    sustain_[source * kLiveChannels + c] = 0;
    bendPos_[source * kLiveChannels + c] = 0.0f;
    rpn_[source * kLiveChannels + c] = kNullRpn;  // VP.10: a half-sent RPN may have been lost (the zones stay)
    chanPressure_[source * kLiveChannels + c] = 0.0f;  // VP.10b
    chanTimbre_[source * kLiveChannels + c] = kDefaultTimbre;
  }
}

void LiveInput::onNoteOn(const RawMidi& m, int64_t time, const LiveRouteImage& img, const Block& b) noexcept {  // RT-safe
  const uint32_t src = m.port, ch = m.status & 15u, key = m.d1;
  const float bend = channelBend(src, ch);  // VP.10: an MPE member's own bend + its master's
  const float bendRatio = bend != 0.0f ? std::exp2(bend * (1.0f / 1200.0f)) : 1.0f;
  // VP.10b: a member channel's note starts at the channel's latest pressure / CC 74.
  const bool mpeMember = member(src, ch);
  const float pressure = mpeMember ? chanPressure_[src * kLiveChannels + ch] : 0.0f;
  const float timbre = mpeMember ? chanTimbre_[src * kLiveChannels + ch] : kDefaultTimbre;
  for (const LiveRouteImage::Target& t : img.targets(src, ch)) {
    const LivePitch* p = nullptr;
    if (src == kLiveKeyboard) {
      if (t.keyboard != nullptr && key < kKeyboardKeys) p = &t.keyboard[key];
    } else {
      p = &t.keys[key & 127u];
    }
    if (p == nullptr || !p->mapped()) continue;
    if (numHeld_ >= held_.size() || numPending_ >= cfg_.maxPending) {
      ++stats_.droppedOns;
      continue;
    }
    nextNote_ = (nextNote_ + 1) & 0x0FFFFFFFu;
    const uint32_t id = kLiveNoteBase | nextNote_;
    // The fields Timeline::setIdentity sets for the same drawn note (ratio 1, harmonic 0: Degree / Cents identities).
    NoteEvent e = engine::noteOn(0, id, p->hz * bendRatio, static_cast<float>(m.d2) * (1.0f / 127.0f));
    e.degree = p->degree;
    e.equave = p->equave;
    e.tuning = p->tuning;
    e.noteDegree = p->noteDegree;
    e.key = p->key;
    (void)queue(time, t.slot, e, false);
    // VP.10b: its start expression right after it (the voice starts at 0 / 0.5); a full queue loses only these.
    if (pressure != 0.0f) (void)queue(time, t.slot, noteExpression(NoteEventKind::Pressure, 0, id, pressure), false);
    if (timbre != kDefaultTimbre) (void)queue(time, t.slot, noteExpression(NoteEventKind::Timbre, 0, id, timbre), false);
    // T6.9: Capture MIDI: always, into the track's ring.
    const uint64_t seq = t.capture != nullptr ? t.capture->begin(time, b.playing ? b.songSample + (time - b.start) : -1,
                                                                 static_cast<float>(m.d2), bend, p->id, m, pressure, timbre)
                                              : 0;
    held_[numHeld_++] = Held{static_cast<uint8_t>(src), static_cast<uint8_t>(ch), static_cast<uint8_t>(key), false,
                             p->id.kind() != tuning::PitchKind::Degree, t.slot, id, p->hz, t.capture, seq, time};
    ++stats_.noteOns;
    record(LiveNoteRecord::Kind::On, t.slot, time, static_cast<float>(m.d2), p, m, b, pressure, timbre);
  }
}

void LiveInput::retuneHeld(const LiveRouteImage& img, const Block& b) noexcept {  // RT-safe
  for (uint32_t i = 0; i < numHeld_; ++i) {
    Held& h = held_[i];
    if (h.raw) continue;  // M6 review L3: an Hz note is its key's Hz, as a drawn Hz note: a tuning edit leaves it
    const LivePitch* p = nullptr;
    for (const LiveRouteImage::Target& t : img.targets(h.source, h.channel)) {
      if (t.slot != h.slot) continue;
      if (h.source == kLiveKeyboard) p = t.keyboard != nullptr && h.key < kKeyboardKeys ? &t.keyboard[h.key] : nullptr;
      else p = &t.keys[h.key & 127u];
      break;
    }
    // Unrouted now (its note-off still comes), unmoved, or an Hz entry now (the track switched to Hz input).
    if (p == nullptr || !p->mapped() || p->hz == h.hz || p->id.kind() != tuning::PitchKind::Degree) continue;
    const float bend = channelBend(h.source, h.channel);
    const float ratio = bend != 0.0f ? std::exp2(bend * (1.0f / 1200.0f)) : 1.0f;
    NoteEvent e = engine::notePitch(0, h.noteId, p->hz * ratio);
    e.flags = kNoteEventRetune;
    e.degree = p->degree;
    e.equave = p->equave;
    e.tuning = p->tuning;
    e.noteDegree = p->noteDegree;
    if (queue(b.start, h.slot, e, false)) {
      h.hz = p->hz;
      ++stats_.retuned;
    }
  }
}

// T6.9: a new image: each held note's ring is the one the image routes its (source, channel) to its slot with, if that
// is the ring its note-on went to; else none (its track stopped listening: the ring may be freed with the old image).
// M6 review L2: a note dropped from its ring ends there at `time` first (the ring is alive until the old image goes),
// so it is not left open (a later Capture would stretch it to "now").
void LiveInput::recaptureHeld(const LiveRouteImage* img, int64_t time) noexcept {  // RT-safe
  for (uint32_t i = 0; i < numHeld_; ++i) {
    Held& h = held_[i];
    if (h.capture == nullptr) continue;
    flushCapture(h);
    CaptureRing* keep = nullptr;
    if (img != nullptr)
      for (const LiveRouteImage::Target& t : img->targets(h.source, h.channel))
        if (t.slot == h.slot && t.capture == h.capture) {
          keep = h.capture;
          break;
        }
    if (keep == nullptr) h.capture->end(h.captureSeq, time, 64.0f);
    h.capture = keep;
  }
}

// ---- MPE (VP.10; see "MPE" in the header) ----

LiveInput::Role LiveInput::role(uint32_t source, uint32_t channel) const noexcept {  // RT-safe
  const MpeZones z = mpe_[source].zones;
  if (z.lower != 0) {
    if (channel == 0) return {0, true};
    if (channel <= z.lower) return {0, false};
  }
  if (z.upper != 0) {
    if (channel == 15) return {1, true};
    if (channel + z.upper >= 15) return {1, false};
  }
  return {-1, false};
}

float LiveInput::rangeCents(uint32_t source, uint32_t channel, Role r) const noexcept {  // RT-safe
  (void)channel;
  if (r.zone < 0) return portCents_[source];
  const MpeState& m = mpe_[source];
  if (!r.master) return m.memberCents[static_cast<uint32_t>(r.zone)];
  const float c = m.masterCents[static_cast<uint32_t>(r.zone)];
  return c < 0.0f ? portCents_[source] : c;
}

float LiveInput::channelBend(uint32_t source, uint32_t channel) const noexcept {  // RT-safe
  const Role r = role(source, channel);
  float cents = bendPos_[source * kLiveChannels + channel] * rangeCents(source, channel, r);
  if (r.zone >= 0 && !r.master) {  // a member: + its zone's master-channel bend
    const uint32_t master = r.zone == 0 ? 0u : 15u;
    cents += bendPos_[source * kLiveChannels + master] * rangeCents(source, master, {r.zone, true});
  }
  return cents;
}

void LiveInput::resetMpe(uint32_t source, LiveMpe mode, uint32_t serial) noexcept {  // RT-safe
  MpeState& m = mpe_[source];
  m = MpeState{};
  m.mode = mode;
  m.serial = serial;
  if (mode == LiveMpe::On) m.zones.lower = 15;
}

void LiveInput::setZone(uint32_t source, uint32_t zone, uint32_t members) noexcept {  // RT-safe
  MpeState& m = mpe_[source];
  const auto n = static_cast<uint8_t>(std::min(members, 15u));
  uint8_t& mine = zone == 0 ? m.zones.lower : m.zones.upper;
  uint8_t& other = zone == 0 ? m.zones.upper : m.zones.lower;
  mine = n;
  // MPE 1.0: a zone that would overlap the other shrinks it (15 members leave no room for another zone).
  if (n >= 15) other = 0;
  else if (n != 0 && other > 14 - n) other = static_cast<uint8_t>(14 - n);
  m.memberCents[zone] = 4800.0f;
  m.masterCents[zone] = -1.0f;
  ++stats_.mpeConfigs;
}

void LiveInput::dataEntry(uint32_t source, uint32_t channel, uint8_t value, bool fine) noexcept {  // RT-safe
  const uint16_t rpn = rpn_[source * kLiveChannels + channel];
  if (rpn == kRpnMpe && !fine) {
    if ((channel == 0 || channel == 15) && source < kLivePorts && mpe_[source].mode != LiveMpe::Off)
      setZone(source, channel == 0 ? 0u : 1u, value);
    return;
  }
  if (rpn != kRpnBendRange) return;
  const Role r = role(source, channel);
  if (r.zone < 0) return;  // outside a zone: the port's range (Preferences)
  MpeState& m = mpe_[source];
  float& range = r.master ? m.masterCents[static_cast<uint32_t>(r.zone)] : m.memberCents[static_cast<uint32_t>(r.zone)];
  const float semis = range < 0.0f ? 0.0f : std::floor(range / 100.0f);
  range = fine ? semis * 100.0f + static_cast<float>(std::min<uint8_t>(value, 99)) : static_cast<float>(value) * 100.0f;
}

// The wheel of (source, channel) at `position` (−1 … 1): every held note whose bend that moves — the channel's own
// notes; for an MPE master channel also every note on its zone's members — glides to its new whole bend.
void LiveInput::bend(uint32_t source, uint32_t channel, float position, int64_t time, const Block& b) noexcept {  // RT-safe
  float& cur = bendPos_[source * kLiveChannels + channel];
  if (cur == position) return;
  cur = position;
  const Role r = role(source, channel);
  const bool master = r.zone >= 0 && r.master;
  const bool rec = recording_.load(std::memory_order_relaxed);
  for (uint32_t i = 0; i < numHeld_; ++i) {
    Held& h = held_[i];
    if (h.source != source) continue;
    if (h.channel != channel) {
      if (!master) continue;
      const Role hr = role(source, h.channel);
      if (hr.zone != r.zone || hr.master) continue;
    }
    const float cents = channelBend(source, h.channel);
    if (queueMove(h, 0, time, engine::notePitch(0, h.noteId, h.hz * std::exp2(cents * (1.0f / 1200.0f)), bendRamp_)))
      ++stats_.bends;
    capturePoint(h, static_cast<uint32_t>(CaptureMove::Bend), time, cents);  // VP.10b
    if (rec) {  // VP.10: the note's pitch movement, for its recorded curve
      LiveNoteRecord n;
      n.kind = LiveNoteRecord::Kind::Bend;
      n.slot = h.slot;
      n.engineTime = time;
      n.songSample = b.playing ? b.songSample + (time - b.start) : -1;
      n.bendCents = cents;
      n.raw.port = static_cast<uint8_t>(source);
      n.raw.status = static_cast<uint8_t>(0xE0u | h.channel);
      n.raw.d1 = h.key;
      pushMove(n);
    }
  }
}

// VP.10b (see "Per-note expression" in the header).
void LiveInput::expression(NoteEventKind kind, uint32_t source, uint32_t channel, uint32_t key, float value, int64_t time,
                           const Block& b) noexcept {  // RT-safe
  const bool rec = recording_.load(std::memory_order_relaxed);
  const bool pressure = kind == NoteEventKind::Pressure;
  const uint32_t k = static_cast<uint32_t>(pressure ? CaptureMove::Pressure : CaptureMove::Timbre);
  for (uint32_t i = 0; i < numHeld_; ++i) {
    Held& h = held_[i];
    if (h.source != source || h.channel != channel || (key < 128 && h.key != key)) continue;
    if (queueMove(h, k, time, noteExpression(kind, 0, h.noteId, value, bendRamp_))) ++stats_.expressions;
    capturePoint(h, k, time, value);
    if (rec) {
      LiveNoteRecord n;
      n.kind = pressure ? LiveNoteRecord::Kind::Pressure : LiveNoteRecord::Kind::Timbre;
      n.slot = h.slot;
      n.engineTime = time;
      n.songSample = b.playing ? b.songSample + (time - b.start) : -1;
      (pressure ? n.pressure : n.timbre) = value;
      n.raw.port = static_cast<uint8_t>(source);
      n.raw.status = static_cast<uint8_t>((pressure ? 0xD0u : 0xB0u) | h.channel);
      n.raw.d1 = h.key;
      pushMove(n);
    }
  }
}

void LiveInput::handle(const RawMidi& m, int64_t time, bool stale, const LiveRouteImage* img, const Block& b) noexcept {  // RT-safe
  if (m.port >= kLiveSources) return;
  const uint32_t src = m.port, ch = m.status & 15u;
  switch (m.status & 0xF0u) {
    case 0x90:
      if (m.d2 != 0) {
        // A key struck again while held (or sustained) ends its earlier note first.
        for (uint32_t i = numHeld_; i-- > 0;)
          if (held_[i].source == src && held_[i].channel == ch && held_[i].key == m.d1) releaseHeld(i, 0.5f, time, &m, b);
        if (img != nullptr && img->numControls() != 0)  // VP.9: a key's velocity
          control(ControlSource::NoteVelocity, src, ch, m.d1, static_cast<float>(m.d2) * (1.0f / 127.0f), *img);
        if (stale || img == nullptr) {
          if (stale) ++stats_.droppedOns;
          return;
        }
        onNoteOn(m, time, *img, b);
        return;
      }
      onNoteOff(src, ch, m.d1, 64.0f / 127.0f, time, m, b);  // note-on with velocity 0 = note-off
      if (member(src, ch)) resetChannelExpression(src, ch);  // VP.10b
      return;
    case 0x80:
      onNoteOff(src, ch, m.d1, static_cast<float>(m.d2) * (1.0f / 127.0f), time, m, b);
      if (member(src, ch)) resetChannelExpression(src, ch);  // VP.10b
      return;
    case 0xA0:  // VP.10b: poly aftertouch, on any port: that key's held notes
      expression(NoteEventKind::Pressure, src, ch, m.d1 & 127u, static_cast<float>(m.d2 & 127u) * (1.0f / 127.0f), time, b);
      return;
    case 0xE0: {
      const int32_t v = (static_cast<int32_t>(m.d2 & 127u) << 7) | (m.d1 & 127u);
      if (img != nullptr && img->numControls() != 0)  // VP.9: the wheel as a controller, 0 … 16383
        control(ControlSource::PitchBend, src, ch, 0, static_cast<float>(v) * (1.0f / 16383.0f), *img, member(src, ch));
      bend(src, ch, static_cast<float>(v - 8192) * (1.0f / 8192.0f), time, b);
      return;
    }
    case 0xD0:  // VP.9: channel pressure
      if (img != nullptr && img->numControls() != 0)
        control(ControlSource::ChannelPressure, src, ch, 0, static_cast<float>(m.d1) * (1.0f / 127.0f), *img,
                member(src, ch));
      if (member(src, ch)) {  // VP.10b: per-note pressure
        const float v = static_cast<float>(m.d1 & 127u) * (1.0f / 127.0f);
        float& cur = chanPressure_[src * kLiveChannels + ch];
        if (cur != v) expression(NoteEventKind::Pressure, src, ch, 128, v, time, b);  // a repeat moves nothing (as bend)
        cur = v;
      }
      return;
    case 0xB0:
      if (img != nullptr && img->numControls() != 0)  // VP.9: a mapped CC (64 / 120 / 121 / 123 keep their meaning too)
        control(ControlSource::Cc, src, ch, m.d1, static_cast<float>(m.d2) * (1.0f / 127.0f), *img,
                m.d1 == 74 && member(src, ch));
      if (m.d1 == 74 && member(src, ch)) {  // VP.10b: per-note timbre
        const float v = static_cast<float>(m.d2 & 127u) * (1.0f / 127.0f);
        float& cur = chanTimbre_[src * kLiveChannels + ch];
        if (cur != v) expression(NoteEventKind::Timbre, src, ch, 128, v, time, b);
        cur = v;
      }
      // VP.10: RPNs (101 / 100 select, 6 / 38 data entry): MPE Configuration and the zones' bend ranges.
      if (m.d1 == 101 || m.d1 == 100) {
        uint16_t& rpn = rpn_[src * kLiveChannels + ch];
        rpn = m.d1 == 101 ? static_cast<uint16_t>((rpn & 127u) | ((m.d2 & 127u) << 7))
                          : static_cast<uint16_t>((rpn & ~127u) | (m.d2 & 127u));
      } else if (m.d1 == 98 || m.d1 == 99) {  // an NRPN selected: data entry no longer addresses an RPN
        rpn_[src * kLiveChannels + ch] = kNullRpn;
      } else if (m.d1 == 6 || m.d1 == 38) {
        dataEntry(src, ch, m.d2, m.d1 == 38);
      }
      if (m.d1 == 64) {  // sustain pedal
        const bool down = m.d2 >= 64;
        sustain_[src * kLiveChannels + ch] = down ? 1 : 0;
        if (!down)
          for (uint32_t i = numHeld_; i-- > 0;)
            if (held_[i].source == src && held_[i].channel == ch && held_[i].sustained) releaseHeld(i, 0.5f, time, &m, b);
      } else if (m.d1 == 121) {  // M6 review L1: Reset All Controllers: the wheel centred, the pedal up
        bend(src, ch, 0.0f, time, b);
        rpn_[src * kLiveChannels + ch] = kNullRpn;
        sustain_[src * kLiveChannels + ch] = 0;
        for (uint32_t i = numHeld_; i-- > 0;)
          if (held_[i].source == src && held_[i].channel == ch && held_[i].sustained) releaseHeld(i, 0.5f, time, &m, b);
      } else if (m.d1 == 120 || m.d1 == 123) {  // All Sound Off / All Notes Off: every held note of the channel
        sustain_[src * kLiveChannels + ch] = 0;
        for (uint32_t i = numHeld_; i-- > 0;)
          if (held_[i].source == src && held_[i].channel == ch) releaseHeld(i, 0.5f, time, &m, b);
      }
      return;
    default:
      return;  // program change: not used
  }
}

// VP.13b (L11): the block's feedback into the ring, oldest first; what does not fit waits for the next block.
void LiveInput::flushFeedback() noexcept {  // RT-safe
  uint32_t i = 0;
  while (i < numFeed_ && control_.tryPush(feed_[i])) ++i;
  if (i == 0) return;
  for (uint32_t j = i; j < numFeed_; ++j) feed_[j - i] = feed_[j];
  numFeed_ -= i;
}

// VP.9: one controller message through the mappings of its (kind, number) (see "Control mappings" in the header).
// VP.10: `explicitOnly` (per-note expression on an MPE member channel): only mappings that name the channel.
void LiveInput::control(ControlSource kind, uint32_t source, uint32_t channel, uint8_t number, float x,
                        const LiveRouteImage& img, bool explicitOnly) noexcept {  // RT-safe
  if (source >= kLivePorts) return;  // the computer keyboard maps nothing
  for (const LiveControlDesc& c : img.controls(kind, number)) {
    if ((c.sources & (1u << source)) == 0 || (c.channel != 0 && c.channel != channel + 1)) continue;
    if (explicitOnly && c.channel == 0) continue;
    ControlState& st = *c.state;
    if (const uint32_t g = st.gen.load(std::memory_order_acquire); g != st.seenGen) {  // moved elsewhere (or new)
      st.seenGen = g;
      st.position = st.external.load(std::memory_order_relaxed);
      st.picked = false;
    }
    const float span = c.max - c.min;
    const float target = c.min + x * span;
    float pos = st.position;
    if (c.encoding != ControlEncoding::Absolute && kind == ControlSource::Cc) {
      // MM.1: a relative encoder: the value is a signed step from where the param is (no takeover).
      const auto v = static_cast<int32_t>(std::lround(x * 127.0f));
      const int32_t step = c.encoding == ControlEncoding::TwosComplement ? (v < 64 ? v : v - 128) : v - 64;
      pos = std::clamp(st.position + static_cast<float>(step) * span * (1.0f / 127.0f), std::min(c.min, c.max),
                       std::max(c.min, c.max));
    } else switch (c.takeover) {
      case ControlTakeover::None: pos = target; break;
      case ControlTakeover::Pickup: {
        // Picked up once the controller reaches the param (within a controller step) or passes it between two values.
        const float tol = std::fabs(span) * (1.0f / 127.0f) + 1e-6f;
        if (!st.picked) {
          const float prev = st.lastIn >= 0.0f ? c.min + st.lastIn * span : target;
          const bool crossed = (prev - st.position) * (target - st.position) <= 0.0f;
          st.picked = std::fabs(target - st.position) <= tol || (st.lastIn >= 0.0f && crossed);
        }
        if (st.picked) pos = target;
        break;
      }
      case ControlTakeover::Scale: {
        // In the mapping's own units u ∈ [0, 1] (u = x where they meet): moving up covers what is left above the param
        // in proportion to what is left above the controller, down likewise below.
        if (st.lastIn < 0.0f || span == 0.0f) break;  // the first value only tells where the controller is
        const float u = std::clamp((st.position - c.min) / span, 0.0f, 1.0f);
        const float last = st.lastIn;
        float nu = u;
        if (x > last) nu = last >= 1.0f ? 1.0f : u + (x - last) * (1.0f - u) / (1.0f - last);
        else if (x < last) nu = last <= 0.0f ? 0.0f : u - (last - x) * u / last;
        pos = c.min + std::clamp(nu, 0.0f, 1.0f) * span;
        break;
      }
    }
    st.lastIn = x;
    if (pos == st.position) continue;
    st.position = pos;
    ++stats_.controls;
    const float value = c.curved ? static_cast<float>(dsp::evalCurve(c.curve, pos)) : pos;
    if (const uint32_t wi = c.writeIndex; c.param != kNoControlParam) {  // VP.13b (L13): stamped, O(1)
      if (wi < writeStamp_.size() && writeStamp_[wi] == controlSerial_) {
        controlWrites_[writeAt_[wi]].value = value;
      } else if (wi < writeStamp_.size() && numControlWrites_ < controlWrites_.size()) {
        writeStamp_[wi] = controlSerial_;
        writeAt_[wi] = numControlWrites_;
        controlWrites_[numControlWrites_++] = {c.param, value};
      } else {
        ++stats_.controlDrops;
      }
    }
    // VP.13b (L11): the mapping's newest feedback of this block (pushed by flushFeedback).
    const ControlFeedback fb{c.tag, pos, value};
    if (const uint32_t fi = c.feedIndex; fi < feedStamp_.size() && feedStamp_[fi] == controlSerial_) {
      feed_[feedAt_[fi]] = fb;
    } else if (numFeed_ < feed_.size()) {
      if (fi < feedStamp_.size()) {
        feedStamp_[fi] = controlSerial_;
        feedAt_[fi] = numFeed_;
      }
      feed_[numFeed_++] = fb;
    } else {
      uint32_t j = 0;  // full (a long-stalled UI): replace this mapping's waiting entry, else drop
      while (j < numFeed_ && feed_[j].tag != c.tag) ++j;
      if (j < numFeed_) feed_[j] = fb;
      else ++stats_.controlDrops;
    }
  }
}

bool LiveInput::process(const Block& b) noexcept {  // RT-safe
  const uint64_t epoch = epoch_.load(std::memory_order_acquire);
  const LiveRouteImage* img = current_.load(std::memory_order_acquire);
  blockStart_ = b.start;
  blockFrames_ = std::max<int64_t>(1, b.frames);
  numControlWrites_ = 0;
  if (++controlSerial_ == 0) {  // VP.13b: the stamps' serial wrapped (every 2^32 blocks): no stale stamp may match
    std::fill(writeStamp_.begin(), writeStamp_.end(), 0u);
    std::fill(feedStamp_.begin(), feedStamp_.end(), 0u);
    controlSerial_ = 1;
  }  // VP.9: last block's writes were applied
  now_.store(b.start + static_cast<int64_t>(b.frames), std::memory_order_relaxed);  // T6.9
  // Events emitted, or due before this block and never asked for (no unit ran their slot), are done.
  if (numPending_ != 0) {
    uint32_t o = 0, offs = 0;
    for (uint32_t i = 0; i < numPending_; ++i) {
      const Pending& p = pending_[i];
      if (p.done != 0 || p.time < b.start) continue;
      if (p.e.kind == NoteEventKind::NoteOff) ++offs;
      pending_[o++] = p;
    }
    numPending_ = o;
    numPendingOffs_ = offs;
  }
  updateClock(b);
  bool panicked = false;
  if (const uint32_t pr = panicReq_.load(std::memory_order_acquire); pr != panicSeen_) {  // L16
    panicSeen_ = pr;
    panicked = true;
    for (uint32_t i = numHeld_; i-- > 0;) releaseHeld(i, 0.5f, b.start, nullptr, b);
    sustain_.fill(0);
    bendPos_.fill(0.0f);
    chanPressure_.fill(0.0f);  // VP.10b
    chanTimbre_.fill(kDefaultTimbre);
  }
  // TU.1: a new route image gives a held Keys note its key's new pitch: the note moves there at the block start (a
  // Pitch event that also carries the new identity, as the timeline retunes a sounding drawn note on a sequence swap),
  // keeping its bend. Every tuning edit publishes a new image, a Generator drag step included (the image's key holds
  // the definition); a note whose key kept its Hz is left alone. M6 review L3: held Hz-input notes are never moved
  // (raw pitches, like drawn Hz notes and their recorded identity).
  bool retuned = false;
  if (img != seenRoute_ || epoch != seenRouteEpoch_) {
    seenRoute_ = img;
    seenRouteEpoch_ = epoch;
    if (img != nullptr)
      for (uint32_t s = 0; s < kLiveSources; ++s) {
        portCents_[s] = img->bendCents(s);
        // VP.10: a port in another MPE mode, or another device on its index, starts from the mode's zones.
        if (img->mpe(s) != mpe_[s].mode || img->portSerial(s) != mpe_[s].serial) resetMpe(s, img->mpe(s), img->portSerial(s));
      }
    if (numHeld_ != 0) recaptureHeld(img, b.start);  // T6.9: before the old image (and maybe a ring) can be freed
    if (img != nullptr && numHeld_ != 0) {
      const uint32_t before = numPending_;
      retuneHeld(*img, b);
      retuned = numPending_ != before;
    }
  }
  const uint32_t latency = latency_.load(std::memory_order_relaxed);
  const int64_t latest = b.start + latency + b.frames;  // a stamp from the future plays no later than this
  bool any = false;
  // Nothing pushed since the last drain: one load, no ring touched (the idle cost of live input per block).
  const uint64_t activity = ports_->activity();
  if (activity == seenActivity_) {
    if (numFeed_ != 0) flushFeedback();  // VP.13b (L11): what the ring refused before
    done_.store(epoch, std::memory_order_release);
    return retuned || panicked;
  }
  seenActivity_ = activity;
  for (uint32_t s = 0; s < kLiveSources; ++s) {
    // Read before the ring: everything a loss counted here left in it is played below, in this block.
    const uint64_t lost = ports_->overflows(s);
    SpscRing<RawMidi>& ring = ports_->ring(s);
    RawMidi m;
    // Bounded: at most one ring's worth per block (a producer pushing meanwhile waits for the next block).
    for (uint32_t n = ring.capacity(); n > 0 && ring.tryPop(m); --n) {
      any = true;
      ++stats_.messages;
      int64_t t = b.start;
      bool stale = false;
      if (anchored_ && m.stamp != 0) {
        t = engineTimeOf(m.stamp) + latency;
        stale = t < b.start - staleFrames_;
        if (t < b.start) {
          ++stats_.lateEvents;
          t = b.start;
        }
        t = std::min(t, latest);
      }
      handle(m, t, stale, img, b);
    }
    if (lost != seenOverflow_[s]) {  // messages were lost: no stuck notes, those begun just now included
      seenOverflow_[s] = lost;
      releaseSource(s, b.start, b);
      any = true;
    }
  }
  if (captureDirty_) {  // VP.13b (L17): the movements held back this block
    captureDirty_ = false;
    for (uint32_t i = 0; i < numHeld_; ++i) flushCapture(held_[i]);
  }
  if (numFeed_ != 0) flushFeedback();  // VP.13b (L11)
  done_.store(epoch, std::memory_order_release);
  return any;
}

void LiveInput::emit(uint32_t slot, int64_t sampleTime, uint32_t frames, EventBuffer& out) noexcept {  // RT-safe
  if (numPending_ == 0) return;
  const int64_t end = sampleTime + frames;
  for (uint32_t i = 0; i < numPending_; ++i) {
    Pending& p = pending_[i];
    if (p.slot != slot || p.done != 0 || p.time >= end) continue;  // MT.6: other slots' tasks emit at once: theirs only
    NoteEvent e = p.e;
    e.frame = static_cast<uint32_t>(std::clamp<int64_t>(p.time - sampleTime, 0, static_cast<int64_t>(frames) - 1));
    out.push(e);
    p.done = 1;
  }
}

}  // namespace pq::engine
