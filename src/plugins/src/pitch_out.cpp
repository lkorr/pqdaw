#include "pq/plugins/pitch_out.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace pq::plugins {

namespace {

constexpr int16_t kTimbreCc = 74;
constexpr double kDefault[4] = {0.0, 0.0, engine::kDefaultTimbre, 1.0};  // pitch, pressure, timbre, gain

double keyHz(int16_t key) noexcept { return 440.0 * std::exp2((double(key) - 69.0) / 12.0); }  // RT-safe
double semisAbove(double hz, int16_t key) noexcept {  // RT-safe
  return hz > 0.0 ? 12.0 * std::log2(hz / keyHz(key)) : 0.0;
}
int32_t seven(double v) noexcept {  // RT-safe: 0 … 1 → 0 … 127
  return std::clamp(int32_t(std::lround(v * 127.0)), 0, 127);
}
double unit(float v) noexcept { return v > 0.0f ? (v < 1.0f ? double(v) : 1.0) : 0.0; }  // RT-safe; NaN → 0
double gainOf(float v) noexcept { return v > 0.0f && v < 1e30f ? double(v) : 0.0; }  // RT-safe

}  // namespace

int16_t nearestKey(double hz) noexcept {  // RT-safe
  if (!(hz > 0.0)) return 0;
  const double k = std::round(69.0 + 12.0 * std::log2(hz / 440.0));
  return static_cast<int16_t>(std::clamp(k, 0.0, 127.0));
}

int16_t nearestTableKey(const engine::MtsOutput& out, uint32_t table, double hz, double* centsOff) noexcept {  // RT-safe
  if (!(hz > 0.0) || table >= engine::kMtsTables || !out.used(table)) return -1;
  int16_t best = -1;
  double bestRatio = 0.0;  // max(hz / t, t / hz) ≥ 1: monotonic in |cents|
  for (uint32_t k = 0; k < engine::kMtsKeys; ++k) {
    if (!out.mapped(table, k)) continue;
    const double t = out.hz(table, k);
    if (!(t > 0.0)) continue;
    const double r = hz > t ? hz / t : t / hz;
    if (best < 0 || r < bestRatio) {
      best = static_cast<int16_t>(k);
      bestRatio = r;
    }
  }
  if (best >= 0 && centsOff != nullptr) *centsOff = 1200.0 * std::log2(bestRatio);
  return best;
}

double PitchOut::Ramp::at(int64_t t) const noexcept {  // RT-safe
  if (!active || t >= start + int64_t(len)) return to;
  if (t <= start) return from;
  const double u = double(t - start) / double(len);
  return from + (to - from) * engine::rampShapeAt(static_cast<engine::RampShape>(shape), bend, u);
}

void PitchOut::reset() noexcept {  // RT-safe
  setupDue_ = true;
  clock_ = 0;
  order_ = 0;
  numHeld_ = 0;
  numMoving_ = 0;
  numFree_ = kMaxNotes;
  for (uint32_t i = 0; i < kMaxNotes; ++i) free_[i] = uint16_t(kMaxNotes - 1 - i);
  members_.reset();
  std::fill(std::begin(memberNote_), std::end(memberNote_), -1);
  std::fill(std::begin(chBend_), std::end(chBend_), -1);
  std::fill(std::begin(chPressure_), std::end(chPressure_), -1);
  std::fill(std::begin(chTimbre_), std::end(chTimbre_), -1);
  std::memset(keyUse_, 0, sizeof(keyUse_));
}

PluginEvent* PitchOut::push(uint32_t reserve) noexcept {  // RT-safe
  if (n_ + reserve >= cap_) {
    ++dropped_;
    return nullptr;
  }
  PluginEvent* e = &out_[n_++];
  *e = PluginEvent{};
  return e;
}

int32_t PitchOut::find(uint32_t id) const noexcept {  // RT-safe
  for (uint32_t h = 0; h < numHeld_; ++h)
    if (notes_[held_[h]].id == id) return held_[h];
  return -1;
}

void PitchOut::startMoving(uint32_t slot) noexcept {  // RT-safe
  Note& n = notes_[slot];
  if (n.movingPos >= 0) return;
  n.movingPos = int32_t(numMoving_);
  moving_[numMoving_++] = uint16_t(slot);
}

void PitchOut::stopMoving(uint32_t slot) noexcept {  // RT-safe
  Note& n = notes_[slot];
  if (n.movingPos < 0) return;
  const uint16_t last = moving_[--numMoving_];
  moving_[n.movingPos] = last;
  notes_[last].movingPos = n.movingPos;
  n.movingPos = -1;
}

void PitchOut::setup() noexcept {  // RT-safe: MCM on channel 1, RPN 0 = 48 st on every member
  auto cc = [&](int16_t ch, int16_t num, int32_t v) {
    if (PluginEvent* e = push(0)) {
      e->kind = PluginEvent::Kind::Cc;
      e->channel = ch;
      e->key = num;
      e->value = double(v) / 127.0;
    }
  };
  auto rpn = [&](int16_t ch, int32_t lsb, int32_t msb, int32_t dataLsb, bool withLsb) {
    cc(ch, 101, 0);
    cc(ch, 100, lsb);
    cc(ch, 6, msb);
    if (withLsb) cc(ch, 38, dataLsb);
  };
  rpn(0, 6, tuning::kMpeMembers, 0, false);
  for (int16_t ch = 1; ch <= tuning::kMpeMembers; ++ch) rpn(ch, 0, tuning::kMpeBendSemitones, 0, true);
}

void PitchOut::send(Note& n, Quantity q, double v, uint32_t at) noexcept {  // RT-safe
  switch (mode_) {
    case PitchOutMode::Raw:
    case PitchOutMode::MtsEsp: return;  // VP.11: the plugin's own table tunes it
    case PitchOutMode::Mpe: {
      int32_t* last = q == kPitch ? &chBend_[n.channel] : q == kPressure ? &chPressure_[n.channel]
                      : q == kTimbre ? &chTimbre_[n.channel] : nullptr;
      if (last == nullptr) return;  // note gain: no MPE message (Q?-VP.5-b)
      const int32_t w = q == kPitch ? int32_t(tuning::mpeBend(v)) : seven(v);
      if (w == *last) return;
      PluginEvent* e = push(kPointReserve);
      if (e == nullptr) return;
      e->offset = at;
      e->channel = n.channel;
      if (q == kPitch) {
        e->kind = PluginEvent::Kind::ChannelBend;
        e->value = (double(w) - tuning::kMpeBendCentre) / double(tuning::kMpeBendCentre);
      } else if (q == kPressure) {
        e->kind = PluginEvent::Kind::ChannelPressure;
        e->value = double(w) / 127.0;
      } else {
        e->kind = PluginEvent::Kind::Cc;
        e->key = kTimbreCc;
        e->value = double(w) / 127.0;
      }
      *last = w;
      return;
    }
    case PitchOutMode::Tuning: {
      if (v == n.sent[q]) return;
      PluginEvent* e = push(kPointReserve);
      if (e == nullptr) return;
      e->offset = at;
      e->kind = PluginEvent::Kind::NoteExpression;
      e->expr = q == kPitch ? NoteExpr::Tuning : q == kPressure ? NoteExpr::Pressure
                : q == kTimbre ? NoteExpr::Brightness : NoteExpr::Volume;
      e->channel = n.channel;
      e->key = n.key;
      e->noteId = n.outId;
      e->value = v;
      n.sent[q] = v;
      return;
    }
  }
}

void PitchOut::noteOff(uint32_t slot, uint32_t at, double velocity) noexcept {  // RT-safe
  Note& n = notes_[slot];
  if (PluginEvent* e = push(0)) {
    e->offset = at;
    e->kind = PluginEvent::Kind::NoteOff;
    e->channel = n.channel;
    e->key = n.key;
    e->noteId = n.outId;
    e->value = velocity;
  }
  if (mode_ == PitchOutMode::Mpe && n.channel >= 1) {
    const uint8_t m = uint8_t(n.channel - 1);
    if (memberNote_[m] == int32_t(slot)) {
      members_.release(m);
      memberNote_[m] = -1;
    }
  } else if (mode_ == PitchOutMode::Tuning && keyUse_[n.channel][n.key] > 0) {
    --keyUse_[n.channel][n.key];
  }
  stopMoving(slot);
  const uint16_t last = held_[--numHeld_];
  held_[n.heldPos] = last;
  notes_[last].heldPos = n.heldPos;
  n.heldPos = -1;
  free_[numFree_++] = uint16_t(slot);
}

void PitchOut::releaseAll(uint32_t at) noexcept {  // RT-safe
  while (numHeld_ > 0) noteOff(held_[numHeld_ - 1], at, 0.0);
}

void PitchOut::noteOn(const engine::NoteEvent* ev, uint32_t i, uint32_t count, uint32_t at) noexcept {  // RT-safe
  const engine::NoteEvent& e = ev[i];
  // Room for the note's events and the note-offs after it, else the note is dropped (its later events find nothing).
  if (n_ + 5 + kOffReserve >= cap_) {
    ++dropped_;
    return;
  }
  if (const int32_t old = find(e.noteId); old >= 0) noteOff(uint32_t(old), at, 0.0);  // a reused id: the old one ends
  if (numFree_ == 0) {  // the oldest held note ends
    uint32_t oldest = held_[0];
    for (uint32_t h = 1; h < numHeld_; ++h)
      if (notes_[held_[h]].order < notes_[oldest].order) oldest = held_[h];
    noteOff(oldest, at, 0.0);
    ++stolen_;
  }
  // Initial values: the note-on's, then expression steps of this note at the same frame (a producer's start values).
  double v[kQuantities] = {e.hz, 0.0, engine::kDefaultTimbre, gainOf(e.gain)};
  for (uint32_t j = i + 1; j < count && ev[j].frame == e.frame; ++j) {
    const engine::NoteEvent& x = ev[j];
    if (x.noteId != e.noteId || x.rampFrames != 0) continue;
    if (x.kind == engine::NoteEventKind::Pitch && x.hz > 0.0f) v[kPitch] = x.hz;
    else if (x.kind == engine::NoteEventKind::Pressure) v[kPressure] = unit(x.gain);
    else if (x.kind == engine::NoteEventKind::Timbre) v[kTimbre] = unit(x.gain);
    else if (x.kind == engine::NoteEventKind::Gain && (x.flags & engine::kNoteEventIfSynced) == 0) v[kGain] = gainOf(x.gain);
  }
  const uint32_t slot = free_[--numFree_];
  Note& n = notes_[slot];
  n = Note{};
  n.id = e.noteId;
  n.outId = int32_t(e.noteId & 0x7FFFFFFFu);
  n.order = order_++;
  if (mode_ == PitchOutMode::MtsEsp) {  // VP.11: the nearest key of the channel's table; no retune
    double off = 0.0;
    const int16_t k = mts_ != nullptr ? nearestTableKey(*mts_, mtsChannel_, v[kPitch], &off) : int16_t{-1};
    n.key = k >= 0 ? k : nearestKey(v[kPitch]);
    if (k >= 0 && off > kMtsOffTableCents) ++offTable_;
    n.channel = mtsChannel_;
  } else {
    n.key = mode_ == PitchOutMode::Raw && e.key >= 0 && e.key <= 127 ? e.key : nearestKey(v[kPitch]);
  }
  v[kPitch] = mode_ == PitchOutMode::Raw || mode_ == PitchOutMode::MtsEsp ? 0.0 : semisAbove(v[kPitch], n.key);
  for (uint32_t q = 0; q < kQuantities; ++q) {
    n.q[q].to = v[q];
    n.sent[q] = kDefault[q];
  }
  n.heldPos = int32_t(numHeld_);
  held_[numHeld_++] = uint16_t(slot);
  switch (mode_) {
    case PitchOutMode::Mpe: {
      const tuning::MpeChannels::Take t = members_.take(n.order);
      if (t.stole && memberNote_[t.member] >= 0) {  // the member's note (the oldest) ends on it, which stays taken
        const int32_t old = memberNote_[t.member];
        memberNote_[t.member] = -1;
        noteOff(uint32_t(old), at, 0.0);
        ++stolen_;
      }
      memberNote_[t.member] = int32_t(slot);
      n.channel = uint8_t(t.member + 1);
      send(n, kPitch, v[kPitch], at);  // the channel's bend, CC 74 and pressure before the note-on
      send(n, kTimbre, v[kTimbre], at);
      send(n, kPressure, v[kPressure], at);
      break;
    }
    case PitchOutMode::Tuning: {
      uint8_t ch = 0;
      while (ch < 15 && keyUse_[ch][n.key] > 0) ++ch;
      n.channel = ch;
      if (keyUse_[ch][n.key] < 255) ++keyUse_[ch][n.key];
      break;
    }
    case PitchOutMode::Raw:
    case PitchOutMode::MtsEsp: break;
  }
  if (PluginEvent* o = push(kOffReserve - 1)) {
    o->offset = at;
    o->kind = PluginEvent::Kind::NoteOn;
    o->channel = n.channel;
    o->key = n.key;
    o->noteId = n.outId;
    o->value = std::clamp(double(e.velocity), 0.0, 1.0);
  }
  if (mode_ == PitchOutMode::Tuning)  // the expressions after the note-on (they address a sounding note)
    for (uint32_t q = 0; q < kQuantities; ++q) send(n, Quantity(q), v[q], at);
}

void PitchOut::expression(const engine::NoteEvent& e, uint32_t at) noexcept {  // RT-safe
  if (mode_ == PitchOutMode::Raw || mode_ == PitchOutMode::MtsEsp) return;
  Quantity q = kPitch;
  double target = 0;
  switch (e.kind) {
    case engine::NoteEventKind::Pitch: q = kPitch; break;
    case engine::NoteEventKind::Pressure: q = kPressure, target = unit(e.gain); break;
    case engine::NoteEventKind::Timbre: q = kTimbre, target = unit(e.gain); break;
    case engine::NoteEventKind::Gain:
      if ((e.flags & engine::kNoteEventIfSynced) != 0) return;  // a unison merge's conditional step: not ours
      q = kGain, target = gainOf(e.gain);
      break;
    default: return;
  }
  if (q == kGain && mode_ == PitchOutMode::Mpe) return;  // Q?-VP.5-b
  const int32_t s = find(e.noteId);
  if (s < 0) return;
  Note& n = notes_[s];
  if (q == kPitch) {
    if (!(e.hz > 0.0f)) return;
    target = semisAbove(e.hz, n.key);
  }
  const int64_t t = clock_ + at;
  Ramp& r = n.q[q];
  if (e.rampFrames == 0) {
    r.active = false;
    r.to = target;
    send(n, q, target, at);
  } else {
    r.from = r.at(t);
    r.to = target;
    r.start = t;
    r.len = e.rampFrames;
    r.shape = q == kPitch ? e.rampShape : 0;
    r.bend = q == kPitch ? static_cast<int8_t>(e.rampBend) : 0;
    r.active = true;
    startMoving(uint32_t(s));
  }
  // A note with no ramp left stops moving (its last point was sent when its ramp ended).
  if (n.movingPos >= 0) {
    bool any = false;
    for (const Ramp& x : n.q) any = any || x.active;
    if (!any) stopMoving(uint32_t(s));
  }
}

void PitchOut::points(uint32_t at) noexcept {  // RT-safe: every moving note's values at frame `at`
  const int64_t t = clock_ + at;
  for (uint32_t k = 0; k < numMoving_;) {
    const uint16_t slot = moving_[k];
    Note& n = notes_[slot];
    bool any = false;
    for (uint32_t q = 0; q < kQuantities; ++q) {
      Ramp& r = n.q[q];
      if (!r.active) continue;
      send(n, Quantity(q), r.at(t), at);
      if (t >= r.start + int64_t(r.len)) r.active = false;  // its target sent: the ramp is over
      else any = true;
    }
    if (any) ++k;
    else stopMoving(slot);  // (the last moved into k)
  }
}

uint32_t PitchOut::run(PitchOutMode mode, const engine::EventList* list, uint32_t frames, PluginEvent* out, uint32_t n,
                       uint32_t cap) noexcept {  // RT-safe
  out_ = out;
  n_ = n;
  cap_ = cap;
  if (mode != mode_) {
    releaseAll(0);
    mode_ = mode;
    members_.reset();
    std::fill(std::begin(memberNote_), std::end(memberNote_), -1);
    setupDue_ = true;
  }
  if (mode_ == PitchOutMode::Mpe && setupDue_) {
    setup();
    setupDue_ = false;
  }
  const engine::NoteEvent* ev = list != nullptr ? list->events : nullptr;
  const uint32_t count = list != nullptr ? list->count : 0;
  const uint32_t last = frames > 0 ? frames - 1 : 0;
  uint32_t i = 0;
  auto apply = [&](uint32_t at) {
    const engine::NoteEvent& e = ev[i];
    switch (e.kind) {
      case engine::NoteEventKind::NoteOn: noteOn(ev, i, count, at); break;
      case engine::NoteEventKind::NoteOff:
        if (const int32_t s = find(e.noteId); s >= 0) noteOff(uint32_t(s), at, std::clamp(double(e.velocity), 0.0, 1.0));
        break;
      case engine::NoteEventKind::AllNotesOff:
      case engine::NoteEventKind::AllSoundOff: releaseAll(at); break;
      case engine::NoteEventKind::Sync: break;  // lane copies: the voice engine's, nothing a plugin hears
      default: expression(e, at); break;
    }
  };
  for (uint32_t g = 0; g < frames; g += kPitchOutStride) {
    if (numMoving_ > 0 && mode_ != PitchOutMode::Raw && mode_ != PitchOutMode::MtsEsp) points(g);
    const uint32_t end = std::min(g + kPitchOutStride, frames);
    for (; i < count && std::min(ev[i].frame, last) < end; ++i) apply(std::min(ev[i].frame, last));
  }
  for (; i < count; ++i) apply(last);  // (frames == 0)
  clock_ += frames;
  return n_;
}

}  // namespace pq::plugins
