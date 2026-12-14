// GR.2 / GR.12: groove edits (edit_ops.h "Grooves"; docs/plans/GR.md).

#include <algorithm>
#include <cmath>
#include <memory>

#include "edit_common.h"
#include "pq/document/groove.h"

namespace pq::doc::ops {

using namespace detail;

EditResult addGrooveRegion(const Project& p, GrooveRegion region) {
  region.groove = normalizeGrooveLayers(std::move(region.groove));
  const Ticks P = grooveLayersPeriod(region.groove);
  const auto divided = [](const Groove& g) { return g.period >= 2 && g.divisions >= 2; };
  if (P < 2 || !(divided(region.groove.bar) || divided(region.groove.beat))) return invalid("a groove region needs a groove");
  if (region.range.start < 0) return invalid("a groove region starts at or after 0");
  if (!findTrack(p, region.target)) return notFound("a groove section needs a track");
  // Whole periods from the start: the end to the nearest one, at least one.
  const Ticks span = std::max<Ticks>(region.range.end - region.range.start, 0);
  const Ticks cycles = std::max<Ticks>(1, (span + P / 2) / P);
  region.range.end = region.range.start + cycles * P;
  PQ_DOC_TRY(checkGrooveRegion(region));
  const TickRange r = region.range;
  std::vector<GrooveRegion> out;
  out.reserve(p.timeline->grooveRegions.size() + 2);
  for (const GrooveRegion& o : p.timeline->grooveRegions) {
    if (o.target != region.target || o.range.end <= r.start || o.range.start >= r.end) {
      out.push_back(o);
      continue;
    }
    const Ticks op = grooveLayersPeriod(o.groove);
    // Left: its whole cycles before r.start; right: from its first cycle boundary at or after r.end.
    const Ticks leftEnd = o.range.start + std::max<Ticks>(0, (r.start - o.range.start) / op) * op;
    if (leftEnd > o.range.start) {
      GrooveRegion left = o;
      left.range.end = leftEnd;
      out.push_back(std::move(left));
    }
    const Ticks rightStart = o.range.start + (std::max<Ticks>(0, r.end - o.range.start) + op - 1) / op * op;
    if (rightStart < o.range.end) {
      GrooveRegion right = o;
      right.range.start = rightStart;
      out.push_back(std::move(right));
    }
  }
  out.push_back(std::move(region));
  std::sort(out.begin(), out.end(), grooveRegionLess);
  Edit e = makeEdit("Groove Region");
  if (out != p.timeline->grooveRegions) batchOf(e).commands.push_back(SetGrooveRegions{std::move(out)});
  return e;
}

EditResult deleteGrooveRegion(const Project& p, TrackId target, Ticks start) {
  std::vector<GrooveRegion> out = p.timeline->grooveRegions;
  const auto it = std::find_if(out.begin(), out.end(),
                               [&](const GrooveRegion& r) { return r.target == target && r.range.start == start; });
  if (it == out.end()) return notFound("no groove region there");
  out.erase(it);
  Edit e = makeEdit("Delete Groove Region");
  batchOf(e).commands.push_back(SetGrooveRegions{std::move(out)});
  return e;
}

EditResult setGrooveSections(const Project& p, std::span<const TrackId> remove, Ticks removeStart, const GrooveRegion& tmpl,
                             std::span<const TrackId> targets, std::string label) {
  Project q = p;  // (shares every node but the timeline)
  auto tl = std::make_shared<Timeline>(*p.timeline);
  std::erase_if(tl->grooveRegions, [&](const GrooveRegion& x) {
    return x.range.start == removeStart && std::find(remove.begin(), remove.end(), x.target) != remove.end();
  });
  q.timeline = tl;
  for (const TrackId t : targets) {
    GrooveRegion r = tmpl;
    r.target = t;
    EditResult e = addGrooveRegion(q, std::move(r));
    if (!e) return e;
    // addGrooveRegion's one command: a Batch holding one SetGrooveRegions (the whole list).
    for (const Command& c : std::get<Batch>(e->command.v).commands)
      if (const auto* sg = std::get_if<SetGrooveRegions>(&c.v)) tl->grooveRegions = sg->regions;
  }
  Edit out = makeEdit(std::move(label));
  if (tl->grooveRegions != p.timeline->grooveRegions) batchOf(out).commands.push_back(SetGrooveRegions{tl->grooveRegions});
  return out;
}

GrooveRegion grooveRegionWithLayer(const GrooveRegion& cur, GrooveLayer layer, const Groove& g) {
  GrooveRegion r = cur;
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

EditResult setGrooveLayer(const Project& p, std::span<const TrackId> targets, const GrooveRegion& section, GrooveLayer layer,
                          const Groove& groove, std::string label) {
  const GrooveRegion r = grooveRegionWithLayer(section, layer, groove);
  const auto divided = [](const Groove& x) { return x.period >= 2 && x.divisions >= 2; };
  if (divided(r.groove.bar) || divided(r.groove.beat))
    return setGrooveSections(p, targets, section.range.start, r, targets, std::move(label));
  // Nothing left to warp: the sections there go.
  std::vector<GrooveRegion> out = p.timeline->grooveRegions;
  std::erase_if(out, [&](const GrooveRegion& x) {
    return x.range.start == section.range.start && std::find(targets.begin(), targets.end(), x.target) != targets.end();
  });
  Edit e = makeEdit(std::move(label));
  if (out != p.timeline->grooveRegions) batchOf(e).commands.push_back(SetGrooveRegions{std::move(out)});
  return e;
}

}  // namespace pq::doc::ops
