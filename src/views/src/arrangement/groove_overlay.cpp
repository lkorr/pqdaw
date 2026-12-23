// GR.14 (docs/plans/GR.md "GR.14"): groove mode's overlay on the track rows — see groove_strip.h (GrooveOverlay). The
// rows' grooves are drawn and hit-tested with ONE scratch GrooveEditor set to a section at a time (the strip's set is
// drawn with the strip's shown groove, so a draft and a running drag show at once); a node drag is the strip's own
// editor and gesture on the row's band (the lanes and the strip share the time axis: only the y mapping differs).
// GL.4: the main curve is the section's COMPOSED warp (what plays: both layers); the edited layer's nodes are drawn and
// hit-tested where they lie on it (the other layer warps nothing) and on the strip's open set (see Section::nodes).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

#include "groove_strip.h"
#include "internal.h"
#include "pq/ui/theme.h"

namespace pq::views::arrangement {

using namespace pq::ui;

namespace {

constexpr float kOverlayPad = 3.0f;  // logical px between the band's edges and phase 0 / 1
constexpr float kStripPad = 6.0f;    // the strip lane's (GrooveEditor's default)

// GU3: where nothing is applied: a faint dotted line (as an envelope nothing drives), its dots fixed to the screen so
// partial repaints meet.
void dotted(DrawList& dl, float x0, float x1, float y, float thin, float unit, Rgba c) {
  const float step = 6.0f * unit, on = 3.0f * unit;
  for (float x = std::floor(x0 / step) * step; x < x1; x += step) {
    const float a = std::max(x, x0), b = std::min(x + on, x1);
    if (b > a) dl.addRectFilled({a, y, b, y + thin}, c);
  }
}

}  // namespace

GrooveOverlay::GrooveOverlay(ArrangementView& view, GrooveStrip& strip) : view_(view), s_(strip) { ed_.setPad(kOverlayPad); }

IRect GrooveOverlay::band(int32_t row) const {
  const EditSurface& surf = view_.surfaces().own();
  if (row < 0 || static_cast<size_t>(row) >= surf.rows().size()) return {};
  IRect r = surf.rowLaneRect(row);
  r.h = std::max(0, r.h - 1);  // the separator row
  const UiScale s = view_.tree() ? view_.tree()->uiScale() : UiScale{};
  // Under the clips' title strips (as automation mode's envelopes), when the row is tall enough.
  int32_t top = r.y + surf.clipTitleHeight(row) + s.px(2.0f);
  int32_t bottom = r.bottom() - s.px(2.0f);
  if (bottom - top < s.px(10.0f)) {
    top = r.y + std::min(2, r.h / 4);
    bottom = r.bottom() - std::min(2, r.h / 4);
  }
  return {r.x, top, r.w, std::max(1, bottom - top)};
}

void GrooveOverlay::collect(doc::TrackId track) const {
  secs_.clear();
  const doc::Snapshot& p = view_.context().doc();
  if (!p) return;
  // GL.5: the sections of the groove the track uses (none: Off); a disabled groove's are drawn faint (`live` false).
  const doc::GrooveSlot* g = doc::trackGroove(*p, track);
  if (g == nullptr) return;
  // The focused group's stretches on this track, as the window shows them (a draft, a running gesture's proposal).
  const GrooveGroup* set = s_.region() != nullptr && s_.focused() < s_.groups().size() ? &s_.groups()[s_.focused()] : nullptr;
  size_t own = 0;
  if (set) {
    const doc::GrooveLayer l = s_.layer();
    const doc::GrooveLayers& layers = s_.shownLayers();
    const bool idle = set->straight && s_.draft() && doc::grooveLayersIsStraight(layers);
    for (const GrooveGroup::Piece& q : set->pieces) {
      if (std::find(q.tracks.begin(), q.tracks.end(), track) == q.tracks.end()) continue;
      // Its nodes always show (the window edits them); a set a drag adopted shows them while it runs.
      secs_.push_back({q.range.start, q.range.end, &layers, true, l, s_.open() || drag_ || !s_.otherLayerWarps(layers, l), g->enabled, idle, set->straight ? s_.colourOf(layers) : set->colour});
      ++own;
    }
  }
  for (const doc::GrooveSection& r : g->sections) {
    // What the set replaces is not drawn twice; a part of a section it took leaves the section's other parts.
    const doc::GrooveLayer l = s_.layerOf(g->id, r.groove);
    Ticks at = r.range.start;
    auto part = [&](Ticks to) {
      if (to > at) secs_.push_back({at, to, &r.groove, false, l, !s_.otherLayerWarps(r.groove, l), g->enabled, false, s_.colourOf(r.groove)});
    };
    for (size_t i = 0; i < own; ++i) {
      if (secs_[i].end <= at || secs_[i].begin >= r.range.end) continue;
      part(secs_[i].begin);
      at = std::max(at, secs_[i].end);
    }
    part(r.range.end);
  }
  if (secs_.size() > 1) std::sort(secs_.begin(), secs_.end(), [](const Section& a, const Section& b) { return a.begin < b.begin; });
}

const doc::Groove& GrooveOverlay::grooveOf(const Section& s) const {
  return s.set ? s_.shown() : s_.layerShown(*s.layers, s.begin, shown_, s.layer);
}

void GrooveOverlay::setup(const Section& s) const {
  ed_.setScale(view_.tree() ? view_.tree()->scale() : 1.0f);
  ed_.setNormalized(grooveOf(s));
  const double t0 = view_.originTick();
  ed_.setAxis({static_cast<double>(view_.xOfTick(t0)), t0, view_.devicePxPerTick()});
  const groove::CycleRange r{s.begin, s.end, s.begin};
  ed_.setRanges(std::span<const groove::CycleRange>(&r, 1));
}

void GrooveOverlay::paint(PaintContext& ctx, const IRect& canvas) {
  const Theme* th = ctx.res.theme;
  const double k = view_.devicePxPerTick();
  if (!th || !(k > 0.0)) return;
  const IRect c = intersect(canvas, ctx.clip);
  if (c.empty()) return;
  DrawList& dl = ctx.dl;
  const auto rows = view_.rows();
  const int32_t localTop = c.y - canvas.y, localBottom = c.bottom() - canvas.y;
  auto it = std::upper_bound(rows.begin(), rows.end(), localTop, [](int32_t y, const ArrangementRow& r) { return y < r.y + r.h; });
  const float scale = ctx.scale.factor;
  const float thin = std::max(1.0f, std::round(scale));
  const Rgba flat = withAlpha(th->text.primary, 90);
  const double minCycle = static_cast<double>(kOverlayMinCyclePx * scale);
  for (; it != rows.end() && it->y < localBottom; ++it) {
    const int32_t row = static_cast<int32_t>(it - rows.begin());
    const IRect b = band(row);
    const IRect vis = intersect(b, c);
    if (vis.empty()) continue;
    // The clips step back under a veil (automation mode's), so the groove reads on every clip colour and the clips'
    // notes stay readable under it.
    dl.addRectFilled(vis.toRect(), th->automation.veil);
    collect(it->id);
    const float mid = std::floor(static_cast<float>(b.y) + 0.5f * static_cast<float>(b.h));
    const float vx0 = static_cast<float>(vis.x), vx1 = static_cast<float>(vis.right());
    float x = vx0;  // straight (a flat line) from here to the next section
    for (const Section& sec : secs_) {
      const float x0 = std::floor(view_.xOfTick(static_cast<double>(sec.begin)));
      const float x1 = std::floor(view_.xOfTick(static_cast<double>(sec.end)));
      if (x1 <= vx0) continue;
      if (x0 >= vx1) break;
      if (x0 > x) dotted(dl, x, x0, mid, thin, scale, flat);
      x = std::max(x, x1);
      const float sx0 = std::max(x0, vx0), sx1 = std::min(x1, vx1);
      if (sx1 <= sx0) continue;
      // GL.4: the composed warp (what plays) is the main curve where the other layer warps too; else the edited layer
      // is what plays (drawn with its nodes).
      if (sec.idle && hoverRow_ != row) {  // GU3: nothing applied yet; its points come up under the pointer
        dotted(dl, sx0, sx1, mid, thin, scale, flat);
        continue;
      }
      const Rgba accentLive = sec.idle ? withAlpha(th->text.primary, 110) : sec.colour;
      if (sec.set && s_.open() && !sec.idle)  // the groove the window edits
        dl.addRectFilled({sx0, static_cast<float>(vis.y), sx1, static_cast<float>(vis.bottom())}, withAlpha(accentLive, 34));
      const bool composed = s_.otherLayerWarps(*sec.layers, sec.layer);
      const GrooveStrip::Composed* cw = composed ? &s_.composed(*sec.layers) : nullptr;
      const Ticks cycle = composed ? (sec.nodes ? std::min(cw->period, grooveOf(sec).period) : cw->period) : grooveOf(sec).period;
      if (static_cast<double>(cycle) * k < minCycle) {  // too dense to read: the section as a band
        dl.addRectFilled({sx0, mid - thin, sx1, mid + 2.0f * thin}, withAlpha(accentLive, sec.live ? 200 : 90));
        continue;
      }
      setup(sec);
      const bool hot = hover_.hit.valid() && hover_.track == it->id && hover_.start == sec.begin;
      (void)ed_.setHover(hot ? hover_.hit : groove::GrooveEditor::Hit{});
      const IRect sv{static_cast<int32_t>(sx0), vis.y, static_cast<int32_t>(sx1 - sx0), vis.h};
      dl.pushClip(sv.toRect());
      const Rgba accent = sec.live ? accentLive : withAlpha(accentLive, 90);  // GL.5: a disabled groove plays straight
      if (composed) {
        composedEd_.setScale(view_.tree() ? view_.tree()->scale() : 1.0f);
        composedEd_.setPad(kOverlayPad);
        composedEd_.setComposed(cw->period, cw->nodes);
        composedEd_.setAxis(ed_.axis());
        composedEd_.setRanges(ed_.ranges());
        composedEd_.paint(dl, *th, accent, b, sv, groove::GrooveEditor::Look::Curve);
        if (sec.nodes) ed_.paint(dl, *th, withAlpha(accent, 150), b, sv, groove::GrooveEditor::Look::Overlay);  // the edited layer
      } else {
        ed_.paint(dl, *th, accent, b, sv, groove::GrooveEditor::Look::Overlay);
      }
      dl.popClip();
    }
    if (x < vx1) dotted(dl, x, vx1, mid, thin, scale, flat);
  }
}

bool GrooveOverlay::takes(Vec2 p) const {
  if (!s_.mode()) return false;
  const EditSurface& surf = view_.surfaces().own();
  const int32_t row = surf.rowAt(p.y);
  if (row < 0) return false;
  const ArrangementRow& ar = surf.rows()[static_cast<size_t>(row)];
  if (!ar.group && !ar.track->clips.empty()) {
    // The clips' title strips stay the clips' (move, Alt-copy, select), as in automation mode.
    const IRect lane = surf.rowLaneRect(row);
    if (p.y < static_cast<float>(lane.y + 1 + surf.clipTitleHeight(row))) {
      const ClipIndex& ix = view_.model().clips(*ar.track);
      const auto t = static_cast<Ticks>(std::floor(surf.axis(row).tick(p.x)));
      const auto [a, z] = ix.visible(t, t + 1);
      if (a < z) return false;
    }
  }
  return true;
}

GrooveOverlay::NodeHit GrooveOverlay::nodeAt(int32_t row, Vec2 p) const {
  NodeHit out;
  const auto rows = view_.rows();
  const double k = view_.devicePxPerTick();
  if (row < 0 || static_cast<size_t>(row) >= rows.size() || !(k > 0.0)) return out;
  const IRect b = band(row);
  const float scale = view_.tree() ? view_.tree()->scale() : 1.0f;
  const float reach = groove::GrooveEditor::kHitPx * scale;
  collect(rows[static_cast<size_t>(row)].id);
  for (const Section& sec : secs_) {
    if (!sec.nodes) continue;  // GL.4: only the composed curve there (a click opens the strip on it)
    if (p.x < view_.xOfTick(static_cast<double>(sec.begin)) - reach || p.x > view_.xOfTick(static_cast<double>(sec.end)) + reach) continue;
    if (static_cast<double>(grooveOf(sec).period) * k < static_cast<double>(kOverlayMinCyclePx * scale)) continue;  // drawn as a band
    setup(sec);
    if (const groove::GrooveEditor::Hit h = ed_.hitTest(p, b); h.valid()) {
      out.sec = sec;
      out.hit = h;
      return out;
    }
  }
  return out;
}

const doc::GrooveSection* GrooveOverlay::sectionAt(doc::TrackId track, Ticks tick) const {
  const doc::Snapshot& p = view_.context().doc();
  const doc::GrooveSlot* g = p ? doc::trackGroove(*p, track) : nullptr;
  if (g == nullptr) return nullptr;
  for (const doc::GrooveSection& r : g->sections)
    if (tick >= r.range.start && tick < r.range.end) return &r;
  return nullptr;
}

Vec2 GrooveOverlay::nodePos(doc::TrackId track, Ticks cycleStart, int node) const {
  const int32_t row = view_.surfaces().own().rowOf(track);
  if (row < 0) return {};
  collect(track);
  for (const Section& sec : secs_) {
    if (cycleStart < sec.begin || cycleStart >= sec.end) continue;
    if (!sec.nodes) return {};
    setup(sec);
    if (node < 0 || static_cast<size_t>(node) >= ed_.nodes().size() || ed_.groove().period <= 0) return {};
    return {ed_.nodeX(cycleStart, node), ed_.phaseY(ed_.nodePhase(node), band(row))};
  }
  return {};
}

const GrooveStrip::Composed* GrooveOverlay::curveAt(doc::TrackId track, Ticks tick) const {
  collect(track);
  for (const Section& sec : secs_)
    if (tick >= sec.begin && tick < sec.end) return &s_.composed(*sec.layers);
  return nullptr;
}

bool GrooveOverlay::nodesShown(doc::TrackId track, Ticks tick) const {
  collect(track);
  for (const Section& sec : secs_)
    if (tick >= sec.begin && tick < sec.end) return sec.nodes;
  return false;
}

void GrooveOverlay::damageRow(int32_t /*row*/) { view_.lanes().markDirty(); }

void GrooveOverlay::setHover(const Hover& h) {
  if (h.track == hover_.track && h.start == hover_.start && h.hit.node == hover_.hit.node && h.hit.cycleStart == hover_.hit.cycleStart) return;
  const int32_t old = hover_.row;
  hover_ = h;
  if (old >= 0) damageRow(old);
  if (h.row >= 0) damageRow(h.row);
}

void GrooveOverlay::clearHover() {
  if (drag_) return;
  setHover({});
  if (std::exchange(hoverRow_, -1) >= 0) damageRow(0);
}

bool GrooveOverlay::hoverAt(Vec2 p) {
  if (drag_) return true;
  if (!takes(p)) {
    setHover({});
    return false;
  }
  const int32_t row = view_.surfaces().own().rowAt(p.y);
  if (std::exchange(hoverRow_, row) != row) damageRow(row);
  const NodeHit h = nodeAt(row, p);
  setHover(h.valid() ? Hover{view_.rows()[static_cast<size_t>(row)].id, h.sec.begin, h.hit, row} : Hover{});
  return true;
}

std::optional<Cursor> GrooveOverlay::cursorAt(Vec2 p) const {
  if (drag_) return Cursor::ResizeEW;
  if (!takes(p)) return std::nullopt;
  return nodeAt(view_.surfaces().own().rowAt(p.y), p).valid() ? Cursor::ResizeEW : Cursor::Arrow;
}

void GrooveOverlay::dragEnded() noexcept {
  drag_ = false;
  showAfter_ = false;
  dragRow_ = -1;
  hover_ = {};
}

void GrooveOverlay::abortDrag() {
  press_.reset();
  if (!drag_) return;
  s_.editor.cancelDrag();
  s_.endGesture(false);
  if (showAfter_) s_.close();  // the set the drag adopted was never shown
  dragEnded();
  view_.lanes().markDirty();
}

bool GrooveOverlay::pointer(const PointerEvent& e) {
  switch (e.type) {
    case PointerType::Down: {
      if (!s_.mode() || e.button != PointerButton::Left || !takes(e.pos)) return false;
      const int32_t row = view_.surfaces().own().rowAt(e.pos.y);
      const doc::TrackId track = view_.rows()[static_cast<size_t>(row)].id;
      view_.automation().clearSelection();
      const NodeHit h = (e.mods & (mod::kShift | mod::kCtrl)) ? NodeHit{} : nodeAt(row, e.pos);
      if (h.valid()) {
        // The set the drag moves (groove_strip.h): the strip's when the section is in it, else the section with its
        // equals on the other selected tracks — taken by the strip, which is shown when the drag ends.
        const bool shown = s_.open();
        // (another groove of the open window: that one is edited; else the section, with its equals on the selected tracks)
        if (!h.sec.set && !(shown && s_.focusAt(track, h.sec.begin)) && !s_.adopt(s_.setFor(track, h.sec.begin, s_.selectionTargets()), h.sec.begin)) return true;
        if (UiTree* t = view_.tree()) t->setFocus(&view_);  // the arrangement's keys (Esc)
        const float scale = view_.tree() ? view_.tree()->scale() : 1.0f;
        s_.syncEditor(scale);
        s_.editor.setPad(kOverlayPad);  // the press is hit-tested on the row's band
        const bool began = s_.editor.beginDrag(e, band(row));
        s_.editor.setPad(kStripPad);
        if (!began) {
          if (!shown) s_.show();
          return true;
        }
        s_.beginGesture("Groove");
        drag_ = true;
        showAfter_ = !shown;
        dragRow_ = row;
        setHover({track, h.sec.begin, h.hit, row});
        view_.lanes().markDirty();
        return true;
      }
      // A body press: the editor's time selection, whatever clip is under it (the release decides: a range opens the
      // strip on it, a click on a section opens that section).
      Press p;
      p.track = track;
      p.tick = static_cast<Ticks>(std::floor(view_.tickAtX(e.pos.x)));
      p.selected = s_.selectionTargets();
      p.tracks = view_.selection().tracks;
      p.time = view_.selection().time;
      p.range = view_.selection().range;
      press_ = std::move(p);
      view_.editor().pressTime(e);
      return true;
    }
    case PointerType::Move: {
      if (!drag_) return false;
      if (const std::optional<doc::Groove> g = s_.editor.updateDrag(e.pos, e.mods)) {
        s_.preview(*g);
        char buf[96];
        std::snprintf(buf, sizeof buf, "Groove node at %.3f of the period%s", s_.editor.draggedFraction(),
                      s_.editor.draggedSnapped() ? " (snapped; Shift: free)" : "");
        view_.context().setStatus(buf);
        view_.lanes().markDirty();
      }
      return true;
    }
    case PointerType::Up: {
      if (e.button != PointerButton::Left) return false;
      if (drag_) {
        (void)s_.editor.endDrag();
        s_.endGesture(true);
        const bool show = showAfter_;
        dragEnded();
        if (show) s_.show();
        view_.lanes().markDirty();
        return true;
      }
      if (!press_) return false;
      const Press p = std::move(*press_);
      press_.reset();
      const bool live = view_.editor().dragging();  // (not after Esc: the selection went back)
      (void)view_.editor().pointer(e);
      if (!live || !s_.mode()) return true;
      const ArrangementView::Selection& sel = view_.selection();
      if (sel.time && sel.time->end > sel.time->start) {
        (void)s_.openFromSelection();  // the rows x range the drag covered
        return true;
      }
      // A click on a groove: the window on it. One of the open window's grooves: that one, the selection as it was; else
      // its bars, on the tracks that were selected with it.
      const doc::GrooveSection* r = sectionAt(p.track, p.tick);
      if (r == nullptr) return true;
      const bool among = p.tracks.size() > 1 && std::find(p.tracks.begin(), p.tracks.end(), p.track) != p.tracks.end();
      ArrangementView::Selection next;
      if (s_.open() && s_.focusAt(p.track, p.tick)) {
        next.tracks = p.tracks;
        next.time = p.time;
        next.range = p.range;
        next.insert = sel.time ? std::optional<Ticks>(sel.time->start) : std::nullopt;  // where Ctrl+E cuts
        view_.setSelection(std::move(next), false);
        return true;
      }
      next.tracks = among ? p.tracks : std::vector<doc::TrackId>{p.track};
      next.time = r->range;
      next.range = true;
      next.insert = sel.time ? std::optional<Ticks>(sel.time->start) : std::nullopt;
      view_.setSelection(std::move(next), false);
      if (!s_.openFromSelection()) return true;
      (void)s_.focusAt(p.track, p.tick);
      return true;
    }
    default: return false;
  }
}

}  // namespace pq::views::arrangement
