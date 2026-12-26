// TW.1: the notes through a change of their tuning (pq/document/tuning_notes.h describes it).

#include "pq/document/tuning_notes.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <string>
#include <utility>

#include "degree_lattice.h"
#include "edit_common.h"
#include "pq/document/drum_kit.h"
#include "pq/document/pitch_resolve.h"
#include "pq/meta/sampler.h"

namespace pq::doc {

using namespace detail;
using tuning::PitchId;
using tuning::PitchKind;

namespace {

// A smaller difference is none (a ratio against the same step written in cents).
constexpr double kSamePitchCents = 1e-3;

double referenceCents(const TuningDef& d) { return 1200.0 * std::log2(d.referenceHz); }

}  // namespace

int64_t notesPerEquave(const TuningDef& def) noexcept {
  if (const tuning::Edo* e = def.edo()) return static_cast<int64_t>(e->n());
  if (const tuning::MosParams* m = def.mos()) return static_cast<int64_t>(m->n) * std::max(1, m->periodsPerEquave);
  if (const ScaleDef* s = def.scale()) return static_cast<int64_t>(s->scale.pitches.size());
  return 0;
}

bool picksByKey(const Project& p, const Track& t) {
  for (const DevicePtr& d : t.devices) {
    if (!isMetaDevice(*d) || metaDeviceType(*d) != "sampler") continue;
    const DeviceValue* mode = d->setting("mode");
    const double v = mode != nullptr ? mode->value : meta::samplerType().settings[meta::kSmpMode].def;
    if (std::lround(v) == static_cast<long>(meta::SamplerMode::Slice)) return true;
  }
  return !drumKits(p, t).empty();
}

struct TuningNotes::Base {
  TuningDef def;
  tuning::Tuning built;
  double reference = 0.0;  // referenceCents
  DegreeLattice lattice() const { return DegreeLattice::of(built); }
};

// One change of the number of notes: every note's way from where it began to its place in the new tuning.
class TuningNotes::Step {
public:
  // `old`: the session so far (null: it begins with this step). `drag`: the session as the open drag began, when the new
  // tuning has the number of notes the drag began with (else null). `here`: the tuning the document holds now.
  Step(const State* old, const State* drag, std::shared_ptr<const Base> here, const tuning::Tuning& to, double toReference, State& next)
      : old_(old), drag_(drag), here_(std::move(here)), to_(DegreeLattice::of(to)), toReference_(toReference), next_(next) {
    if (old_ != nullptr) next_.bases = old_->bases;
    spots_.resize(next_.bases.size());
  }

  struct Remapped {
    std::vector<NoteUpdate> updates;
    std::optional<NoteWrittenList> written;  // the whole list
    bool empty() const noexcept { return updates.empty() && !written; }
  };

  Remapped clip(const NoteClip& c) {
    Remapped out;
    const ClipRecs* was = recsOf(old_, c.id);
    const ClipRecs* held = recsOf(drag_, c.id);
    ClipRecs recs;
    sounding_.clear();
    for (const Note& n : c.notes) {
      if (n.pitch.kind() != PitchKind::Degree) continue;
      double from = 0.0;
      const Rec r = follow(n.id, n.pitch, was != nullptr ? &was->notes : nullptr, held != nullptr ? &held->notes : nullptr, from);
      recs.notes.push_back(r);
      count(n, r.last, from);
      const PitchId to = PitchId::fromDegree(r.last.degree, r.last.equave);
      if (to == n.pitch) continue;
      Note m = n;
      m.pitch = to;
      out.updates.push_back(NoteUpdate{keyOf(n), m});
    }
    const std::span<const NoteWritten> written = notesWrittenOf(c);
    for (size_t i = 0; i < written.size(); ++i) {
      const NoteWritten& w = written[i];
      if (w.written.kind() != PitchKind::Degree) continue;
      double from = 0.0;
      const Rec r = follow(w.note, w.written, was != nullptr ? &was->written : nullptr, held != nullptr ? &held->written : nullptr, from);
      recs.written.push_back(r);
      const PitchId to = PitchId::fromDegree(r.last.degree, r.last.equave);
      if (to == w.written) continue;
      if (!out.written) out.written = *c.written;
      (*out.written)[i].written = to;
    }
    if (recs.notes.empty() && recs.written.empty()) return out;
    const auto byNote = [](const Rec& a, const Rec& b) { return a.note < b.note; };
    std::sort(recs.notes.begin(), recs.notes.end(), byNote);
    std::sort(recs.written.begin(), recs.written.end(), byNote);
    next_.clips.insert_or_assign(c.id.value, std::move(recs));
    return out;
  }

private:
  struct Spot {
    double from = 0.0;  // where the degree of the base sounds (cents above 1 Hz)
    Degree nearest;     // … and the degree of the new tuning nearest to it
  };
  struct Sounding {
    Ticks end = 0;
    double from = 0.0;
  };

  static const ClipRecs* recsOf(const State* s, ClipId clip) {
    if (s == nullptr) return nullptr;
    const auto it = s->clips.find(clip.value);
    return it != s->clips.end() ? &it->second : nullptr;
  }
  static const Rec* recOf(const std::vector<Rec>* v, NoteId note) {
    if (v == nullptr) return nullptr;
    const auto it = std::lower_bound(v->begin(), v->end(), note.value, [](const Rec& r, uint32_t id) { return r.note < id; });
    return it != v->end() && it->note == note.value ? &*it : nullptr;
  }

  // The base of a note that begins now.
  uint32_t hereBase() {
    if (!hereIndex_) {
      const auto it = std::find_if(next_.bases.begin(), next_.bases.end(), [&](const auto& b) { return b->def == here_->def; });
      hereIndex_ = static_cast<uint32_t>(it - next_.bases.begin());
      if (it == next_.bases.end()) {
        next_.bases.push_back(here_);
        spots_.emplace_back();
      }
    }
    return *hereIndex_;
  }

  const Spot& spot(uint32_t base, Degree d) {
    const Base& b = *next_.bases[base];
    const DegreeLattice l = b.lattice();
    const int64_t abs = static_cast<int64_t>(d.equave) * l.size + d.degree;
    const auto [it, fresh] = spots_[base].try_emplace(abs);
    if (fresh) {
      it->second.from = l.centsOf(abs) + b.reference;
      const int64_t to = to_.nearest(it->second.from - toReference_);
      const int64_t e = floorDiv(to, to_.size);
      it->second.nearest = fitsI32(e) ? Degree{static_cast<int32_t>(to - e * to_.size), static_cast<int32_t>(e)} : d;
    }
    return it->second;
  }

  Rec follow(NoteId note, const PitchId& pitch, const std::vector<Rec>* was, const std::vector<Rec>* held, double& from) {
    const Degree at{pitch.degree(), pitch.equave()};
    Rec r;
    r.note = note.value;
    if (const Rec* o = recOf(was, note); o != nullptr && o->last == at) {
      r.base = o->base;
      r.first = o->first;
    } else {
      r.base = hereBase();
      r.first = at;
    }
    const Spot& s = spot(r.base, r.first);
    from = s.from;
    const Rec* h = recOf(held, note);
    // A tuning with as many notes as the one it began in gives it its number back, as if it had never been elsewhere.
    r.last = h != nullptr ? h->last : next_.bases[r.base]->lattice().size == to_.size ? r.first : s.nearest;
    return r;
  }

  void count(const Note& n, Degree now, double from) {
    const int64_t abs = static_cast<int64_t>(now.equave) * to_.size + now.degree;
    const double cents = std::abs(to_.centsOf(abs) + toReference_ - from);
    NotesReport& rep = next_.report;
    ++rep.notes;
    if (cents > kSamePitchCents) {
      ++rep.moved;
      rep.maxCents = std::max(rep.maxCents, cents);
    }
    // (the notes come in the order they start)
    const auto [it, fresh] = sounding_.try_emplace(abs, Sounding{n.start + n.length, from});
    if (fresh) return;
    if (n.start < it->second.end && std::abs(it->second.from - from) > kSamePitchCents) ++rep.shared;
    it->second = Sounding{std::max(it->second.end, n.start + n.length), from};
  }

  const State* old_;
  const State* drag_;
  std::shared_ptr<const Base> here_;
  DegreeLattice to_;
  double toReference_;
  State& next_;
  std::optional<uint32_t> hereIndex_;
  std::vector<std::unordered_map<int64_t, Spot>> spots_;  // per base, by absolute degree
  std::unordered_map<int64_t, Sounding> sounding_;        // of the clip, by absolute degree of the new tuning
};

bool TuningNotes::holds(const State& s, TuningId id, const TuningDef& def) const noexcept {
  return s.tuning == id && s.def && *s.def == def;
}

Result<ops::Edit> TuningNotes::change(const Project& now, TuningId id, const TuningDef& to, NotesRule rule,
                                      std::string_view label) {
  pending_ = Pending::None;
  const TuningSlot* slot = findTuning(now, id);
  if (slot == nullptr) return notFound("tuning not found");
  const bool goesOn = holds(state_, id, slot->def);
  ops::Edit e = ops::detail::makeEdit(std::string(label));
  e.tunings.push_back(id);
  Batch& b = ops::detail::batchOf(e);
  b.commands.push_back(SetTuningDef{id, to});
  if (rule == NotesRule::KeepNumber || notesPerEquave(to) == notesPerEquave(slot->def)) {
    pending_ = gesture_ && goesOn && rule == NotesRule::KeepPitch ? Pending::Keep : Pending::Restart;
    pendingTuning_ = id;
    return e;
  }

  Result<tuning::Tuning> target = buildTuning(to);
  if (!target) return std::move(target).error();
  Result<tuning::Tuning> cur = buildTuning(slot->def);
  if (!cur) return std::move(cur).error();
  auto here = std::make_shared<const Base>(Base{slot->def, std::move(cur).value(), referenceCents(slot->def)});
  next_ = State{};
  const bool back = goesOn && gesture_ && gesture_->def && gesture_->tuning == id && notesPerEquave(*gesture_->def) == notesPerEquave(to);
  Step step(goesOn ? &state_ : nullptr, back ? &*gesture_ : nullptr, std::move(here), *target, referenceCents(to), next_);

  forEachTrack(now, [&](const Track& t, const Track*) {
    if (t.kind != TrackKind::Midi || (t.clips.empty() && t.takes.empty())) return;
    const std::optional<TrackPath> path = findTrack(now, t.id);
    if (!path) return;
    std::optional<bool> keyed;  // asked once, for a track with a clip in the tuning
    const auto touched = [&](const NoteClip* c) {
      if (c == nullptr || c->mode == NoteClipMode::Midi || effectiveTuningRef(now, *path, c).main != id) return false;
      if (!keyed) keyed = picksByKey(now, t);
      return !*keyed;
    };
    for (const ClipSlot& s : t.clips) {
      if (!touched(s.clip.get())) continue;
      Step::Remapped m = step.clip(*s.clip);
      const ClipRef ref{t.id, s.id};
      if (!m.updates.empty()) b.commands.push_back(UpdateNotes{ref, std::move(m.updates)});
      if (m.written) b.commands.push_back(SetNotesWritten{ref, std::move(*m.written)});
    }
    // No command reaches into a take lane: one whose notes move is replaced, in its place.
    for (size_t i = 0; i < t.takes.size(); ++i) {
      const TakeLane& lane = *t.takes[i];
      std::shared_ptr<TakeLane> copy;
      for (size_t k = 0; k < lane.clips.size(); ++k) {
        const ClipPtr& c = lane.clips[k].clip;
        if (!touched(c.get())) continue;
        const Step::Remapped m = step.clip(*c);
        if (m.empty()) continue;
        std::vector<NoteKey> keys;
        std::vector<Note> notes;
        keys.reserve(m.updates.size());
        notes.reserve(m.updates.size());
        for (const NoteUpdate& u : m.updates) {
          keys.push_back(u.key);
          notes.push_back(u.note);
        }
        NoteClip n = withNotes(*c, c->notes.edited(keys, notes));
        if (m.written) n.written = std::make_shared<const NoteWrittenList>(*m.written);
        if (!copy) copy = std::make_shared<TakeLane>(lane);
        copy->clips[k].clip = std::make_shared<const NoteClip>(std::move(n));
      }
      if (!copy) continue;
      b.commands.push_back(RemoveTakeLane{t.id, lane.id});
      b.commands.push_back(AddTakeLane{t.id, std::move(copy), static_cast<uint32_t>(i)});
      if (t.auditionTake == lane.id) b.commands.push_back(SetAuditionTake{t.id, lane.id});
    }
  });
  pending_ = Pending::Replace;
  pendingTuning_ = id;
  return e;
}

void TuningNotes::applied(const Project& now) {
  const Pending what = std::exchange(pending_, Pending::None);
  if (what == Pending::None) return;
  if (what == Pending::Restart) state_ = State{};
  if (what == Pending::Replace) state_ = std::exchange(next_, State{});
  state_.tuning = pendingTuning_;
  // As the document has it: a generator set as a param may leave a region hint another one.
  const TuningSlot* slot = findTuning(now, pendingTuning_);
  state_.def = slot != nullptr ? std::optional<TuningDef>(slot->def) : std::nullopt;
}

void TuningNotes::beginGesture(const Project& now, TuningId id) {
  pending_ = Pending::None;
  const TuningSlot* slot = findTuning(now, id);
  if (slot == nullptr) {
    state_ = State{};
  } else if (!holds(state_, id, slot->def)) {
    state_ = State{};
    state_.tuning = id;
    state_.def = slot->def;
  }
  gesture_ = state_;
}

void TuningNotes::commitGesture(const Project& now) {
  if (!gesture_) return;
  const State from = std::exchange(gesture_, std::nullopt).value_or(State{});
  if (!from.def || !state_.def || from.tuning != state_.tuning || *from.def == *state_.def) return;
  if (notesPerEquave(*from.def) == notesPerEquave(*state_.def)) {
    State anew;
    anew.tuning = state_.tuning;
    anew.def = std::move(state_.def);
    state_ = std::move(anew);
    return;
  }
  // The steps since the last change of the number moved the pitches without a look at the notes: measured once, now.
  const TuningSlot* slot = findTuning(now, state_.tuning);
  if (slot == nullptr) return;
  const Result<tuning::Tuning> t = buildTuning(slot->def);
  if (!t) return;
  const DegreeLattice to = DegreeLattice::of(*t);
  const double reference = referenceCents(slot->def);
  NotesReport& rep = state_.report;
  rep.moved = 0;
  rep.maxCents = 0.0;
  for (const auto& entry : state_.clips)
    for (const Rec& r : entry.second.notes) {
      const Base& b = *state_.bases[r.base];
      const DegreeLattice l = b.lattice();
      const double was = l.centsOf(static_cast<int64_t>(r.first.equave) * l.size + r.first.degree) + b.reference;
      const double is = to.centsOf(static_cast<int64_t>(r.last.equave) * to.size + r.last.degree) + reference;
      if (std::abs(is - was) <= kSamePitchCents) continue;
      ++rep.moved;
      rep.maxCents = std::max(rep.maxCents, std::abs(is - was));
    }
}

void TuningNotes::cancelGesture() {
  pending_ = Pending::None;
  if (!gesture_) return;
  state_ = std::move(*gesture_);
  gesture_.reset();
}

}  // namespace pq::doc
