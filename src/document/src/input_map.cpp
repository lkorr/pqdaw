// Live note input → note identities (T6.1): pq/document/input_map.h.
#include "pq/document/input_map.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "pq/tuning/scala.h"

namespace pq::doc {

namespace {
// Degree identity of absolute degree d in a tuning of `size` degrees per equave (floor division).
std::optional<tuning::PitchId> degreeId(int64_t d, int64_t size) noexcept {
  if (size < 1) return std::nullopt;
  int64_t q = d / size, r = d % size;
  if (r < 0) {
    r += size;
    --q;
  }
  if (q < std::numeric_limits<int32_t>::min() || q > std::numeric_limits<int32_t>::max()) return std::nullopt;
  return tuning::PitchId::fromDegree(static_cast<int32_t>(r), static_cast<int32_t>(q));
}
}  // namespace

tuning::PitchId freezeHz(double hz, double referenceHz) noexcept {
  return tuning::PitchId::fromCents(1200.0 * std::log2(hz / referenceHz));
}

tuning::PitchId freezeHz(double hz, const TuningDef& def) noexcept { return freezeHz(hz, def.referenceHz); }

InputPitch InputPitchMap::resolved(const tuning::PitchId& id) const { return resolvedIn(*play_, id); }

InputPitch InputPitchMap::resolvedIn(const tuning::Tuning& t, const tuning::PitchId& id) const {
  // The drawn note's resolution (resolveTrackPitches → ClipResolver for an identity naming no note).
  const NotePitch np = resolvePitch(id, t, signal_);
  InputPitch out;
  out.id = id;
  if (!np.hz) return out;
  out.hz = *np.hz;
  out.follow = np.follow;
  out.signal = np.signal;
  out.degree = np.degree;
  out.equave = np.equave;
  if (np.keyDegree) out.noteDegree = static_cast<float>(*np.keyDegree);
  out.mapped = true;
  return out;
}

InputPitch InputPitchMap::hzPitch(double hz) const {
  if (!(hz > 0.0) || !std::isfinite(hz)) return {};
  return resolved(freezeHz(hz, referenceHz_));
}

InputPitch InputPitchMap::keysPitch(const tuning::PitchId& degree) const {
  if (input_.mode == NoteInputMode::Keys) return resolved(degree);
  const InputPitch k = resolvedIn(*tuning_, degree);  // Hz mode: that degree's Hz in the document's tuning, frozen
  return k.mapped ? hzPitch(k.hz) : k;
}

std::optional<tuning::PitchId> InputPitchMap::nearestDegree(double hz) const {
  const InputPitch c = resolvedIn(*tuning_, freezeHz(hz, referenceHz_));
  if (!c.mapped || std::isnan(c.noteDegree)) return std::nullopt;
  return degreeId(static_cast<int64_t>(std::llround(static_cast<double>(c.noteDegree))), size_);
}

InputPitch InputPitchMap::twelveTet(int64_t key, double bendCents) const {
  const double hz = twelveTetHz(static_cast<double>(key));
  if (input_.mode == NoteInputMode::Hz && input_.keyMap == InputKeyMap::TwelveTetHz)
    return hzPitch(hz * std::exp2(bendCents / 1200.0));
  const std::optional<tuning::PitchId> d = nearestDegree(hz);
  if (!d) return {};
  if (input_.mode == NoteInputMode::Keys) return resolved(*d);
  const InputPitch k = resolvedIn(*tuning_, *d);
  return k.mapped ? hzPitch(k.hz * std::exp2(bendCents / 1200.0)) : k;
}

InputPitch InputPitchMap::atNoteOn(uint8_t key, double bendCents) const {
  const InputPitch& k = at(key);
  if (input_.mode == NoteInputMode::Keys || !k.mapped || bendCents == 0.0 || !std::isfinite(bendCents)) return k;
  // Hz mode: the key's (unbent) Hz with the bend frozen in. The entry's identity is that Hz frozen (its `hz` is the
  // static Hz in play_, which differs only while the node table lags the document).
  const double keyHz = referenceHz_ * std::exp2(k.id.cents() / 1200.0);
  return hzPitch(keyHz * std::exp2(bendCents / 1200.0));
}

InputPitch InputPitchMap::pitchForDegree(int64_t d) const {
  if (input_.keyMap == InputKeyMap::TwelveTetNearest || input_.keyMap == InputKeyMap::TwelveTetHz) {
    if (d < -(int64_t{1} << 40) || d > (int64_t{1} << 40)) return {};
    return twelveTet(60 + d, 0.0);
  }
  const std::optional<tuning::PitchId> id = degreeId(d, size_);
  return id ? keysPitch(*id) : InputPitch{};
}

InputPitch InputPitchMap::atHz(double hz, double snapCents) const {
  if (!(hz > 0.0) || !std::isfinite(hz)) return {};
  if (input_.mode == NoteInputMode::Keys) {
    if (const std::optional<tuning::PitchId> d = nearestDegree(hz)) {
      const InputPitch k = resolvedIn(*tuning_, *d);
      if (k.mapped && std::fabs(1200.0 * std::log2(k.hz / hz)) <= snapCents) return resolved(*d);
    }
  }
  return hzPitch(hz);  // its id is set even when it resolves to nothing (resolvedIn)
}

std::optional<KeyPitch> InputPitchMap::nearestKey(double hz) const {
  if (!(hz > 0.0) || !std::isfinite(hz) || mappedKeys_.empty()) return std::nullopt;
  auto cents = [&](uint8_t k) { return 1200.0 * std::log2(hz / keys_[k].hz); };
  uint8_t best = mappedKeys_.front();
  if (rising_) {
    // The first mapped key at or above hz, and the one below it.
    const auto it = std::lower_bound(mappedKeys_.begin(), mappedKeys_.end(), hz,
                                     [&](uint8_t k, double h) { return keys_[k].hz < h; });
    if (it == mappedKeys_.end()) best = mappedKeys_.back();
    else if (it == mappedKeys_.begin()) best = *it;
    else best = std::fabs(cents(*(it - 1))) <= std::fabs(cents(*it)) ? *(it - 1) : *it;
  } else {
    double d = std::fabs(cents(best));
    for (const uint8_t k : mappedKeys_)
      if (const double c = std::fabs(cents(k)); c < d) {
        d = c;
        best = k;
      }
  }
  KeyPitch out;
  out.key = best;
  double off = cents(best);
  if (!std::isfinite(off)) return std::nullopt;
  double lo = keys_[mappedKeys_.front()].hz, hi = lo;
  for (const uint8_t k : {mappedKeys_.front(), mappedKeys_.back()}) {
    lo = std::min(lo, keys_[k].hz);
    hi = std::max(hi, keys_[k].hz);
  }
  out.clamped = rising_ ? (hz < lo || hz > hi) : std::fabs(off) > 600.0;
  if (std::fabs(off) > kMaxKeyOffsetCents) {
    off = std::copysign(static_cast<double>(kMaxKeyOffsetCents), off);
    out.clamped = true;
  }
  out.offsetCents = static_cast<float>(off);
  return out;
}

tuning::PitchId InputPitchMap::keyIdentity(int32_t key, float offsetCents) const {
  const InputPitch& k = at(static_cast<uint8_t>(std::clamp(key, 0, 127)));
  const double detune = std::exp2(static_cast<double>(offsetCents) / 1200.0);
  if (!k.mapped) return freezeHz(twelveTetHz(static_cast<double>(key)) * detune, referenceHz_);
  if (offsetCents == 0.0f) return k.id;
  if (k.id.kind() == tuning::PitchKind::Cents) return tuning::PitchId::fromCents(k.id.cents() + static_cast<double>(offsetCents));
  // A detuned degree: its pitch, frozen (a Degree has no detune). The degree's Hz in the document's tuning.
  const InputPitch d = resolvedIn(*tuning_, k.id);
  return freezeHz((d.mapped ? d.hz : k.hz) * detune, referenceHz_);
}

Result<InputPitchMapPtr> buildInputPitchMap(const Project& p, TrackId track, const NoteInput& input,
                                            std::shared_ptr<const tuning::Tuning> signalTuning, const NoteClip* clip) {
  const std::optional<TrackPath> path = findTrack(p, track);
  if (!path) return Error{ErrorCode::NotFound, "buildInputPitchMap: no such track", {}};
  if (trackAt(p, *path).kind != TrackKind::Midi) return Error{ErrorCode::InvalidArgument, "only MIDI tracks take note input", {}};
  const EffectiveTuning eff = effectiveTuningRef(p, *path, clip);
  if (eff.def == nullptr) return Error{ErrorCode::NotFound, "buildInputPitchMap: the track's tuning was not found", {}};
  return buildInputPitchMap(eff, input, std::move(signalTuning));
}

Result<InputPitchMapPtr> buildTuningInputMap(const Project& p, TuningId tuning, const NoteInput& input,
                                             std::shared_ptr<const tuning::Tuning> signalTuning) {  // VP.11
  const TuningSlot* slot = findTuning(p, tuning);
  if (slot == nullptr) return Error{ErrorCode::NotFound, "buildTuningInputMap: no such tuning", {}};
  return buildInputPitchMap(EffectiveTuning{&slot->def, slot->id}, input, std::move(signalTuning));
}

Result<InputPitchMapPtr> buildInputPitchMap(const EffectiveTuning& eff, const NoteInput& input,
                                            std::shared_ptr<const tuning::Tuning> signalTuning,
                                            std::shared_ptr<const tuning::Tuning> built) {
  auto map = std::make_shared<InputPitchMap>();
  if (built) {
    map->tuning_ = std::move(built);
  } else {
    Result<tuning::Tuning> b = buildTuning(*eff.def);
    if (!b) return std::move(b).error();
    map->tuning_ = std::make_shared<const tuning::Tuning>(std::move(b.value()));
  }
  map->input_ = input;
  map->referenceHz_ = eff.def->referenceHz;
  map->signal_ = eff.main.valid() && hasTuningSignal(*eff.def) ? eff.main : TuningId{};  // as resolveTrackPitches
  map->play_ = map->signal_.valid() && signalTuning ? std::move(signalTuning) : map->tuning_;
  map->size_ = degreesPerEquave(*map->tuning_);
  const ScaleDef* scale = eff.def->scale();
  const bool kbm = input.keyMap == InputKeyMap::Tuning && scale != nullptr && scale->mapping.has_value();
  const tuning::KeyboardMapping linear = tuning::KeyboardMapping::linear(60);
  for (uint32_t k = 0; k < InputPitchMap::kKeys; ++k) {
    const auto key = static_cast<int32_t>(k);
    InputPitch& out = map->keys_[k];
    switch (input.keyMap) {
      case InputKeyMap::Tuning:
      case InputKeyMap::Consecutive: {
        // tuning::mapKey: the .kbm (an 'x' key is unmapped), else the linear mapping (degree = key − 60).
        const std::optional<tuning::PitchId> d =
            tuning::mapKey(kbm ? *scale->mapping : linear, key, static_cast<int32_t>(std::min<int64_t>(map->size_, INT32_MAX)));
        out = d ? map->keysPitch(*d) : InputPitch{};
        break;
      }
      case InputKeyMap::TwelveTetNearest:
      case InputKeyMap::TwelveTetHz:
        out = map->twelveTet(key, 0.0);
        break;
    }
    if (out.mapped) {  // VP.1: nearestKey's index
      if (!map->mappedKeys_.empty() && !(map->keys_[map->mappedKeys_.back()].hz < out.hz)) map->rising_ = false;
      map->mappedKeys_.push_back(static_cast<uint8_t>(k));
    }
  }
  return InputPitchMapPtr(std::move(map));
}

Result<InputPitchMapPtr> buildInputPitchMap(const Project& p, TrackId track) {
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr) return Error{ErrorCode::NotFound, "buildInputPitchMap: no such track", {}};
  return buildInputPitchMap(p, track, t->noteInput);
}

}  // namespace pq::doc
