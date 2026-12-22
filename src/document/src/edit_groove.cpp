// GR.2 / GR.12 / GL.4 / GL.5: groove edits (edit_ops.h "Grooves"; docs/plans/BR14.md "GL.5").

#include <algorithm>
#include <cmath>
#include <memory>

#include "edit_common.h"
#include "pq/document/groove.h"
#include "pq/document/edit_notes.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

bool divided(const Groove& g) { return g.period >= 2 && g.divisions >= 2; }

// `sections` (one groove's, sorted by start) with `s` added by addGrooveSection's rules (s already snapped).
void insertSection(std::vector<GrooveSection>& sections, GrooveSection s) {
  const TickRange r = s.range;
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
  out.push_back(std::move(s));
  std::sort(out.begin(), out.end(), [](const GrooveSection& a, const GrooveSection& b) { return a.range.start < b.range.start; });
  sections = std::move(out);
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

}  // namespace pq::doc::ops
