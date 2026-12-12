// GR.2: groove edits (edit_ops.h "Grooves"; docs/plans/GR.md).

#include <algorithm>

#include "edit_common.h"
#include "pq/document/clip_groove.h"
#include "pq/document/groove.h"

namespace pq::doc::ops {

using namespace detail;

EditResult setClipGroove(const Project& p, ClipRef clip, const Groove& groove) {
  Result<ClipFound> f = findClip(p, clip);
  if (!f) return std::move(f).error();
  Groove g = normalizeGroove(groove);
  if (g.nodes.empty()) g = Groove{};
  Edit e = makeEdit("Clip Groove");
  e.clips.push_back(clip);
  if (!(g == f->clip->groove)) batchOf(e).commands.push_back(SetClipGroove{clip, std::move(g)});
  return e;
}

EditResult addGrooveRegion(const Project& p, GrooveRegion region) {
  region.groove = normalizeGroove(std::move(region.groove));
  const Ticks P = region.groove.period;
  if (P < 2 || region.groove.nodes.empty()) return invalid("a groove region needs a groove");
  if (region.range.start < 0) return invalid("a groove region starts at or after 0");
  if (region.target.valid() && !findTrack(p, region.target)) return notFound("unknown track");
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
    const Ticks op = o.groove.period;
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

namespace {

// Breakpoint ticks (from the note's written start `s0`) → ticks from its played start `s1`.
void warpPoints(std::vector<Breakpoint>& pts, const TimeWarp& g, WarpCursor& c, Ticks s0, Ticks s1) {
  for (Breakpoint& b : pts) b.tick = std::max<Ticks>(0, g.fwd(s0 + b.tick, c) - s1);
}

}  // namespace

EditResult commitClipGroove(const Project& p, ClipRef clip) {
  Result<ClipFound> f = findClip(p, clip);
  if (!f) return std::move(f).error();
  const NoteClip& c = *f->clip;
  Edit e = makeEdit("Commit Groove");
  e.noteClip = clip;
  e.clips.push_back(clip);
  if (c.groove.period == 0) {
    for (const Note& n : c.notes) e.notes.push_back(keyOf(n));
    return e;
  }
  const ClipGrooveWarp warp(c);
  const TimeWarp& g = warp.warp();
  Batch& b = batchOf(e);
  UpdateNotes up{clip, {}};
  std::vector<NoteCurves> curves;
  WarpCursor nc, pc;  // notes (sorted by start), curve points
  for (const Note& n : c.notes) {
    const WarpedSpan w = warpNoteSpan(g, n.start, n.length, nc);
    Note m = n;
    m.start = w.start;
    m.length = w.length;
    if (!(m == n)) up.updates.push_back({keyOf(n), m});
    e.notes.push_back(keyOf(m));
    const NoteCurves* own = findNoteCurves(c, n.id);
    if (own == nullptr) continue;
    NoteCurves r = *own;
    const Ticks s0 = n.start, s1 = w.start, e0 = n.start + std::max<Ticks>(n.length, 1), e1 = s1 + w.length;
    warpPoints(r.pitch, g, pc, s0, s1);
    warpPoints(r.pressure, g, pc, s0, s1);
    warpPoints(r.timbre, g, pc, s0, s1);
    if (r.bendIn.set()) r.bendIn.length = std::max<Ticks>(1, g.fwd(s0 + r.bendIn.length, pc) - s1);
    if (r.bendOut.set()) r.bendOut.length = std::max<Ticks>(1, e1 - g.fwd(std::max(s0, e0 - r.bendOut.length), pc));
    if (r.vibrato.set()) {
      NoteVibrato& v = r.vibrato;
      const NoteVibrato o = v;
      const Ticks on0 = s0 + o.onset, on1 = g.fwd(on0, pc);
      v.onset = std::max<Ticks>(0, on1 - s1);
      v.fadeIn = std::max<Ticks>(0, g.fwd(on0 + o.fadeIn, pc) - on1);
      const Ticks stop0 = o.end != 0 ? s0 + o.end : e0;
      const Ticks stop1 = g.fwd(stop0, pc);
      if (o.end != 0) v.end = std::max(stop1 - s1, v.onset + 1);
      v.fadeOut = std::max<Ticks>(0, stop1 - g.fwd(stop0 - o.fadeOut, pc));
    }
    if (!(r == *own)) curves.push_back(std::move(r));
  }
  if (!up.updates.empty()) b.commands.push_back(std::move(up));
  if (!curves.empty()) b.commands.push_back(SetNoteCurves{clip, std::move(curves)});
  b.commands.push_back(SetClipGroove{clip, Groove{}});
  return e;
}

}  // namespace pq::doc::ops
