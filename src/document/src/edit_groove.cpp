// GR.2 / GR.12 / GL.4 / GL.5: groove edits (edit_ops.h "Grooves"; docs/plans/BR14.md "GL.5").

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <memory>

#include "edit_common.h"
#include "pq/document/carry.h"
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
  if (from != nullptr && !assignTo.empty())
    for (Command& c : curvesAgain(ids, curvesOf(p, from->id), id.value, assignTo.front())) batchOf(e).commands.push_back(std::move(c));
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
      for (Command& c : curvesAgain(ids, curvesOf(p, part.from->id), id.value, part.tracks.front())) out.commands.push_back(std::move(c));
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

// `old` without what lies in `r`. Where one of `sections` plays a segment that crosses an edge of `r`, a point in that section
// keeps it as it was, whatever comes into `r`.
std::vector<Breakpoint> outside(IdSource& ids, const std::vector<Breakpoint>& old, TickRange r, const std::vector<GrooveSection>& sections) {
  if (old.empty()) return {};
  auto before = [](const Breakpoint& b, Ticks t) { return b.tick < t; };
  const auto from = std::lower_bound(old.begin(), old.end(), r.start, before), to = std::lower_bound(from, old.end(), r.end, before);
  auto part = [](const Breakpoint& a, const Breakpoint& b, Ticks t) {
    return static_cast<float>(static_cast<double>(t - a.tick) / static_cast<double>(b.tick - a.tick));
  };
  std::vector<Breakpoint> out(old.begin(), from);
  const Ticks a = out.empty() ? std::numeric_limits<Ticks>::min() : out.back().tick, b = to == old.end() ? std::numeric_limits<Ticks>::max() : to->tick;
  Ticks last = a, first = b;  // the last tick heard between a and r, the first one between r and b
  for (const GrooveSection& s : sections) {
    if (s.range.start < r.start && s.range.end > a) last = std::max(last, std::min(s.range.end, r.start) - 1);
    if (s.range.end > r.end && s.range.start < b) first = std::min(first, std::max(s.range.start, r.end));
  }
  if (last > a) {
    if (!out.empty() && from != old.end()) out.back().curve *= part(out.back(), *from, last);
    out.push_back(pointAt(ids, last, automationValueAt(old, last)));
  }
  if (first < b) {
    Breakpoint x = pointAt(ids, first, automationValueAt(old, first));
    if (to != old.begin() && to != old.end()) x.curve = std::prev(to)->curve * (1.0f - part(*std::prev(to), *to, first));
    out.push_back(x);
  }
  out.insert(out.end(), to, old.end());
  return out;
}

}  // namespace

std::vector<Breakpoint> grooveCurve(const Project& p, GrooveId g, ParamKind kind, GrooveLayer layer, const GrooveSection& s, TickRange range) {
  const AutomationLane* lane = findLane(p, ParamRef::groove(kind, g, layer)).lane;
  const Groove& own = grooveLayer(s.groove, layer);
  if (lane == nullptr || own.period < 2 || range.end <= range.start) return {};
  IdSource none;
  std::vector<Breakpoint> out = envSlice(lane->points, range.start, range.end - 1, none, false);
  if (std::all_of(out.begin(), out.end(), [&](const Breakpoint& b) { return static_cast<double>(b.value) == grooveParamValue(own, kind); })) return {};
  for (Breakpoint& b : out) b.id = {};
  return out;
}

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
    if (at.lane != nullptr) next = outside(ids, at.lane->points, range, g->sections);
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
    if (points.empty() && next == at.lane->points) continue;  // (nothing of the lane was in the range, and nothing plays there)
    // Whether the lane says more than its sections: a point of another value; a segment heard in a section whose points lie outside
    // it; a point that was drawn where no section is. If not: no lane.
    auto sectionAt = [&](Ticks t) {
      return std::find_if(g->sections.begin(), g->sections.end(), [&](const GrooveSection& q) { return t >= q.range.start && t < q.range.end; });
    };
    auto says = [&] {
      for (const Breakpoint& x : next)
        if (const auto s = sectionAt(x.tick); s != g->sections.end() && static_cast<double>(x.value) != grooveParamValue(grooveLayer(s->groove, layer), kind)) return true;
      for (const GrooveSection& s : g->sections) {
        const Groove& l = grooveLayer(s.groove, layer);
        if (l.period < 2) continue;
        for (const Breakpoint& x : envSlice(next, s.range.start, s.range.end - 1, ids, false))
          if (static_cast<double>(x.value) != grooveParamValue(l, kind)) return true;
      }
      return std::any_of(at.lane->points.begin(), at.lane->points.end(), [&](const Breakpoint& x) {
        return (x.tick < range.start || x.tick >= range.end) && sectionAt(x.tick) == g->sections.end();
      });
    };
    if (points.empty() && !says()) {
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
                          const Groove& groove, Edit& e) {
  const Groove g = normalizeGroove(groove);
  if (e.empty() || g.period < 2 || g.divisions < 2 || range.end <= range.start) return;  // (a layer that goes off keeps its curves)
  Batch& b = batchOf(e);
  for (const GrooveId id : grooves) {
    const GrooveSlot* slot = findGroove(p, id);
    if (slot == nullptr) continue;
    const auto s = std::find_if(slot->sections.begin(), slot->sections.end(),
                                [&](const GrooveSection& q) { return q.range.start <= range.start && q.range.end > range.start; });
    const bool on = s != slot->sections.end() && grooveLayer(s->groove, layer).period >= 2;
    for (const ParamKind kind : {ParamKind::GrooveHardness, ParamKind::GrooveSwing, ParamKind::GrooveMode}) {
      const LaneAt at = findLane(p, ParamRef::groove(kind, id, layer));
      if (at.lane == nullptr || at.lane->points.empty()) continue;
      const std::vector<Breakpoint>& old = at.lane->points;
      const double v = grooveParamValue(g, kind), by = on ? v - grooveParamValue(grooveLayer(s->groove, layer), kind) : 0.0;
      if (on && by == 0.0) continue;  // (not the parameter that was changed)
      const auto lo = std::find_if(old.begin(), old.end(), [&](const Breakpoint& x) { return x.tick >= range.start; });
      const auto hi = std::find_if(lo, old.end(), [&](const Breakpoint& x) { return x.tick >= range.end; });
      std::vector<Breakpoint> in = envSlice(old, range.start, range.end - 1, ids, false);  // with a point at each end
      const bool flat = std::all_of(in.begin(), in.end(), [&](const Breakpoint& x) { return x.value == in.front().value; });
      if (flat && static_cast<double>(in.front().value) == v) continue;
      if (!flat && !on && lo != hi) continue;  // (drawn here before the section came)
      std::vector<Breakpoint> next = outside(ids, old, range, slot->sections);
      if (flat || !on) {
        in.clear();
        hold(ids, in, range, v);
      } else {
        if (lo != hi && std::prev(hi)->tick == range.end - 1) in.back() = *std::prev(hi);  // (its own point, not a new one)
        const ParamRange lim = paramRange(at.lane->param);
        for (Breakpoint& x : in) x.value = static_cast<float>(std::clamp(static_cast<double>(x.value) + by, lim.min, lim.max));
        // An end that nothing lies beyond needs no point of its own where the curve is level.
        const bool head = next.empty() || next.front().tick >= range.end, tail = next.empty() || next.back().tick < range.start;
        if (tail && lo != hi && std::prev(hi)->tick < range.end - 1) in.pop_back();
        if (head && lo != hi && lo->tick > range.start) in.erase(in.begin());
      }
      next.insert(next.end(), in.begin(), in.end());
      emitLaneDiff(b, at.track, *at.lane, std::move(next));
    }
  }
}

EditResult setGrooveLayerHeard(const Project& p, IdSource& ids, std::span<const GrooveId> grooves, const GrooveSection& section, GrooveLayer layer,
                               const Groove& groove, std::string label) {
  EditResult e = setGrooveLayer(p, grooves, section, layer, groove, std::move(label));
  if (e) holdGrooveAutomation(p, ids, grooves, layer, grooveSectionWithLayer(section, layer, groove).range, groove, *e);
  return e;
}

}  // namespace pq::doc::ops
