// TF.1: note transformations — see pq/document/edit_transform.h.
//
// Every transform but Quantize-on-the-grid and Time builds a PLAN: one Out per note it keeps (in the set's order, so
// outs[i] is v[i] until copies are appended) and one per copy, each with its start, length, velocity and pitch.
// applyPlan turns it into one batch: the notes without an Out deleted (deleteNotes: members re-anchored), the kept ones
// updated (a JI anchor moved in time keeps its warps where they are in the clip; a re-pitched note loses its written
// identity), the copies added with their source's curves and JI structure (copiedCurves / copyJi, as duplicateNotes).
// Cost: O(n log n) in the set's notes plus resolving the clip's pitches once (the ops that order by pitch).

#include "pq/document/edit_transform.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <string>

#include "edit_common.h"
#include "pq/document/pitch_resolve.h"

namespace pq::doc::ops {

using namespace detail;
using tuning::PitchId;
using tuning::PitchKind;
using tuning::Rational;

namespace {

constexpr Ticks k16th = kPpq / 4;
constexpr double kInf = std::numeric_limits<double>::infinity();

int64_t floorDiv(int64_t a, int64_t b) {
  const int64_t q = a / b;
  return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

// splitmix64: a tiny, portable, well-mixed stream (the same numbers on every machine).
struct Rng {
  uint64_t s;
  explicit Rng(uint32_t seed) : s(uint64_t{seed}) { s = next(); }  // (a mixed start: seeds n and n + 1 are unrelated)
  uint64_t next() {
    uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  double unit() { return static_cast<double>(next() >> 11) * 0x1.0p-53; }  // [0, 1)
  double signedUnit() { return 2.0 * unit() - 1.0; }                        // [−1, 1)
  uint32_t below(uint32_t n) { return static_cast<uint32_t>(next() % n); }
};

bool member(const PitchId& p) noexcept { return p.kind() == PitchKind::Ratio && p.anchorKind() == tuning::AnchorKind::Note; }

// The set an op acts on, in the clip's order (start, id).
struct Set {
  ClipFound found;
  std::vector<Note> v;
  const NoteClip& clip() const { return *found.clip; }
  // The earliest tick a note the op places before `n` may start: the clip's content start, or n's own start if earlier.
  Ticks floorFor(const Note& n) const { return std::min(n.start, found.clip->contentStart); }
};

Result<Set> gather(const Project& p, ClipRef clip, std::span<const NoteKey> keys) {
  Result<ClipFound> f = findClip(p, clip);
  if (!f) return std::move(f).error();
  Set s{std::move(*f), {}};
  const NoteClip& c = *s.found.clip;
  if (keys.empty()) {
    s.v.assign(c.notes.begin(), c.notes.end());
    return s;
  }
  std::vector<NoteKey> k(keys.begin(), keys.end());
  std::sort(k.begin(), k.end(), [](const NoteKey& a, const NoteKey& b) { return a.id < b.id; });
  k.erase(std::unique(k.begin(), k.end(), [](const NoteKey& a, const NoteKey& b) { return a.id == b.id; }), k.end());
  s.v.reserve(k.size());
  for (const NoteKey& key : k) {
    const Note* n = c.notes.locate(key);
    if (!n) return notFound("note not found");
    s.v.push_back(*n);
  }
  std::sort(s.v.begin(), s.v.end(), [](const Note& a, const Note& b) { return keyOf(a) < keyOf(b); });
  return s;
}

// Pitch: the set's notes' cents (resolved once; +inf when unresolvable) and stepping in the clip's tuning.
struct Pitches {
  std::optional<tuning::Tuning> tuning;
  std::vector<GroupStepFundamental> groups;
  std::vector<std::pair<NoteId, double>> hz;  // every note of the clip, by id
  std::vector<double> cents;                  // the set's, parallel to Set::v

  PitchStepContext ctx() const { return {tuning ? &*tuning : nullptr, nullptr, std::nullopt, groups}; }
  PitchId stepped(const PitchId& p, int32_t steps) const {
    if (steps == 0) return p;
    const std::optional<PitchId> r = stepPitch(p, steps, StepUnit::Grid, ctx());
    return r ? *r : p;
  }
  double hzOf(NoteId id) const {
    const auto it = std::lower_bound(hz.begin(), hz.end(), id, [](const auto& x, NoteId k) { return x.first < k; });
    return it != hz.end() && it->first == id ? it->second : 0.0;
  }
  // The cents of `q`, a pitch a copy of `from` (cents `fromCents`) would get: Key notes 100 ¢ per key from `from` (a
  // MIDI clip's keys rise with their number whatever the input map), the others resolved in the clip's tuning.
  double centsOfPitch(const PitchId& q, const Note& from, double fromCents) const {
    if (q.kind() == PitchKind::Key) {
      if (from.pitch.kind() != PitchKind::Key) return kInf;
      return fromCents + 100.0 * (q.key() - from.pitch.key()) + static_cast<double>(q.keyOffsetCents() - from.pitch.keyOffsetCents());
    }
    if (!tuning) return kInf;
    tuning::ResolveContext rc;
    if (member(q)) rc.anchorHz = hzOf(NoteId{q.anchorId()});
    const std::optional<double> h = tuning::resolveHzDouble(q, *tuning, rc);
    return h && *h > 0.0 ? 1200.0 * std::log2(*h) : kInf;
  }
};

Pitches pitchesOf(const Project& p, const Set& s) {
  Pitches out;
  if (Result<tuning::Tuning> t = clipTuning(p, s.found)) out.tuning = std::move(*t);
  out.groups = groupStepFundamentals(s.clip());
  const ClipPitches cp = resolveClipPitches(p, s.found.path, s.clip());
  out.hz.reserve(cp.notes.size());
  for (const NotePitch& np : cp.notes) out.hz.emplace_back(np.note, np.hz.value_or(0.0));
  std::sort(out.hz.begin(), out.hz.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  out.cents.reserve(s.v.size());
  for (const Note& n : s.v) {
    const double h = out.hzOf(n.id);
    out.cents.push_back(h > 0.0 ? 1200.0 * std::log2(h) : kInf);
  }
  return out;
}

// The runs of notes with one start (v is in start order): [first, first + count).
struct Run {
  size_t first = 0, count = 0;
};
std::vector<Run> runsOf(const std::vector<Note>& v) {
  std::vector<Run> out;
  for (size_t i = 0; i < v.size();) {
    size_t j = i + 1;
    while (j < v.size() && v[j].start == v[i].start) ++j;
    out.push_back({i, j - i});
    i = j;
  }
  return out;
}

// The run's note indices by pitch (ascending; unresolvable last; ties by id).
std::vector<size_t> byPitch(const Run& r, const std::vector<Note>& v, const std::vector<double>& cents, bool down = false) {
  std::vector<size_t> o(r.count);
  std::iota(o.begin(), o.end(), r.first);
  std::stable_sort(o.begin(), o.end(), [&](size_t a, size_t b) {
    if (cents[a] != cents[b]) {
      if (cents[a] == kInf || cents[b] == kInf) return cents[a] < cents[b];  // unresolvable last either way
      return down ? cents[a] > cents[b] : cents[a] < cents[b];
    }
    return v[a].id < v[b].id;
  });
  return o;
}

// A rate: kPpq / perBeat, or the editor's grid lines.
struct Rate {
  Ticks fixed = 0;
  const Grid* grid = nullptr;
  Ticks origin = 0;
  Ticks after(Ticks t) const { return fixed > 0 ? t + fixed : grid->lineAfter(t + origin) - origin; }
};
Result<Rate> rateOf(int32_t perBeat, const TransformContext& c) {
  if (perBeat < 0 || perBeat > kMaxPerBeat) return invalid("rate out of range");
  if (perBeat > 0) return Rate{kPpq / perBeat, nullptr, 0};
  if (!c.grid || !c.grid->enabled()) return invalid("the grid is off");
  return Rate{0, c.grid, c.gridOrigin};
}

struct Out {
  size_t src = 0;
  bool copy = false;
  Ticks start = 0, length = 1;
  float velocity = 100.0f;
  PitchId pitch;
};
Out keep(const std::vector<Note>& v, size_t i) { return {i, false, v[i].start, v[i].length, v[i].velocity, v[i].pitch}; }
std::vector<Out> keepAll(const std::vector<Note>& v) {
  std::vector<Out> outs;
  outs.reserve(v.size());
  for (size_t i = 0; i < v.size(); ++i) outs.push_back(keep(v, i));
  return outs;
}
Out copyOf(const std::vector<Note>& v, size_t i, Ticks start, Ticks length) {
  Out o = keep(v, i);
  o.copy = true;
  o.start = start;
  o.length = length;
  return o;
}

float clampVelocity(double v) { return static_cast<float>(std::clamp(v, 1.0, 127.0)); }

EditResult applyPlan(const Project& p, IdSource& ids, ClipRef clip, const Set& s, const std::vector<Out>& outs,
                     std::string_view label) {
  Edit e = makeEdit(std::string(label));
  e.noteClip = clip;
  const std::vector<Note>& v = s.v;
  std::vector<int64_t> mover(v.size(), -1);
  for (size_t k = 0; k < outs.size(); ++k) {
    if (outs[k].src >= v.size()) return invalid("transform: bad plan");
    if (outs[k].copy) continue;
    if (mover[outs[k].src] >= 0) return invalid("transform: a note placed twice");
    mover[outs[k].src] = static_cast<int64_t>(k);
  }
  for (const Out& o : outs)
    if (o.copy && mover[o.src] < 0) return invalid("transform: a copy of a dropped note");
  Scratch sc(p);
  // 1. The notes the plan drops.
  {
    std::vector<NoteKey> gone;
    for (size_t i = 0; i < v.size(); ++i)
      if (mover[i] < 0) gone.push_back(keyOf(v[i]));
    if (!gone.empty()) {
      EditResult d = deleteNotes(p, clip, gone);
      if (!d) return d;
      for (const Command& cmd : d->batch().commands) PQ_DOC_TRY(sc.push(cmd));
    }
  }
  // 2. The kept notes: what the plan changed (a pitch the plan did not change stays as the deletes left it).
  std::vector<NoteKey> now(v.size());
  {
    Result<ClipFound> f = findClip(*sc.snap, clip);
    if (!f) return std::move(f).error();
    const NoteClip& cc = *f->clip;
    UpdateNotes u{clip, {}};
    std::vector<std::pair<NoteId, Ticks>> moved;
    for (size_t i = 0; i < v.size(); ++i) {
      if (mover[i] < 0) continue;
      const Out& o = outs[static_cast<size_t>(mover[i])];
      const Note* n = cc.notes.locate(keyOf(v[i]));
      if (!n) return notFound("note not found");
      Note m = *n;
      m.start = o.start;
      m.length = std::max<Ticks>(o.length, 1);
      m.velocity = clampVelocity(o.velocity);
      if (!(o.pitch == v[i].pitch)) m.pitch = o.pitch;
      PQ_DOC_TRY(checkTick(m.start, "note start"));
      PQ_DOC_TRY(validateNote(m));
      if (m.start != n->start) moved.emplace_back(n->id, m.start - n->start);
      if (!(m == *n)) u.updates.push_back({keyOf(*n), m});
      now[i] = keyOf(m);
    }
    Batch b;
    if (!u.updates.empty()) b.commands.push_back(std::move(u));
    dropRepitchedWritten(b, clip, cc);
    if (cc.groups && !moved.empty()) {
      std::sort(moved.begin(), moved.end());
      JiGroupList list(jiGroupsOf(cc).begin(), jiGroupsOf(cc).end());
      bool changed = false;
      for (JiGroup& gr : list) {
        const auto it = std::lower_bound(moved.begin(), moved.end(), gr.anchor, [](const auto& x, NoteId k) { return x.first < k; });
        if (it == moved.end() || it->first != gr.anchor || gr.warps.empty()) continue;
        gr.warps = shiftedWarps(gr.warps, it->second);
        changed = true;
      }
      if (changed) b.commands.push_back(SetJiGroups{clip, std::move(list)});
    }
    for (Command& cmd : b.commands) PQ_DOC_TRY(sc.push(std::move(cmd)));
  }
  for (const Out& o : outs)
    if (!o.copy) e.notes.push_back(now[o.src]);
  // 3. The copies, with their sources' curves and JI structure.
  if (std::any_of(outs.begin(), outs.end(), [](const Out& o) { return o.copy; })) {
    Result<ClipFound> f = findClip(*sc.snap, clip);
    if (!f) return std::move(f).error();
    const NoteClip& cc = *f->clip;
    AddNotes a{clip, {}};
    std::vector<NoteId> sources;
    for (const Out& o : outs) {
      if (!o.copy) continue;
      if (a.notes.size() >= kMaxArpNotes) return invalid("the transform would make too many notes");
      const Note* n = cc.notes.locate(now[o.src]);
      if (!n) return notFound("note not found");
      Note m = *n;
      m.id = ids.note();
      m.start = o.start;
      m.length = std::max<Ticks>(o.length, 1);
      m.velocity = clampVelocity(o.velocity);
      if (!(o.pitch == v[o.src].pitch)) m.pitch = o.pitch;
      PQ_DOC_TRY(checkTick(m.start, "note start"));
      PQ_DOC_TRY(validateNote(m));
      sources.push_back(n->id);
      a.notes.push_back(m);
    }
    Result<std::optional<SetNoteCurves>> carried = copiedCurves(clip, cc, noteCurvesOf(cc), sources, a.notes);
    if (!carried) return std::move(carried).error();
    Result<CopiedJi> cj = copyJi(clip, cc, JiSource{jiGroupsOf(cc), notesWrittenOf(cc)}, sources, a.notes, ids);
    if (!cj) return std::move(cj).error();
    e.jiGroups = cj->made;
    for (const Note& m : a.notes) e.notes.push_back(keyOf(m));
    sc.done.push_back(std::move(a));
    if (*carried) sc.done.push_back(std::move(**carried));
    if (cj->groups) sc.done.push_back(std::move(*cj->groups));
    if (cj->written) sc.done.push_back(std::move(*cj->written));
  }
  batchOf(e).commands = std::move(sc.done);
  return e;
}

// The next LATER start of the set after each note (−1: none), v in start order.
std::vector<Ticks> nextStarts(const std::vector<Note>& v) {
  std::vector<Ticks> out(v.size(), -1);
  size_t next = 0;
  for (size_t i = 0; i < v.size(); ++i) {
    while (next < v.size() && v[next].start <= v[i].start) ++next;
    if (next < v.size()) out[i] = v[next].start;
  }
  return out;
}

}  // namespace

std::string_view transformName(TransformKind k) noexcept {
  switch (k) {
    case TransformKind::Arpeggiate: return "Arpeggiate";
    case TransformKind::Strum: return "Strum";
    case TransformKind::Ornament: return "Ornament";
    case TransformKind::Recombine: return "Recombine";
    case TransformKind::Quantize: return "Quantize";
    case TransformKind::Span: return "Span";
    case TransformKind::Connect: return "Connect";
    case TransformKind::Velocity: return "Velocity";
    case TransformKind::Humanize: return "Humanize";
    case TransformKind::Reverse: return "Reverse";
    case TransformKind::Invert: return "Invert";
    case TransformKind::Time: return "Time";
  }
  return "Transform";
}

EditResult arpeggiateTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                               const ArpeggiateParams& a, const TransformContext& c) {
  Result<Rate> rate = rateOf(a.rate, c);
  if (!rate) return std::move(rate).error();
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const std::vector<Note>& v = set->v;
  const Pitches pp = pitchesOf(p, *set);
  const int32_t gate = std::clamp(a.gate, 5, 100), distance = std::clamp(a.distance, -24, 24);
  Rng rng(a.seed);
  std::vector<Out> outs;
  std::vector<Ticks> slots;
  std::vector<uint8_t> used;
  for (const Run& r : runsOf(v)) {
    if (r.count < 2) {
      outs.push_back(keep(v, r.first));
      continue;
    }
    const std::vector<size_t> order = byPitch(r, v, pp.cents, a.style == ArpeggiateParams::Style::Down);
    const size_t m = order.size();
    Ticks end = 0;
    for (size_t i : order) end = std::max(end, v[i].start + v[i].length);
    slots.clear();
    for (Ticks t = v[r.first].start; t < end;) {
      slots.push_back(t);
      if (outs.size() + slots.size() > kMaxArpNotes) return invalid("the arpeggio would make too many notes");
      const Ticks nt = rate->after(t);
      if (nt <= t) break;
      t = nt;
    }
    slots.push_back(end);
    used.assign(m, 0);
    const size_t period = a.style == ArpeggiateParams::Style::UpDown ? 2 * m - 2 : m;
    size_t last = m;  // Random: the previous pick (no immediate repeat)
    for (size_t k = 0; k + 1 < slots.size(); ++k) {
      size_t idx = k % period;
      if (a.style == ArpeggiateParams::Style::UpDown && idx >= m) idx = period - idx;
      if (a.style == ArpeggiateParams::Style::Random) {
        idx = rng.below(static_cast<uint32_t>(m));
        if (idx == last) idx = (idx + 1 + rng.below(static_cast<uint32_t>(m - 1))) % m;
        last = idx;
      }
      const size_t src = order[idx];
      const int64_t pass = static_cast<int64_t>(k / period);
      const Ticks len = std::max<Ticks>((slots[k + 1] - slots[k]) * gate / 100, 1);
      Out o = copyOf(v, src, slots[k], len);
      o.copy = used[idx] != 0;
      used[idx] = 1;
      o.pitch = pp.stepped(v[src].pitch, static_cast<int32_t>(std::clamp<int64_t>(pass * distance, -1024, 1024)));
      outs.push_back(o);
    }
  }
  // (A chord note never picked has no Out: it is deleted.)
  return applyPlan(p, ids, clip, *set, outs, "Arpeggiate");
}

EditResult strumTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes, const StrumParams& s) {
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const std::vector<Note>& v = set->v;
  const Pitches pp = pitchesOf(p, *set);
  const int32_t amount = std::clamp(s.amount, -400, 400);
  const double e = std::exp2(std::clamp(s.tension, -100, 100) / 50.0);
  const double gap = std::abs(amount) * static_cast<double>(k16th) / 100.0;
  std::vector<Out> outs = keepAll(v);
  for (const Run& r : runsOf(v)) {
    if (r.count < 2) continue;
    const std::vector<size_t> order = byPitch(r, v, pp.cents, amount < 0);
    const double n1 = static_cast<double>(order.size() - 1), total = gap * n1;
    for (size_t k = 0; k < order.size(); ++k) {
      Out& o = outs[order[k]];
      const Ticks off = static_cast<Ticks>(std::llround(total * std::pow(static_cast<double>(k) / n1, e)));
      const Ticks end = o.start + o.length;
      o.start += off;
      o.length = std::max<Ticks>(end - o.start, 1);
    }
  }
  return applyPlan(p, ids, clip, *set, outs, "Strum");
}

EditResult ornamentTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                             const OrnamentParams& o) {
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const std::vector<Note>& v = set->v;
  const bool grace = o.mode == OrnamentParams::Mode::Grace;
  const Pitches pp = grace ? pitchesOf(p, *set) : Pitches{};
  const Ticks pos = std::max<Ticks>(static_cast<Ticks>(std::clamp(o.position, 5, 200)) * k16th / 100, 1);
  const double vel = std::clamp(o.velocity, 1, 200) / 100.0;
  const int32_t count = grace ? std::clamp(o.count, 1, 4) : 1;
  int32_t pitch = std::clamp(o.pitch, -12, 12);
  if (pitch == 0) pitch = 1;
  const int32_t chance = std::clamp(o.chance, 0, 100);
  Rng rng(o.seed);
  std::vector<Out> outs = keepAll(v);
  for (size_t i = 0; i < v.size(); ++i) {
    const double roll = rng.unit() * 100.0;  // drawn for every note: a note's ornament does not depend on the chance
    if (roll >= chance) continue;
    for (int32_t j = 0; j < count; ++j) {
      const int32_t k = count - j;  // grace notes before the note, the first k = count positions early
      const Ticks start = v[i].start - k * pos;
      if (start < set->floorFor(v[i])) continue;
      Out c = copyOf(v, i, start, pos);
      c.velocity = static_cast<float>(v[i].velocity * vel);
      if (grace) {
        int32_t steps = static_cast<int32_t>(std::lround(static_cast<double>(pitch) * k / count));
        if (steps == 0) steps = pitch > 0 ? 1 : -1;
        c.pitch = pp.stepped(v[i].pitch, steps);
      }
      outs.push_back(c);
    }
  }
  return applyPlan(p, ids, clip, *set, outs, "Ornament");
}

EditResult recombineTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                              const RecombineParams& r) {
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const std::vector<Note>& v = set->v;
  const Pitches pp = pitchesOf(p, *set);
  std::vector<size_t> order;  // time order, then pitch
  for (size_t i = 0; i < v.size(); ++i)
    if (r.dim != RecombineParams::Dim::Pitch || !member(v[i].pitch)) order.push_back(i);
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
    if (v[a].start != v[b].start) return v[a].start < v[b].start;
    return pp.cents[a] < pp.cents[b];
  });
  const size_t n = order.size();
  std::vector<size_t> from(n);  // position k takes the value of position from[k]
  std::iota(from.begin(), from.end(), size_t{0});
  if (n > 1) {
    switch (r.mode) {
      case RecombineParams::Mode::Rotate: {
        const int64_t rot = std::clamp(r.rotate, -16, 16), nn = static_cast<int64_t>(n);
        for (size_t k = 0; k < n; ++k) {
          const int64_t x = static_cast<int64_t>(k) - rot;
          from[k] = static_cast<size_t>(x - floorDiv(x, nn) * nn);  // the value `rot` places earlier
        }
        break;
      }
      case RecombineParams::Mode::Shuffle: {
        Rng rng(r.seed);
        for (size_t k = n - 1; k > 0; --k) std::swap(from[k], from[rng.below(static_cast<uint32_t>(k + 1))]);
        break;
      }
      case RecombineParams::Mode::Mirror:
        for (size_t k = 0; k < n; ++k) from[k] = n - 1 - k;
        break;
    }
  }
  std::vector<Out> outs = keepAll(v);
  for (size_t k = 0; k < n; ++k) {
    Out& o = outs[order[k]];
    const Note& src = v[order[from[k]]];
    switch (r.dim) {
      case RecombineParams::Dim::Pitch: o.pitch = src.pitch; break;
      case RecombineParams::Dim::Rhythm: o.start = src.start; break;
      case RecombineParams::Dim::Length: o.length = src.length; break;
      case RecombineParams::Dim::Velocity: o.velocity = src.velocity; break;
    }
  }
  return applyPlan(p, ids, clip, *set, outs, "Recombine");
}

EditResult quantizeTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                             const QuantizeParams& q, const TransformContext& c) {
  const int amount = std::clamp(q.amount, 0, 100);
  const QuantizeMode mode = q.ends ? QuantizeMode::StartEnd : QuantizeMode::StartOnly;
  if (q.grid == 0) {
    if (!c.grid || !c.grid->enabled()) return invalid("the grid is off");
    return quantizeNotes(p, clip, notes, *c.grid, c.gridOrigin, amount, mode);
  }
  Result<Rate> rate = rateOf(q.grid, c);
  if (!rate) return std::move(rate).error();
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const Ticks step = rate->fixed, origin = c.gridOrigin;
  auto toward = [&](Ticks t) {  // the nearest line (ties later), `amount` % of the way
    const Ticks line = floorDiv(t + origin + step / 2, step) * step - origin;
    return t + (line - t) * amount / 100;
  };
  std::vector<Out> outs = keepAll(set->v);
  for (Out& o : outs) {
    const Ticks end = o.start + o.length;
    o.start = toward(o.start);
    o.length = q.ends ? std::max<Ticks>(toward(end) - o.start, 1) : o.length;
  }
  return applyPlan(p, ids, clip, *set, outs, "Quantize");
}

EditResult spanTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes, const SpanParams& s) {
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const std::vector<Note>& v = set->v;
  const std::vector<Ticks> next = nextStarts(v);
  std::vector<Out> outs = keepAll(v);
  for (size_t i = 0; i < v.size(); ++i) {
    const Ticks dist = next[i] >= 0 ? next[i] - v[i].start : -1;
    Ticks len = v[i].length;
    switch (s.mode) {
      case SpanParams::Mode::Legato:
        if (dist > 0) len = dist - dist * std::clamp(s.gap, 0, 90) / 100;
        break;
      case SpanParams::Mode::Staccato: len = (dist > 0 ? dist : v[i].length) * std::clamp(s.staccato, 5, 100) / 100; break;
      case SpanParams::Mode::Fixed: len = static_cast<Ticks>(std::clamp(s.fixed, 1, 64)) * k16th; break;
      case SpanParams::Mode::Scale: len = v[i].length * std::clamp(s.scale, 10, 400) / 100; break;
    }
    outs[i].length = std::max<Ticks>(len, 1);
  }
  return applyPlan(p, ids, clip, *set, outs, "Span");
}

EditResult connectTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                            const ConnectParams& k, const TransformContext& c) {
  Result<Rate> rate = rateOf(k.rate, c);
  if (!rate) return std::move(rate).error();
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const std::vector<Note>& v = set->v;
  const Pitches pp = pitchesOf(p, *set);
  const int32_t density = std::clamp(k.density, 0, 100);
  Rng rng(k.seed);
  // The line: each start's highest (resolvable) note.
  std::vector<size_t> line;
  for (const Run& r : runsOf(v)) {
    size_t top = r.first;
    for (size_t i = r.first; i < r.first + r.count; ++i)
      if (pp.cents[i] != kInf && (pp.cents[top] == kInf || pp.cents[i] > pp.cents[top])) top = i;
    line.push_back(top);
  }
  std::vector<Out> outs = keepAll(v);
  std::vector<PitchId> passing;
  std::vector<Ticks> slots;
  for (size_t t = 0; t + 1 < line.size(); ++t) {
    const size_t a = line[t], b = line[t + 1];
    const double ca = pp.cents[a], cb = pp.cents[b];
    if (ca == kInf || cb == kInf || std::abs(cb - ca) < 1e-6) continue;
    const int32_t dir = cb > ca ? 1 : -1;
    passing.clear();
    for (int32_t s = 1; s <= 256; ++s) {  // the steps strictly between the two pitches
      const std::optional<PitchId> q = stepPitch(v[a].pitch, dir * s, StepUnit::Grid, pp.ctx());
      if (!q) break;
      const double cq = pp.centsOfPitch(*q, v[a], ca);
      if (!(dir * (cq - ca) > 1e-6 && dir * (cb - cq) > 1e-6)) break;
      passing.push_back(*q);
    }
    slots.clear();
    for (Ticks st = rate->after(v[a].start); st < v[b].start;) {
      slots.push_back(st);
      if (slots.size() > kMaxArpNotes) return invalid("too many passing notes");
      const Ticks nt = rate->after(st);
      if (nt <= st) break;
      st = nt;
    }
    const size_t q = std::min(slots.size(), passing.size());
    if (q == 0) continue;
    Ticks first = -1;
    for (size_t j = 0; j < q; ++j) {
      const double draw = rng.unit() * 100.0;
      if (draw >= density) continue;
      // Spread over the passing pitches (all of them when there are slots enough), on the last q slots.
      const size_t idx = q == passing.size() ? j : std::min(passing.size() - 1, ((j + 1) * (passing.size() + 1)) / (q + 1) - 1);
      const size_t slot = slots.size() - q + j;
      const Ticks st = slots[slot], en = slot + 1 < slots.size() ? slots[slot + 1] : v[b].start;
      Out o = copyOf(v, a, st, std::max<Ticks>(en - st, 1));
      o.pitch = passing[idx];
      outs.push_back(o);
      if (first < 0) first = st;
    }
    if (first >= 0) outs[a].length = std::max<Ticks>(std::min(outs[a].length, first - v[a].start), 1);
  }
  return applyPlan(p, ids, clip, *set, outs, "Connect");
}

EditResult velocityTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                             const VelocityParams& vp) {
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const std::vector<Note>& v = set->v;
  std::vector<Out> outs = keepAll(v);
  if (v.empty()) return applyPlan(p, ids, clip, *set, outs, "Velocity");
  switch (vp.mode) {
    case VelocityParams::Mode::Ramp: {
      const Ticks lo = v.front().start, hi = v.back().start;
      const double e = std::exp2(std::clamp(vp.curve, -100, 100) / 50.0);
      const double from = std::clamp(vp.from, 1, 127), to = std::clamp(vp.to, 1, 127);
      for (Out& o : outs) {
        const double x = hi > lo ? static_cast<double>(o.start - lo) / static_cast<double>(hi - lo) : 0.0;
        o.velocity = clampVelocity(std::round(from + (to - from) * std::pow(x, e)));
      }
      break;
    }
    case VelocityParams::Mode::Random: {
      Rng rng(vp.seed);
      const double range = std::clamp(vp.range, 0, 127);
      for (Out& o : outs) o.velocity = clampVelocity(std::round(o.velocity + range * rng.signedUnit()));
      break;
    }
    case VelocityParams::Mode::Compress: {
      double mean = 0.0;
      for (const Note& n : v) mean += n.velocity;
      mean /= static_cast<double>(v.size());
      const double f = 1.0 - std::clamp(vp.amount, -100, 100) / 100.0;
      for (Out& o : outs) o.velocity = clampVelocity(std::round(mean + (o.velocity - mean) * f));
      break;
    }
  }
  return applyPlan(p, ids, clip, *set, outs, "Velocity");
}

EditResult humanizeTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                             const HumanizeParams& h) {
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const std::vector<Note>& v = set->v;
  Rng rng(h.seed);
  const double timing = std::clamp(h.timing, 0, 100) * static_cast<double>(k16th) / 100.0;
  const double vel = std::clamp(h.velocity, 0, 127), len = std::clamp(h.length, 0, 100) / 100.0;
  std::vector<Out> outs = keepAll(v);
  for (size_t i = 0; i < v.size(); ++i) {
    const double dt = rng.signedUnit(), dv = rng.signedUnit(), dl = rng.signedUnit();  // three per note, always
    Out& o = outs[i];
    o.start = std::max(set->floorFor(v[i]), v[i].start + static_cast<Ticks>(std::llround(timing * dt)));
    o.velocity = clampVelocity(std::round(v[i].velocity + vel * dv));
    o.length = std::max<Ticks>(static_cast<Ticks>(std::llround(static_cast<double>(v[i].length) * (1.0 + len * dl))), 1);
  }
  return applyPlan(p, ids, clip, *set, outs, "Humanize");
}

EditResult reverseTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes) {
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const std::vector<Note>& v = set->v;
  Ticks lo = kMaxTicks, hi = -kMaxTicks;
  for (const Note& n : v) {
    lo = std::min(lo, n.start);
    hi = std::max(hi, n.start + n.length);
  }
  std::vector<Out> outs = keepAll(v);
  for (Out& o : outs) o.start = lo + hi - (o.start + o.length);
  return applyPlan(p, ids, clip, *set, outs, "Reverse");
}

EditResult invertTransform(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes, const InvertParams& in) {
  Result<Set> set = gather(p, clip, notes);
  if (!set) return std::move(set).error();
  const std::vector<Note>& v = set->v;
  int64_t size = 0;
  if (Result<tuning::Tuning> t = clipTuning(p, set->found)) {
    if (const tuning::Edo* e = t->edo()) size = e->n();
    else if (const tuning::Mos* m = t->mos()) size = m->size();
    else if (const tuning::Scale* s = t->scale()) size = s->size();
  }
  auto absDeg = [&](const PitchId& q) { return int64_t{q.equave()} * size + q.degree(); };
  // Each kind's lowest and highest.
  int64_t dLo = std::numeric_limits<int64_t>::max(), dHi = std::numeric_limits<int64_t>::min();
  int64_t kLo = dLo, kHi = dHi;
  double cLo = kInf, cHi = -kInf;
  std::optional<Rational> rLo, rHi;
  for (const Note& n : v) {
    switch (n.pitch.kind()) {
      case PitchKind::Degree:
        if (size > 0) dLo = std::min(dLo, absDeg(n.pitch)), dHi = std::max(dHi, absDeg(n.pitch));
        break;
      case PitchKind::Key: kLo = std::min<int64_t>(kLo, n.pitch.key()), kHi = std::max<int64_t>(kHi, n.pitch.key()); break;
      case PitchKind::Cents: cLo = std::min(cLo, n.pitch.cents()), cHi = std::max(cHi, n.pitch.cents()); break;
      case PitchKind::Ratio:
        if (member(n.pitch)) break;
        if (!rLo || n.pitch.ratio() < *rLo) rLo = n.pitch.ratio();
        if (!rHi || *rHi < n.pitch.ratio()) rHi = n.pitch.ratio();
        break;
    }
  }
  using Axis = InvertParams::Axis;
  auto sum = [&](auto lo, auto hi) { return in.axis == Axis::Middle ? lo + hi : in.axis == Axis::Lowest ? lo + lo : hi + hi; };
  std::vector<Out> outs = keepAll(v);
  for (size_t i = 0; i < v.size(); ++i) {
    const PitchId& q = v[i].pitch;
    switch (q.kind()) {
      case PitchKind::Degree: {
        if (size <= 0) break;
        const int64_t d = sum(dLo, dHi) - absDeg(q);
        const int64_t e = floorDiv(d, size);
        if (e < std::numeric_limits<int32_t>::min() || e > std::numeric_limits<int32_t>::max()) break;
        outs[i].pitch = PitchId::fromDegree(static_cast<int32_t>(d - e * size), static_cast<int32_t>(e));
        break;
      }
      case PitchKind::Key: {
        const int64_t k = sum(kLo, kHi) - q.key();
        if (k >= 0 && k <= tuning::kMaxPitchKey) outs[i].pitch = PitchId::fromKey(static_cast<int32_t>(k), q.keyOffsetCents());
        break;
      }
      case PitchKind::Cents: outs[i].pitch = PitchId::fromCents(sum(cLo, cHi) - q.cents()); break;
      case PitchKind::Ratio: {
        if (member(q)) break;  // follows its anchor (the group keeps its ratios)
        const Rational a = in.axis == Axis::Highest ? *rHi : *rLo, b = in.axis == Axis::Lowest ? *rLo : *rHi;
        const std::optional<Rational> ab = tuning::mul(a, b);
        const std::optional<Rational> r = ab ? tuning::div(*ab, q.ratio()) : std::nullopt;
        if (r && r->isPositive()) outs[i].pitch = PitchId::fromRatio(*r, q.anchorKind(), q.anchorId());
        break;
      }
    }
  }
  return applyPlan(p, ids, clip, *set, outs, "Invert");
}

EditResult transformNotes(const Project& p, IdSource& ids, ClipRef clip, std::span<const NoteKey> notes,
                          const TransformParams& t, const TransformContext& c) {
  switch (t.kind) {
    case TransformKind::Arpeggiate: return arpeggiateTransform(p, ids, clip, notes, t.arpeggiate, c);
    case TransformKind::Strum: return strumTransform(p, ids, clip, notes, t.strum);
    case TransformKind::Ornament: return ornamentTransform(p, ids, clip, notes, t.ornament);
    case TransformKind::Recombine: return recombineTransform(p, ids, clip, notes, t.recombine);
    case TransformKind::Quantize: return quantizeTransform(p, ids, clip, notes, t.quantize, c);
    case TransformKind::Span: return spanTransform(p, ids, clip, notes, t.span);
    case TransformKind::Connect: return connectTransform(p, ids, clip, notes, t.connect, c);
    case TransformKind::Velocity: return velocityTransform(p, ids, clip, notes, t.velocity);
    case TransformKind::Humanize: return humanizeTransform(p, ids, clip, notes, t.humanize);
    case TransformKind::Reverse: return reverseTransform(p, ids, clip, notes);
    case TransformKind::Invert: return invertTransform(p, ids, clip, notes, t.invert);
    case TransformKind::Time: return scaleNotesTime(p, clip, notes, std::clamp(t.time.num, 1, kMaxTimeScale), std::clamp(t.time.den, 1, kMaxTimeScale));
  }
  return invalid("unknown transform");
}

EditResult transformClips(const Project& p, IdSource& ids, std::span<const TransformTarget> targets, const TransformParams& t,
                          const Grid* grid) {
  Edit out = makeEdit(std::string(transformName(t.kind)));
  bool first = true;
  for (const TransformTarget& tg : targets) {
    EditResult r = transformNotes(p, ids, tg.clip, tg.notes, t, TransformContext{grid, tg.gridOrigin});
    if (!r) return r;
    if (first) {
      out.noteClip = r->noteClip;
      out.notes = r->notes;
      out.jiGroups = r->jiGroups;
      first = false;
    }
    if (!r->empty()) batchOf(out).commands.push_back(std::move(r->command));
  }
  return out;
}

}  // namespace pq::doc::ops
