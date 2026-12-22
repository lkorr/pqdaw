// GR.2 / GR.12 / GL.4 / GL.5: groove edits (edit_ops.h "Grooves"; docs/plans/BR14.md "GL.5").

#include <algorithm>
#include <cmath>
#include <memory>

#include "edit_common.h"
#include "pq/document/groove.h"
#include "pq/document/edit_notes.h"
#include "pq/document/region_groove.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

bool divided(const Groove& g) { return g.period >= 2 && g.divisions >= 2; }

// `sections` (one groove's, sorted by start) without what lies in `r`: a section it partly covers keeps its whole cycles
// outside, in their phase.
void cutRange(std::vector<GrooveSection>& sections, TickRange r) {
  std::vector<GrooveSection> out;
  out.reserve(sections.size() + 2);
  for (const GrooveSection& o : sections) {
    if (o.range.end <= r.start || o.range.start >= r.end) {
      out.push_back(o);
      continue;
    }
    const Ticks op = grooveLayersPeriod(o.groove);
    // Left: its whole cycles before r.start; right: from its first cycle boundary at or after r.end.
    const Ticks leftEnd = o.range.start + std::max<Ticks>(0, (r.start - o.range.start) / op) * op;
    if (leftEnd > o.range.start) {
      GrooveSection left = o;
      left.range.end = leftEnd;
      out.push_back(std::move(left));
    }
    const Ticks rightStart = o.range.start + (std::max<Ticks>(0, r.end - o.range.start) + op - 1) / op * op;
    if (rightStart < o.range.end) {
      GrooveSection right = o;
      right.range.start = rightStart;
      out.push_back(std::move(right));
    }
  }
  sections = std::move(out);
}

// `sections` with `s` added by addGrooveSection's rules (s already snapped).
void insertSection(std::vector<GrooveSection>& sections, GrooveSection s) {
  cutRange(sections, s.range);
  sections.push_back(std::move(s));
  std::sort(sections.begin(), sections.end(), [](const GrooveSection& a, const GrooveSection& b) { return a.range.start < b.range.start; });
}

// `section` normalised and snapped to whole periods from its start (the end to the nearest one, at least one).
Result<GrooveSection> snapped(GrooveSection section) {
  section.groove = normalizeGrooveLayers(std::move(section.groove));
  const Ticks P = grooveLayersPeriod(section.groove);
  if (P < 2 || !(divided(section.groove.bar) || divided(section.groove.beat))) return invalid("a groove section needs a groove");
  if (section.range.start < 0) return invalid("a groove section starts at or after 0");
  const Ticks span = std::max<Ticks>(section.range.end - section.range.start, 0);
  const Ticks cycles = std::max<Ticks>(1, (span + P / 2) / P);
  section.range.end = section.range.start + cycles * P;
  PQ_DOC_TRY(checkGrooveSection(section));
  return section;
}

void pushSetGroove(Edit& e, const Project& p, const GrooveSlot& next) {
  if (const GrooveSlot* cur = findGroove(p, next.id); cur && !(*cur == next)) batchOf(e).commands.push_back(SetGroove{next});
}

}  // namespace

EditResult addGrooveSection(const Project& p, GrooveId g, GrooveSection section) {
  const GrooveSlot* cur = findGroove(p, g);
  if (!cur) return notFound("groove not found");
  Result<GrooveSection> s = snapped(std::move(section));
  if (!s) return std::move(s).error();
  GrooveSlot next = *cur;
  insertSection(next.sections, std::move(*s));
  next.enabled = true;  // DF.1: an edited groove is heard
  Edit e = makeEdit("Groove Section");
  pushSetGroove(e, p, next);
  return e;
}

EditResult deleteGrooveSection(const Project& p, GrooveId g, Ticks start) {
  const GrooveSlot* cur = findGroove(p, g);
  if (!cur) return notFound("groove not found");
  GrooveSlot next = *cur;
  if (std::erase_if(next.sections, [&](const GrooveSection& r) { return r.range.start == start; }) == 0)
    return notFound("no groove section there");
  Edit e = makeEdit("Delete Groove Section");
  pushSetGroove(e, p, next);
  return e;
}

EditResult setGrooveSections(const Project& p, std::span<const GrooveId> grooves, std::optional<Ticks> removeStart,
                             const GrooveSection& tmpl, std::string label) {
  Result<GrooveSection> s = snapped(tmpl);
  if (!s) return std::move(s).error();
  Edit e = makeEdit(std::move(label));
  for (const GrooveId g : grooves) {
    const GrooveSlot* cur = findGroove(p, g);
    if (!cur) return notFound("groove not found");
    GrooveSlot next = *cur;
    if (removeStart) std::erase_if(next.sections, [&](const GrooveSection& r) { return r.range.start == *removeStart; });
    insertSection(next.sections, *s);
    next.enabled = true;  // DF.1: an edited groove is heard
    pushSetGroove(e, p, next);
  }
  return e;
}

GrooveSection grooveSectionWithLayer(const GrooveSection& cur, GrooveLayer layer, const Groove& g) {
  GrooveSection r = cur;
  Groove n = normalizeGroove(g);
  if (n.period < 2 || n.divisions < 2) n = Groove{};  // one division (or none): the layer goes off
  grooveLayer(r.groove, layer) = std::move(n);
  r.groove = normalizeGrooveLayers(std::move(r.groove));
  if (const Ticks per = grooveLayersPeriod(r.groove); per >= 2 && per != grooveLayersPeriod(cur.groove)) {
    const Ticks len = std::max<Ticks>(cur.range.end - cur.range.start, 0);
    const Ticks cycles = std::max<Ticks>(1, static_cast<Ticks>(std::llround(static_cast<double>(len) / static_cast<double>(per))));
    r.range.end = r.range.start + cycles * per;
  }
  return r;
}

EditResult setGrooveLayer(const Project& p, std::span<const GrooveId> grooves, const GrooveSection& section, GrooveLayer layer,
                          const Groove& groove, std::string label) {
  const GrooveSection r = grooveSectionWithLayer(section, layer, groove);
  if (divided(r.groove.bar) || divided(r.groove.beat)) return setGrooveSections(p, grooves, section.range.start, r, std::move(label));
  // Nothing left to warp: the sections there go.
  Edit e = makeEdit(std::move(label));
  for (const GrooveId g : grooves) {
    const GrooveSlot* cur = findGroove(p, g);
    if (!cur) return notFound("groove not found");
    GrooveSlot next = *cur;
    std::erase_if(next.sections, [&](const GrooveSection& x) { return x.range.start == section.range.start; });
    pushSetGroove(e, p, next);
  }
  return e;
}

EditResult assignGroove(const Project& p, std::span<const TrackId> tracks, GrooveAssignment a, std::string label) {
  if (a.mode == GrooveMode::Main && !findGroove(p, a.main)) return notFound("groove not found");
  if (a.mode != GrooveMode::Main) a.main = {};
  Edit e = makeEdit(std::move(label));
  for (const TrackId t : tracks) {
    const Track* track = findTrackPtr(p, t);
    if (!track) return notFound("track not found");
    if (std::find(e.tracks.begin(), e.tracks.end(), t) != e.tracks.end()) continue;
    e.tracks.push_back(t);
    if (!(track->groove == a)) batchOf(e).commands.push_back(SetTrackGroove{t, a});
  }
  return e;
}

std::string nextGrooveName(const Project& p) {
  for (char c = 'A'; c <= 'Z'; ++c) {
    std::string n = std::string("Groove ") + c;
    if (std::none_of(p.grooves->begin(), p.grooves->end(), [&](const GrooveSlotPtr& g) { return g->name == n; })) return n;
  }
  return "Groove " + std::to_string(p.grooves->size() + 1);
}

EditResult newGroove(const Project& p, IdSource& ids, const GrooveSlot* from, std::span<const TrackId> assignTo, std::string label) {
  // The palette the tuning chips use, by count (a new groove reads apart from the last).
  static constexpr uint32_t kColours[] = {0x7BC67E, 0xC67BB8, 0x5EC4D6, 0xD6705E, 0x9F8BE0, 0xD6C45E};  // lint-static-ok: constant table
  GrooveSlot slot;
  if (from) {
    slot = *from;
    slot.name = from->name + " Copy";
    slot.enabled = true;
  } else {
    slot.name = nextGrooveName(p);
  }
  slot.id = ids.groove();
  if (!from || from->id == p.masterGroove) slot.colour = Colour{kColours[p.grooves->size() % std::size(kColours)]};
  if (from && from->id == p.masterGroove) slot.name = nextGrooveName(p);
  Edit e = makeEdit(std::move(label));
  e.grooves.push_back(slot.id);
  const GrooveId id = slot.id;
  batchOf(e).commands.push_back(AddGroove{std::move(slot)});
  for (const TrackId t : assignTo) {
    if (!findTrack(p, t)) return notFound("track not found");
    batchOf(e).commands.push_back(SetTrackGroove{t, GrooveAssignment::mainGroove(id)});
    e.tracks.push_back(t);
  }
  return e;
}

EditResult setGrooveEnabled(const Project& p, GrooveId g, bool on) {
  const GrooveSlot* cur = findGroove(p, g);
  if (!cur) return notFound("groove not found");
  Edit e = makeEdit(on ? "Groove On" : "Groove Off");
  GrooveSlot next = *cur;
  next.enabled = on;
  pushSetGroove(e, p, next);
  return e;
}

EditResult removeGroove(const Project& p, GrooveId g) {
  if (!findGroove(p, g)) return notFound("groove not found");
  if (g == p.masterGroove) return invalid("the Master groove cannot be removed");
  Edit e = makeEdit("Delete Groove");
  // Its tracks inherit again.
  forEachTrack(p, [&](const Track& t, const Track*) {
    if (t.groove.mode == GrooveMode::Main && t.groove.main == g) batchOf(e).commands.push_back(SetTrackGroove{t.id, GrooveAssignment::inherit()});
  });
  batchOf(e).commands.push_back(RemoveGroove{g});
  return e;
}

Result<GrooveSplit> splitGrooves(const Project& p, IdSource& ids, std::span<const TrackId> tracks) {
  GrooveSplit out;
  std::vector<TrackId> sel;
  for (const TrackId t : tracks) {
    if (!findTrackPtr(p, t)) return notFound("track not found");
    if (std::find(sel.begin(), sel.end(), t) == sel.end()) sel.push_back(t);
  }
  auto selected = [&](TrackId t) { return std::find(sel.begin(), sel.end(), t) != sel.end(); };
  // What a new groove starts from (null: empty), and who plays it.
  struct Part {
    const GrooveSlot* from = nullptr;
    std::vector<TrackId> tracks;
  };
  std::vector<Part> parts;
  for (const TrackId t : sel) {
    const GrooveSlot* g = trackGroove(p, t);
    if (g != nullptr && g->id != p.masterGroove && g->enabled) {
      const std::vector<TrackId> users = grooveUsers(p, g->id);
      if (std::all_of(users.begin(), users.end(), selected)) {  // the selection's alone: edited as it is
        if (std::find(out.grooves.begin(), out.grooves.end(), g->id) == out.grooves.end()) out.grooves.push_back(g->id);
        continue;
      }
    }
    const GrooveSlot* from = g != nullptr && g->enabled && !g->sections.empty() ? g : nullptr;
    auto it = std::find_if(parts.begin(), parts.end(), [&](const Part& x) { return x.from == from; });
    if (it == parts.end()) it = parts.insert(parts.end(), Part{from, {}});
    it->tracks.push_back(t);
  }
  // Parent of each track (the inherit rule below).
  std::vector<std::pair<TrackId, TrackId>> parent;
  forEachTrack(p, [&](const Track& t, const Track* up) { parent.emplace_back(t.id, up != nullptr ? up->id : TrackId{}); });
  auto parentOf = [&](TrackId t) {
    for (const auto& [id, up] : parent)
      if (id == t) return up;
    return TrackId{};
  };
  size_t made = 0;
  for (const Part& part : parts) {
    GrooveSlot base;
    if (part.from != nullptr) base = *part.from;
    Result<Edit> e = newGroove(p, ids, part.from != nullptr ? &base : nullptr, {});
    if (!e) return std::move(e).error();
    AddGroove add = std::get<AddGroove>(e->batch().commands.front().v);
    if (made != 0 || part.from != nullptr) {  // names and colours past the ones this split already took
      Project q = p;
      auto list = std::make_shared<GrooveList>(*p.grooves);
      for (const Command& c : out.commands)
        if (const auto* a = std::get_if<AddGroove>(&c.v)) list->push_back(std::make_shared<const GrooveSlot>(a->slot));
      q.grooves = std::move(list);
      Result<Edit> n = newGroove(q, ids, nullptr, {});
      if (!n) return std::move(n).error();
      const GrooveSlot& fresh = std::get<AddGroove>(n->batch().commands.front().v).slot;
      add.slot.name = fresh.name;
      add.slot.colour = fresh.colour;
    }
    ++made;
    const GrooveId id = add.slot.id;
    out.grooves.push_back(id);
    out.commands.push_back(std::move(add));
    for (const TrackId t : part.tracks) {
      const TrackId up = parentOf(t);
      const bool follows = findTrackPtr(p, t)->groove.mode == GrooveMode::Inherit &&
                           std::find(part.tracks.begin(), part.tracks.end(), up) != part.tracks.end();
      if (!follows) out.commands.push_back(SetTrackGroove{t, GrooveAssignment::mainGroove(id)});
    }
    if (part.from != nullptr)
      for (const AutomationLane* l : grooveLanes(p, part.from->id)) {
        auto lane = std::make_shared<AutomationLane>(*l);
        lane->id = ids.lane();
        lane->param.owner = id.value;
        for (Breakpoint& b : lane->points) b.id = ids.breakpoint();
        std::sort(lane->points.begin(), lane->points.end(), [](const Breakpoint& a, const Breakpoint& b) { return a.tick != b.tick ? a.tick < b.tick : a.id < b.id; });
        out.commands.push_back(AddAutomationLane{part.tracks.front(), std::move(lane)});
      }
  }
  return out;
}

EditResult withGrooveSplit(const Snapshot& p, const GrooveSplit& split, const std::function<EditResult(const Project&)>& edit) {
  if (split.commands.empty()) return edit(*p);
  ChangeSet changes;
  Result<Snapshot> q = apply(p, Command{Batch{"Groove", split.commands}}, changes);
  if (!q) return std::move(q).error();
  EditResult e = edit(**q);
  if (!e || e->empty()) return e;
  Batch& b = batchOf(*e);
  b.commands.insert(b.commands.begin(), split.commands.begin(), split.commands.end());
  return e;
}

EditResult chainEdits(const Project& p, size_t n, const std::function<EditResult(size_t, const Project&)>& step) {
  if (n == 1) return step(0, p);
  Snapshot cur = std::make_shared<const Project>(p);  // (its tracks and lists are shared, not copied)
  Edit out = makeEdit("Groove");
  for (size_t i = 0; i < n; ++i) {
    EditResult e = step(i, *cur);
    if (!e) return e;
    if (e->empty()) continue;
    if (i + 1 < n) {
      ChangeSet changes;
      Result<Snapshot> q = apply(cur, e->command, changes);
      if (!q) return std::move(q).error();
      cur = std::move(*q);
    }
    if (out.empty()) {
      out = std::move(*e);
      continue;
    }
    std::vector<Command>& to = batchOf(out).commands;
    for (Command& c : batchOf(*e).commands) to.push_back(std::move(c));
  }
  return out;
}

EditResult clearGrooveRange(const Project& p, std::span<const GrooveId> grooves, TickRange range, std::string label) {
  Edit e = makeEdit(std::move(label));
  for (const GrooveId g : grooves) {
    const GrooveSlot* cur = findGroove(p, g);
    if (!cur) return notFound("groove not found");
    GrooveSlot next = *cur;
    cutRange(next.sections, range);
    pushSetGroove(e, p, next);
  }
  return e;
}

double grooveParamValue(const Groove& g, ParamKind kind) noexcept {
  switch (kind) {
    case ParamKind::GrooveHardness: return static_cast<double>(g.hardness);
    case ParamKind::GrooveSwing: return static_cast<double>(g.swing);
    case ParamKind::GrooveMode: return static_cast<double>(g.mos.rotation);
    default: return 0.0;
  }
}

namespace {

struct LaneAt {
  TrackId track;
  const AutomationLane* lane = nullptr;
};
LaneAt findLane(const Project& p, const ParamRef& r) {
  LaneAt out;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const LanePtr& l : t.lanes)
      if (out.lane == nullptr && l->param == r) out = {t.id, l.get()};
  });
  return out;
}

Breakpoint pointAt(IdSource& ids, Ticks t, double v) {
  Breakpoint b;
  b.tick = t;
  b.value = static_cast<float>(v);
  b.id = ids.breakpoint();
  return b;
}

// Flat at `v` over [r.start, r.end).
void hold(IdSource& ids, std::vector<Breakpoint>& pts, TickRange r, double v) {
  pts.push_back(pointAt(ids, r.start, v));
  if (r.end - 1 > r.start) pts.push_back(pointAt(ids, r.end - 1, v));
}

void sortPoints(std::vector<Breakpoint>& pts) {
  std::sort(pts.begin(), pts.end(), [](const Breakpoint& a, const Breakpoint& b) { return a.tick != b.tick ? a.tick < b.tick : a.id < b.id; });
}

}  // namespace

EditResult setGrooveAutomation(const Project& p, IdSource& ids, std::span<const GrooveId> grooves, ParamKind kind, GrooveLayer layer,
                               TickRange range, std::span<const Breakpoint> points, std::string label) {
  if (range.end <= range.start) return notFound("empty range");
  Edit e = makeEdit(std::move(label));
  Batch& b = batchOf(e);
  for (const GrooveId id : grooves) {
    const GrooveSlot* g = findGroove(p, id);
    if (g == nullptr) return notFound("groove not found");
    const ParamRef ref = ParamRef::groove(kind, id, layer);
    const ParamRange lim = paramRange(ref);
    const LaneAt at = findLane(p, ref);
    if (at.lane == nullptr && points.empty()) continue;
    std::vector<Breakpoint> next;
    if (at.lane != nullptr) {
      for (const Breakpoint& x : at.lane->points)
        if (x.tick < range.start || x.tick >= range.end) next.push_back(x);
    }
    for (const GrooveSection& s : g->sections) {
      const bool inside = s.range.start < range.end && s.range.end > range.start;
      const Groove& l = grooveLayer(s.groove, layer);
      if (l.period < 2) continue;
      if (inside ? points.empty() : at.lane == nullptr) hold(ids, next, {std::max(s.range.start, inside ? range.start : s.range.start), std::min(s.range.end, inside ? range.end : s.range.end)}, grooveParamValue(l, kind));
    }
    for (Breakpoint x : points) {
      x.tick = std::clamp(x.tick, range.start, range.end - 1);
      x.value = static_cast<float>(std::clamp(static_cast<double>(x.value), lim.min, lim.max));
      x.id = ids.breakpoint();
      next.push_back(x);
    }
    sortPoints(next);
    // Only what the sections say anyway: no lane.
    const bool idle = std::all_of(next.begin(), next.end(), [&](const Breakpoint& x) {
      const auto s = std::find_if(g->sections.begin(), g->sections.end(), [&](const GrooveSection& q) { return x.tick >= q.range.start && x.tick < q.range.end; });
      return s == g->sections.end() || static_cast<double>(x.value) == grooveParamValue(grooveLayer(s->groove, layer), kind);
    });
    if (points.empty() && idle) {
      b.commands.push_back(RemoveAutomationLane{at.track, at.lane->id});
      continue;
    }
    TrackId track = at.track;
    if (at.lane == nullptr) {
      const std::vector<TrackId> users = grooveUsers(p, id);
      if (users.empty()) continue;
      track = users.front();
    } else {
      b.commands.push_back(RemoveAutomationLane{at.track, at.lane->id});
    }
    auto lane = std::make_shared<AutomationLane>();
    lane->id = at.lane != nullptr ? at.lane->id : ids.lane();
    lane->param = ref;
    lane->points = std::move(next);
    b.commands.push_back(AddAutomationLane{track, std::move(lane)});
  }
  return e;
}

void holdGrooveAutomation(const Project& p, IdSource& ids, std::span<const GrooveId> grooves, GrooveLayer layer, TickRange range,
                          const Groove& g, Edit& e) {
  if (e.empty()) return;
  Batch& b = batchOf(e);
  for (const GrooveId id : grooves)
    for (const ParamKind kind : {ParamKind::GrooveHardness, ParamKind::GrooveSwing, ParamKind::GrooveMode}) {
      const LaneAt at = findLane(p, ParamRef::groove(kind, id, layer));
      if (at.lane == nullptr) continue;
      const double v = grooveParamValue(g, kind);
      std::vector<BreakpointId> gone;
      std::vector<Breakpoint> curve;
      const Breakpoint* first = nullptr;
      bool flat = true;
      for (const Breakpoint& x : at.lane->points) {
        if (x.tick < range.start || x.tick >= range.end) continue;
        if (first == nullptr) first = &x;
        flat = flat && x.value == first->value;
        gone.push_back(x.id);
        curve.push_back(x);
      }
      if (!flat) {
        const GrooveSlot* slot = findGroove(p, id);
        const auto s = std::find_if(slot->sections.begin(), slot->sections.end(),
                                    [&](const GrooveSection& q) { return q.range.start <= range.start && q.range.end > range.start; });
        if (s == slot->sections.end()) continue;
        const double by = v - grooveParamValue(grooveLayer(s->groove, layer), kind);
        if (by == 0.0) continue;
        const ParamRange lim = paramRange(at.lane->param);
        for (Breakpoint& x : curve) x.value = static_cast<float>(std::clamp(static_cast<double>(x.value) + by, lim.min, lim.max));
        b.commands.push_back(UpdateBreakpoints{at.track, at.lane->id, std::move(curve)});
        continue;
      }
      if ((first != nullptr && static_cast<double>(first->value) == v)) continue;
      if (!gone.empty()) b.commands.push_back(RemoveBreakpoints{at.track, at.lane->id, std::move(gone)});
      std::vector<Breakpoint> pts;
      hold(ids, pts, range, v);
      b.commands.push_back(AddBreakpoints{at.track, at.lane->id, std::move(pts)});
    }
}

}  // namespace pq::doc::ops
