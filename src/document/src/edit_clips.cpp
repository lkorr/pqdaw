// Clip edit operations (T3.6).

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "edit_common.h"
#include "pq/document/clip_mode.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_eq_path.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

Status checkRange(Ticks a, Ticks b) {
  PQ_DOC_TRY(checkTick(a, "start"));
  PQ_DOC_TRY(checkTick(b, "end"));
  if (b <= a) return invalid("the range is empty");
  return ok();
}

// Same-track clip moves of one track, for the automation follow.
struct RangeMove {
  Ticks from = 0;
  Ticks to = 0;  // new start
  Ticks length = 0;
};

// VS.42: a stroke that begins or ends with the clip has its way in and out beside it (edit_eq_path.h kPathEdge). That goes along; left
// behind it would be a stroke of its own. `points`: of the lane that says where the strokes are.
RangeMove withWays(RangeMove m, const Points& points, float rest) {
  const auto rests = [&](const Breakpoint& b) { return std::fabs(b.value - rest) < 1e-6f; };
  const Ticks end = m.from + m.length;
  auto in = std::lower_bound(points.begin(), points.end(), m.from, [](const Breakpoint& b, Ticks t) { return b.tick < t; });
  const auto out = std::upper_bound(points.begin(), points.end(), end, [](Ticks t, const Breakpoint& b) { return t < b.tick; });
  Ticks before = 0, after = 0;
  if (in != points.begin() && in != points.end() && in[-1].value == in->value) --in;  // (it waits there for its line)
  if (in != points.begin() && in != points.end() && rests(in[-1]) && !rests(*in)) before = std::min(m.from - in[-1].tick, m.to);
  if (out != points.begin() && out != points.end() && rests(*out) && !rests(out[-1])) after = out->tick - end;
  if (before > kPathEdge) before = 0;
  if (after > kPathEdge) after = 0;
  return {m.from - before, m.to - before, before + m.length + after};
}

// Moves (or copies) each lane envelope of `t` over the source ranges to the destinations (exact, see
// automation_curve.h).
void followAutomation(const Project& p, const Track& t, const std::vector<RangeMove>& clips, bool copy, IdSource& ids,
                      uint32_t firstNew, Batch& out) {
  const std::vector<StrokeLane> strokes = copy || t.lanes.empty() ? std::vector<StrokeLane>{} : strokeLanes(p, t.id);
  for (const LanePtr& lp : t.lanes) {
    const AutomationLane& lane = *lp;
    if (lane.points.empty()) continue;
    const auto stroke = std::find_if(strokes.begin(), strokes.end(), [&](const StrokeLane& s) { return s.lane == lane.id; });
    std::vector<RangeMove> moves = clips;
    for (const StrokeLane& s : strokes)
      if (s.lane == lane.id || std::find(s.others.begin(), s.others.end(), lane.id) != s.others.end()) {
        const auto acts = std::find_if(t.lanes.begin(), t.lanes.end(), [&](const LanePtr& l) { return l->id == s.lane; });
        if (acts != t.lanes.end())
          for (RangeMove& m : moves) m = withWays(m, (*acts)->points, s.rest);
      }
    std::vector<Points> slices;
    slices.reserve(moves.size());
    for (size_t i = 0; i < moves.size(); ++i) {
      const RangeMove& m = moves[i];
      // Overlapping sources (overlapping clips) would share points: later slices get fresh ids.
      bool overlaps = copy;
      for (size_t j = 0; j < i; ++j)
        overlaps = overlaps || (moves[j].from < m.from + m.length && m.from < moves[j].from + moves[j].length);
      slices.push_back(envSlice(lane.points, m.from, m.from + m.length, ids, overlaps));
    }
    Points r = lane.points;
    if (!copy) {
      // The vacated range holds the value it had on its left (then the envelope after it resumes). The gain of brush strokes
      // is 0 dB there (VS.5; VS.42: a drawn filter is open): half of one that lay across the clip's edge would be a cut as long as the clip.
      for (const RangeMove& m : moves) {
        Points next = envBefore(r, m.from, ids, true);
        Points tail = envFrom(r, m.from + m.length, ids);
        if (stroke != strokes.end() && !next.empty()) next.push_back(Breakpoint{m.from, stroke->rest, 0.0f, ids.breakpoint()});
        if (!next.empty() && !tail.empty())
          next.push_back(Breakpoint{m.from + m.length, next.back().value, 0.0f, ids.breakpoint()});
        append(next, tail);
        r = std::move(next);
      }
    }
    for (size_t i = 0; i < moves.size(); ++i) {
      const RangeMove& m = moves[i];
      Points next = envBefore(r, m.to, ids, true);
      Points s = slices[i];
      shiftPoints(s, m.to - m.from);
      append(next, s);
      append(next, envFrom(r, m.to + m.length, ids));
      r = std::move(next);
    }
    simplify(r, firstNew, ids);
    emitLaneDiff(out, t.id, lane, std::move(r));
  }
}

}  // namespace

EditResult insertEmptyClip(const Project& p, IdSource& ids, TrackId track, Ticks start, Ticks end, std::string name) {
  PQ_DOC_TRY(checkRange(start, end));
  ClipEdits ed(p);
  Result<ClipEditor*> te = ed.editor(track);
  if (!te) return std::move(te).error();
  if ((*te)->track().kind != TrackKind::Midi) return invalid("MIDI clips live on MIDI tracks");
  (*te)->clearRange(start, end, ids);
  NoteClip c;
  c.id = ids.clip();
  c.name = std::move(name);
  c.colour = (*te)->track().colour;
  c.start = start;
  c.length = end - start;
  c.loop = ClipLoop{true, 0, end - start};
  (*te)->add(ClipSlot{c.id, std::make_shared<const NoteClip>(c), nullptr});
  Edit e = makeEdit("Insert MIDI Clip");
  ed.emit(batchOf(e));
  e.clips.push_back({track, c.id});
  return e;
}

bool projectHasClips(const Project& p) noexcept {
  bool any = false;
  forEachTrack(p, [&](const Track& t, const Track*) {
    if (!t.clips.empty()) any = true;
    for (const auto& lane : t.takes)
      if (!lane->clips.empty()) any = true;
  });
  return any;
}

EditResult captureClip(const Project& p, IdSource& ids, std::span<const CapturedClip> clips, std::optional<double> bpm) {
  if (clips.empty()) return invalid("nothing to capture");
  Edit e = makeEdit("Capture MIDI");
  if (bpm) {
    if (!(*bpm >= kMinBpm && *bpm <= kMaxBpm)) return invalid("tempo out of range");
    if (projectHasClips(p)) return invalid("the tempo follows a capture only in a project without clips");
    std::vector<TempoPoint> pts = p.timeline->tempo;
    pts.front().bpm = *bpm;
    batchOf(e).commands.push_back(SetTempoMap{std::move(pts)});
  }
  ClipEdits ed(p);
  for (const CapturedClip& cc : clips) {
    PQ_DOC_TRY(checkRange(cc.start, cc.start + cc.length));
    Result<ClipEditor*> te = ed.editor(cc.track);
    if (!te) return std::move(te).error();
    if ((*te)->track().kind != TrackKind::Midi) return invalid("MIDI clips live on MIDI tracks");
    std::vector<Note> notes = cc.notes;
    for (Note& n : notes) n.id = ids.note();
    if (cc.mode == NoteClipMode::Midi) {  // VP.13b (H2): played identities into a MIDI clip become keys
      NoteClip target;
      target.mode = NoteClipMode::Midi;
      Result<std::vector<Note>> keyed = notesForClip(p, (*te)->path(), target, notes);
      if (!keyed) return std::move(keyed).error();
      notes = std::move(*keyed);
    }
    std::shared_ptr<const NoteCurveList> curves;  // VP.10b
    if (!cc.curves.empty()) {
      auto list = std::make_shared<NoteCurveList>();
      for (const NoteCurves& nc : cc.curves) {
        if (!nc.note.valid() || nc.note.value > notes.size()) return invalid("a captured curve without its note");
        if (nc.empty()) continue;
        list->push_back(nc);
        list->back().note = notes[nc.note.value - 1].id;
      }
      std::sort(list->begin(), list->end(), [](const NoteCurves& a, const NoteCurves& b) { return a.note < b.note; });
      PQ_DOC_TRY(checkNoteCurves(*list));
      if (!list->empty()) curves = std::move(list);
    }
    auto seq = NoteSeq::fromNotes(std::move(notes));
    if (!seq) return std::move(seq).error();
    NoteClip c;
    c.id = ids.clip();
    c.name = cc.name;
    c.colour = (*te)->track().colour;
    c.start = cc.start;
    c.length = cc.length;
    c.loop = ClipLoop{cc.loop, 0, cc.length};
    c.mode = cc.mode;
    c.notes = std::move(*seq);
    c.curves = std::move(curves);
    (*te)->clearRange(cc.start, cc.start + cc.length, ids);
    (*te)->add(ClipSlot{c.id, std::make_shared<const NoteClip>(std::move(c)), nullptr});
    e.clips.push_back({cc.track, (*te)->clips().back().id});
  }
  ed.emit(batchOf(e));
  return e;
}

EditResult deleteClips(const Project& p, std::span<const ClipRef> clips) {
  Edit e = makeEdit(clips.size() == 1 ? "Delete Clip" : "Delete Clips");
  std::vector<ClipId> done;
  for (const ClipRef& r : clips) {
    Result<ClipFound> f = findAnyClip(p, r);
    if (!f) return std::move(f).error();
    if (std::find(done.begin(), done.end(), r.clip) != done.end()) continue;
    done.push_back(r.clip);
    batchOf(e).commands.push_back(RemoveClip{r});
  }
  return e;
}

EditResult moveClips(const Project& p, IdSource& ids, std::span<const ClipMove> moves, MoveClipsOptions opt) {
  const uint32_t firstNew = ids.peek();
  ClipEdits ed(p);
  struct M {
    ClipSlot src;
    ClipEditor* from;
    ClipEditor* to;
    Ticks start;
  };
  std::vector<M> ms;
  ms.reserve(moves.size());
  for (const ClipMove& mv : moves) {
    Result<ClipFound> f = findAnyClip(p, mv.clip);
    if (!f) return std::move(f).error();
    PQ_DOC_TRY(checkTick(mv.start, "clip start"));
    for (const M& m : ms)
      if (m.src.id == mv.clip.clip) return invalid("a clip is listed twice");
    Result<ClipEditor*> from = ed.editor(mv.clip.track);
    if (!from) return std::move(from).error();
    Result<ClipEditor*> to = ed.editor(mv.toTrack.valid() ? mv.toTrack : mv.clip.track);
    if (!to) return std::move(to).error();
    if ((*to)->track().kind != (*from)->track().kind)  // T5.3
      return invalid(f->audio ? "audio clips live on audio tracks" : "note clips live on MIDI tracks");
    ms.push_back({f->slot(), *from, *to, mv.start});
  }
  Edit e = makeEdit(opt.copy ? (ms.size() == 1 ? "Copy Clip" : "Copy Clips") : (ms.size() == 1 ? "Move Clip" : "Move Clips"));
  if (!opt.copy)
    for (const M& m : ms) m.from->remove(m.src.id);
  std::vector<ClipSlot> placed;
  placed.reserve(ms.size());
  for (const M& m : ms) {
    const ClipSlot c = m.to->moved(opt.copy ? cloneSlot(m.src, ids, false) : m.src, m.start);
    m.to->clearRange(c.start(), c.end(), ids);
    placed.push_back(c);
  }
  for (size_t i = 0; i < ms.size(); ++i) {
    ms[i].to->add(placed[i]);
    e.clips.push_back({ms[i].to->id(), placed[i].id});
  }
  ed.emit(batchOf(e));

  if (opt.moveAutomation) {
    // Per track, the clips that stay on it take their envelopes along.
    std::vector<const Track*> tracks;
    for (const M& m : ms)
      if (m.from == m.to && std::find(tracks.begin(), tracks.end(), &m.from->track()) == tracks.end())
        tracks.push_back(&m.from->track());
    for (const Track* t : tracks) {
      std::vector<RangeMove> rm;
      for (const M& m : ms)
        if (m.from == m.to && &m.from->track() == t && m.start != m.src.start())
          rm.push_back({m.src.start(), m.start, m.src.length()});
      if (!rm.empty()) followAutomation(p, *t, rm, opt.copy, ids, firstNew, batchOf(e));
    }
  }
  return e;
}

EditResult moveClipsBy(const Project& p, IdSource& ids, std::span<const ClipRef> clips, Ticks delta,
                       MoveClipsOptions opt) {
  std::vector<ClipMove> moves;
  moves.reserve(clips.size());
  for (const ClipRef& r : clips) {
    Result<ClipFound> f = findAnyClip(p, r);
    if (!f) return std::move(f).error();
    moves.push_back({r, r.track, f->slot().start() + delta});
  }
  return moveClips(p, ids, moves, opt);
}

EditResult resizeClips(const Project& p, IdSource& ids, std::span<const ClipRef> clips, ClipEdge edge, Ticks delta) {
  ClipEdits ed(p);
  struct R {
    ClipEditor* ed;
    Ticks oldStart, oldEnd, start, end;
  };
  std::vector<R> rs;
  std::vector<ClipId> keep;
  Edit e = makeEdit(clips.size() == 1 ? "Resize Clip" : "Resize Clips");
  for (const ClipRef& r : clips) {
    Result<ClipFound> f = findAnyClip(p, r);
    if (!f) return std::move(f).error();
    Result<ClipEditor*> te = ed.editor(r.track);
    if (!te) return std::move(te).error();
    const ClipSlot c = f->slot();
    Ticks s = c.start(), en = c.end();
    if (edge == ClipEdge::Start)
      s = std::min(c.start() + delta, en - 1);
    else
      en = std::max(en + delta, c.start() + 1);
    PQ_DOC_TRY(checkTick(s, "clip start"));
    PQ_DOC_TRY(checkTick(en, "clip end"));
    (*te)->replace(c.id, (*te)->bounded(c, s, en));
    rs.push_back({*te, c.start(), c.end(), s, en});
    keep.push_back(c.id);
    e.clips.push_back(r);
  }
  for (const R& r : rs) {
    if (r.start < r.oldStart) r.ed->clearRange(r.start, r.oldStart, ids, keep);
    if (r.end > r.oldEnd) r.ed->clearRange(r.oldEnd, r.end, ids, keep);
  }
  ed.emit(batchOf(e));
  return e;
}

EditResult splitClips(const Project& p, IdSource& ids, std::span<const ClipRef> clips, std::span<const Ticks> at) {
  std::vector<Ticks> cuts(at.begin(), at.end());
  std::sort(cuts.begin(), cuts.end());
  cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
  ClipEdits ed(p);
  Edit e = makeEdit("Split");
  std::vector<ClipId> done;
  for (const ClipRef& r : clips) {
    Result<ClipFound> f = findAnyClip(p, r);
    if (!f) return std::move(f).error();
    if (std::find(done.begin(), done.end(), r.clip) != done.end()) continue;
    done.push_back(r.clip);
    Result<ClipEditor*> te = ed.editor(r.track);
    if (!te) return std::move(te).error();
    ClipSlot piece = f->slot();
    bool first = true;
    for (Ticks t : cuts) {
      if (t <= piece.start() || t >= piece.end()) continue;
      auto [l, rr] = (*te)->split(piece, t, ids.clip(), ids);
      e.clips.push_back({r.track, l.id});
      if (first) {
        (*te)->replace(r.clip, std::move(l));
        first = false;
      } else {
        (*te)->add(std::move(l));
      }
      piece = std::move(rr);
    }
    if (first) {  // not cut: still part of the selection
      e.clips.push_back(r);
      continue;
    }
    e.clips.push_back({r.track, piece.id});
    (*te)->add(std::move(piece));
  }
  ed.emit(batchOf(e));
  return e;
}

EditResult duplicateClips(const Project& p, IdSource& ids, std::span<const ClipRef> clips, bool withAutomation) {
  const uint32_t firstNew = ids.peek();
  std::vector<ClipFound> found;
  Ticks s = kMaxTicks, en = -kMaxTicks;
  for (const ClipRef& r : clips) {
    Result<ClipFound> f = findAnyClip(p, r);
    if (!f) return std::move(f).error();
    if (std::any_of(found.begin(), found.end(), [&](const ClipFound& x) { return x.slot().id == r.clip; })) continue;
    s = std::min(s, f->slot().start());
    en = std::max(en, f->slot().end());
    found.push_back(std::move(f).value());
  }
  Edit e = makeEdit(found.size() == 1 ? "Duplicate Clip" : "Duplicate Clips");
  if (found.empty()) return e;
  const Ticks len = en - s;
  PQ_DOC_TRY(checkTick(en + len, "clip end"));
  ClipEdits ed(p);
  std::vector<std::pair<ClipEditor*, ClipSlot>> copies;
  for (const ClipFound& f : found) {
    ClipEditor& te = ed.editor(*f.track);
    const ClipSlot c = te.moved(cloneSlot(f.slot(), ids, false), f.slot().start() + len);
    te.clearRange(c.start(), c.end(), ids);
    copies.emplace_back(&te, c);
  }
  for (auto& [te, c] : copies) {
    e.clips.push_back({te->id(), c.id});
    te->add(std::move(c));
  }
  ed.emit(batchOf(e));
  if (withAutomation) {  // LK.1: per track, each copy's range takes its source range's envelopes
    std::vector<const Track*> tracks;
    for (const ClipFound& f : found)
      if (std::find(tracks.begin(), tracks.end(), f.track) == tracks.end()) tracks.push_back(f.track);
    for (const Track* t : tracks) {
      std::vector<RangeMove> rm;
      for (const ClipFound& f : found)
        if (f.track == t) rm.push_back({f.slot().start(), f.slot().start() + len, f.slot().length()});
      followAutomation(p, *t, rm, true, ids, firstNew, batchOf(e));
    }
  }
  return e;
}

EditResult copyTrackAutomation(const Project& p, IdSource& ids, TrackId track, std::span<const AutomationCopy> copies) {
  const uint32_t firstNew = ids.peek();
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr) return notFound("track not found");
  Edit e = makeEdit("Automation");
  std::vector<RangeMove> rm;
  for (const AutomationCopy& c : copies) {
    if (c.length <= 0 || c.from == c.to) continue;
    PQ_DOC_TRY(checkTick(c.to, "automation destination"));
    rm.push_back({c.from, c.to, c.length});
  }
  if (!rm.empty()) followAutomation(p, *t, rm, true, ids, firstNew, batchOf(e));
  return e;
}

EditResult consolidateClips(const Project& p, IdSource& ids, std::span<const ClipRef> clips) {
  // Group the selection by track (in selection order of first appearance).
  struct Group {
    const Track* track;
    Ticks start = kMaxTicks;
    Ticks end = -kMaxTicks;
  };
  std::vector<Group> groups;
  for (const ClipRef& r : clips) {
    Result<ClipFound> f = findAnyClip(p, r);
    if (!f) return std::move(f).error();
    if (f->audio) return unsupported("consolidating audio clips is not supported yet (it renders them; SPEC §9.4)");
    auto it = std::find_if(groups.begin(), groups.end(), [&](const Group& g) { return g.track == f->track; });
    if (it == groups.end()) {
      groups.push_back({f->track});
      it = groups.end() - 1;
    }
    it->start = std::min(it->start, f->clip->start);
    it->end = std::max(it->end, clipEnd(*f->clip));
  }
  Edit e = makeEdit("Consolidate");
  ClipEdits ed(p);
  std::unordered_set<uint32_t> seen;
  for (const Group& g : groups) {
    std::vector<const NoteClip*> merge;
    for (const ClipSlot& s : g.track->clips)
      if (s.clip->start >= g.start && clipEnd(*s.clip) <= g.end) merge.push_back(s.clip.get());
    const NoteClip& first = *merge.front();
    for (const NoteClip* c : merge) {
      if (!(c->tuning == first.tuning)) return invalid("the clips use different tunings");
      if (c->mode != first.mode) return invalid("the clips are in different modes (Hz and MIDI): convert one first");
    }
    std::vector<Note> notes;
    NoteCurveList curves;
    JiGroupList jiGroups;     // T7.13
    NoteWrittenList written;
    NoteConvertedList converted;  // VP.1
    const std::optional<TrackPath> path = findTrack(p, g.track->id);
    for (const NoteClip* clip : merge) {
      bool anchored = false;  // a note of the clip is anchored to another note
      if (path)
        for (const Note& n : clip->notes) anchored = anchored || noteAnchorOf(n.pitch).valid();
      forEachClipSegment(*clip, clip->start, clipEnd(*clip), [&](const ClipSegment& seg) {
        // T7.16a (M7 review H6, the T7.11a rule): a note of this pass anchored to a note the pass leaves out (a hidden
        // anchor before the start marker, a member outside the loop) keeps its pitch — re-anchored exactly, a group
        // promoting a member — in a working copy of what the pass plays.
        const NoteClip* c = clip;
        NoteClip visible;
        if (anchored) {
          std::vector<Note> in;
          for (auto [it, end] = clip->notes.range(seg.contentFrom, seg.contentTo); it != end; ++it) in.push_back(*it);
          if (in.size() != clip->notes.size()) {
            std::vector<NoteId> kept, gone;
            for (const Note& n : in) kept.push_back(n.id);
            std::sort(kept.begin(), kept.end());
            for (const Note& n : clip->notes)
              if (!std::binary_search(kept.begin(), kept.end(), n.id)) gone.push_back(n.id);
            std::sort(gone.begin(), gone.end());
            Reanchored r = reanchorWithout(p, *path, *clip, gone);
            if (!r.empty()) {
              visible = withNotes(*clip, seqOf(std::move(in)));
              applyReanchored(visible, std::move(r));
              pruneCurves(visible);
              pruneJi(visible);
              c = &visible;
            }
          }
        }
        NoteIdMap noteMap;  // T7.11a: this pass's notes that got fresh ids (old → new)
        std::vector<NoteId> pass;  // T7.13: the source ids of this pass's notes (a group needs its anchor in the pass)
        const size_t firstCurve = curves.size(), firstNote = notes.size(), firstConverted = converted.size();
        for (auto [it, end] = c->notes.range(seg.contentFrom, seg.contentTo); it != end; ++it) {
          Note m = *it;
          m.start = seg.at + (it->start - seg.contentFrom) - g.start;
          m.length = std::min(it->length, seg.contentTo - it->start);
          if (!c->active) m.flags |= kNoteDisabled;
          if (!seen.insert(it->id.value).second) {
            m.id = ids.note();
            noteMap.emplace_back(it->id, m.id);
          }
          if (c->curves)
            if (const NoteCurves* nc = findNoteCurves(*c, it->id)) {
              curves.push_back(*nc);
              curves.back().note = m.id;
            }
          if (c->written)
            if (const NoteWritten* w = findNoteWritten(*c, it->id)) written.push_back(NoteWritten{m.id, w->written});
          // VP.1: its conversion record (an original anchored to a note names the source note; Midi -> Hz restores it
          // only while that note is in the merged clip, else the key's identity).
          if (c->converted)
            if (const NoteConverted* w = findNoteConverted(*c, it->id)) converted.push_back(NoteConverted{m.id, w->original, w->asKey});
          if (c->groups) pass.push_back(it->id);
          notes.push_back(m);
        }
        // T7.11a: a bend of this pass glides to this pass's copy of its neighbour (else it keeps the neighbour's id:
        // the first pass's note; pruneCurves below drops it when that note is not in the merged clip). T7.13: so does
        // a note anchored to a note of this pass.
        if (!noteMap.empty()) {
          std::sort(noteMap.begin(), noteMap.end());
          for (size_t k = firstCurve; k < curves.size(); ++k)
            for (NoteBend* b : {&curves[k].bendIn, &curves[k].bendOut})
              if (const NoteId to = remapNote(b->other, noteMap); b->set() && to.valid()) b->other = to;
          for (size_t k = firstNote; k < notes.size(); ++k)
            if (const NoteId to = remapNote(noteAnchorOf(notes[k].pitch), noteMap); to.valid())
              notes[k].pitch = tuning::PitchId::fromRatio(notes[k].pitch.ratio(), tuning::AnchorKind::Note, to.value);
          // VP.13b (M9): in a MIDI clip the anchors live in the originals: a later pass's member converts back
          // anchored to this pass's copy of its anchor.
          for (size_t k = firstConverted; k < converted.size(); ++k) {
            const tuning::PitchId& o = converted[k].original;
            if (const NoteId to = remapNote(noteAnchorOf(o), noteMap); to.valid())
              converted[k].original = tuning::PitchId::fromRatio(o.ratio(), tuning::AnchorKind::Note, to.value);
          }
        }
        // T7.13: this pass's groups — those whose anchor is in the pass — with the anchor's id in this pass; a group
        // already taken (an earlier pass of a loop) is a new group.
        if (c->groups) {
          std::sort(pass.begin(), pass.end());
          for (const JiGroup& grp : *c->groups) {
            if (!std::binary_search(pass.begin(), pass.end(), grp.anchor)) continue;
            JiGroup copy = grp;
            if (const NoteId to = remapNote(grp.anchor, noteMap); to.valid()) copy.anchor = to;
            if (!seen.insert(grp.id.value).second) copy.id = ids.jiGroup();
            jiGroups.push_back(std::move(copy));
          }
        }
      });
    }
    NoteClip c = withNotes(first, seqOf(std::move(notes)));
    std::sort(curves.begin(), curves.end(), [](const NoteCurves& a, const NoteCurves& b) { return a.note < b.note; });
    std::sort(jiGroups.begin(), jiGroups.end(), [](const JiGroup& a, const JiGroup& b) { return a.id < b.id; });
    std::sort(written.begin(), written.end(), [](const NoteWritten& a, const NoteWritten& b) { return a.note < b.note; });
    c.curves = curves.empty() ? nullptr : std::make_shared<const NoteCurveList>(std::move(curves));
    c.groups = jiGroups.empty() ? nullptr : std::make_shared<const JiGroupList>(std::move(jiGroups));
    c.written = written.empty() ? nullptr : std::make_shared<const NoteWrittenList>(std::move(written));
    std::sort(converted.begin(), converted.end(), [](const NoteConverted& a, const NoteConverted& b) { return a.note < b.note; });
    c.converted = converted.empty() ? nullptr : std::make_shared<const NoteConvertedList>(std::move(converted));
    pruneCurves(c);
    pruneJi(c);
    c.id = ids.clip();
    c.start = g.start;
    c.length = g.end - g.start;
    c.contentStart = 0;
    c.loop = ClipLoop{true, 0, c.length};
    c.active = true;
    ClipEditor& te = ed.editor(*g.track);
    te.clearRange(g.start, g.end, ids);
    e.clips.push_back({g.track->id, c.id});
    te.add(ClipSlot{c.id, std::make_shared<const NoteClip>(std::move(c)), nullptr});
  }
  ed.emit(batchOf(e));
  return e;
}

namespace {
EditResult clipLoopEdit(const Project& p, ClipRef clip, ClipLoop loop, std::string label) {
  PQ_DOC_TRY(checkLoop(loop));
  Result<ClipFound> f = findClip(p, clip);
  if (!f) return std::move(f).error();
  const NoteClip& c = *f->clip;
  Edit e = makeEdit(std::move(label));
  if (loop == c.loop) return e;
  batchOf(e).commands.push_back(SetClipLoop{clip, loop});
  if (const Ticks cs = contentStartAfterLoop(c.contentStart, c.loop, loop); cs != c.contentStart)
    batchOf(e).commands.push_back(SetClipBounds{clip, c.start, c.length, cs});
  e.clips.push_back(clip);
  return e;
}
}  // namespace

EditResult setClipLoop(const Project& p, ClipRef clip, ClipLoop loop) { return clipLoopEdit(p, clip, loop, "Clip Loop"); }

EditResult loopClipToSelection(const Project& p, ClipRef clip, Ticks contentStart, Ticks contentEnd) {
  PQ_DOC_TRY(checkRange(contentStart, contentEnd));
  return clipLoopEdit(p, clip, ClipLoop{true, contentStart, contentEnd}, "Loop Selection");
}

EditResult loopArrangementToSelection(const Project&, Ticks start, Ticks end) {
  PQ_DOC_TRY(checkRange(start, end));
  Edit e = makeEdit("Loop Selection");
  batchOf(e).commands.push_back(SetLoop{LoopRegion{start, end, true}});
  return e;
}

}  // namespace pq::doc::ops
