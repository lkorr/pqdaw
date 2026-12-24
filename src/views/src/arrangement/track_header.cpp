// Track headers (T3.8 display, T3.10 interaction): group stripes and indent, a title bar in the track colour with the
// name and, for groups, the fold triangle; the mixer section (T3.10's MixerStrip, added by installMixer) over the
// rest (RT.4: volume / pan and the input line in the name column under the title, the side column at the right). A click selects the track, the bottom edge resizes the row, right-click opens the track menu, Ctrl+R renames
// the title in place.

#include <algorithm>
#include <cmath>

#include "../common/paint.h"
#include "../common/selected_track.h"
#include "internal.h"
#include "pq/document/edit_tracks.h"
#include "pq/views/mixer/mixer.h"

namespace pq::views {

using namespace pq::ui;
namespace am = arrangement_metrics;

TrackHeader::TrackHeader(std::string name, ArrangementView& view) : Control(std::move(name)), view_(view) {
  setLayout(LayoutKind::Custom);
  fold_ = &add<arrangement::FoldButton>(view);
  mixer_ = &add<Widget>("mixer");
  mixer_->setLayout(LayoutKind::Row);
  mixer_->setVisible(false);
  mixer_->setHittable(false);  // RT.4: it covers the title bar; its controls are hit, its empty parts are the header's
  chip_ = &add<Widget>("chip");
  chip_->setLayout(LayoutKind::Stack);
  chip_->setHittable(false);  // RT.4: empty on an audio track, over its Audio From (the chip itself is hit)
  // T3.15: automation-mode parameter chooser and the lanes toggle (hidden until needed).
  chooser_ = &add<arrangement::ParamChooser>(view);
  chooser_->setVisible(false);
  lanesToggle_ = &add<arrangement::LanesToggle>(view);
  lanesToggle_->setVisible(false);
  // T4.16a: both open / flip something on a click.
  chooser_->setCursor(Cursor::Pointer);
  lanesToggle_->setCursor(Cursor::Pointer);
  setInfo("Track Title Bar",
          "Click to select the track (Shift: all from the last one to it, Ctrl: one more or less); drag its bottom edge to resize it; right-click for "
          "rename, insert, group and colour. A group's triangle folds or unfolds its tracks.");
}

TrackHeader::~TrackHeader() = default;

void TrackHeader::bind(const ArrangementRow& row, std::span<const ArrangementRow> rows) {
  const doc::Track& t = *row.track;
  // A new track node alone (any edit of the track, e.g. each frame of a volume drag) changes nothing the header
  // draws itself: what it shows is compared field by field below (T3.x-fix-paint: the dragged track's whole header
  // was repainted per frame). The mixer section's controls repaint their own changes.
  bool changed = id_ != row.id || folded_ != row.folded || depth_ != row.depth;
  if (id_ != row.id && rename_) endRename(false);  // the row now shows another track
  track_ = row.track;
  id_ = row.id;
  group_ = row.group;
  folded_ = row.folded;
  depth_ = row.depth;
  if (name_ != t.name) {
    name_ = t.name;
    changed = true;
  }
  if (colour_ != t.colour.rgb || active_ != t.active) changed = true;
  // FZ.3: the frozen badge and the render's status (cached by the context: no per-header source reads).
  const FreezeView& fz = view_.context().freezeStatus(row.id);
  if (frozen_ != t.frozen || !(freeze_ == fz)) {
    frozen_ = t.frozen;
    freeze_ = fz;
    tip_.clear();
    if (frozen_) {
      switch (freeze_.state) {
        case FreezeView::State::Rendering:
          tip_ = "Frozen: rendering " + std::to_string(static_cast<int>(std::lround(100.0f * freeze_.progress))) +
                 " % (the track plays live meanwhile)";
          break;
        case FreezeView::State::Failed: tip_ = "Freeze failed: " + freeze_.error + " (the track plays live)"; break;
        case FreezeView::State::Ready: tip_ = "Frozen: the track plays its render (Unfreeze Track to edit it)"; break;
        case FreezeView::State::None: tip_ = "Frozen (Unfreeze Track to edit it)"; break;
      }
    }
    changed = true;
  }
  colour_ = t.colour.rgb;
  active_ = t.active;
  // Group stripes: outermost first. Compared, so a group's colour change repaints its members' headers.
  size_t n = 0;
  for (int32_t p = row.parent; p >= 0; p = rows[static_cast<size_t>(p)].parent) ++n;
  if (ancestorColours_.size() != n) {
    ancestorColours_.assign(n, 0);
    changed = true;
  }
  size_t i = n;
  for (int32_t p = row.parent; p >= 0; p = rows[static_cast<size_t>(p)].parent) {
    const uint32_t c = rows[static_cast<size_t>(p)].track->colour.rgb;
    if (ancestorColours_[--i] != c) {
      ancestorColours_[i] = c;
      changed = true;
    }
  }
  const bool sel = view_.editor().trackSelected(id_);
  const bool alone = sel && view_.editor().tracksSelected();
  if (sel != selected_ || alone != alone_) {
    selected_ = sel;
    alone_ = alone;
    changed = true;
  }
  // T6.10: a MIDI / audio track with take lanes folds them with the same triangle.
  const bool foldable = group_ || (!row.bottom && !t.takes.empty());
  if (fold_->visible() != foldable) changed = true;
  fold_->setVisible(foldable);
  static_cast<arrangement::FoldButton*>(fold_)->setTrack(id_, folded_);
  // T3.15: the parameter chooser (automation mode) and the lanes toggle (automation mode, or lanes shown; not for
  // the pinned returns / master, whose envelopes show only over their rows).
  const ArrangementAutomation& au = view_.automation();
  const bool lanes = !row.bottom && au.lanesShown(id_);
  const bool toggle = !row.bottom && (au.mode() || lanes);
  if (bottomRow_ != row.bottom || lanesToggle_->visible() != toggle || (au.mode() != chooserWanted_)) changed = true;
  bottomRow_ = row.bottom;
  chooserWanted_ = au.mode();
  lanesToggle_->setVisible(toggle);
  static_cast<arrangement::LanesToggle*>(lanesToggle_)->set(id_, lanes);
  if (au.mode()) {
    const doc::ParamRef r = au.chosen(id_);
    const doc::Project& p = *view_.shown();
    const bool automated = view_.model().lane(r).lane != nullptr;
    static_cast<arrangement::ParamChooser*>(chooser_)->set(id_, paramShortName(p, r, view_.context().deviceLibrary()), automated, view_.context().automationOverridden(r));
  }
  if (changed) {
    invalidateArrange();
    markDirty();
  }
}

void TrackHeader::syncSelected() {
  const bool sel = id_.valid() && view_.editor().trackSelected(id_);
  const bool alone = sel && view_.editor().tracksSelected();
  if (sel == selected_ && alone == alone_) return;
  selected_ = sel;
  alone_ = alone;
  markDirty();
}

Rgba TrackHeader::titleColour() const noexcept { return active_ ? hex(colour_) : arrangement::inactiveColour(); }

IRect TrackHeader::titleRect() const noexcept {
  const IRect r = rect();
  const UiScale s = tree() ? tree()->uiScale() : UiScale{};
  const int32_t indent = s.px(am::kGroupIndent * static_cast<float>(depth_));
  const int32_t mix = mixer_->visible() ? s.px(view_.headerSideWidth()) : 0;
  const int32_t h = std::min(std::max(0, r.h - 1), s.px(am::kTitleHeight));
  return {r.x + indent, r.y, std::max(0, r.w - indent - mix), h};
}

void TrackHeader::arrange(LayoutPass& pass) {
  const IRect r = rect();
  const UiScale s(pass.scale());
  const float sideW = view_.headerSideWidth();
  if (mixer_->visible() != (sideW > 0.0f)) mixer_->setVisible(sideW > 0.0f);
  const IRect t = titleRect();
  if (fold_->visible()) pass.place(*fold_, {t.x, t.y, std::min(t.w, s.px(18.0f)), t.h});
  if (lanesToggle_->visible()) pass.place(*lanesToggle_, {t.right() - std::min(t.w, s.px(16.0f)), t.y, std::min(t.w, s.px(16.0f)), t.h});
  // RT.4: the mixer section spans the header right of the group stripes (the strip leaves the title's area empty).
  if (mixer_->visible()) pass.place(*mixer_, {t.x, r.y, std::max(0, r.right() - t.x), std::max(0, r.h - 1)});
  // The chip section: the name column's third line (under volume / pan; an audio track has its input there), at the
  // mixer's name-column inset, when the row is tall enough.
  const int32_t cy = r.y + s.px(2.0f * am::kHeaderLine + 3.0f), ch = s.px(am::kChipHeight);
  const int32_t cx = t.x + s.px(4.0f);
  const int32_t cw = std::max(0, std::min(s.px(am::kChipWidth), t.right() - s.px(2.0f) - cx));
  // T3.15: in automation mode the parameter chooser takes that line (Live's header shows its choosers in the name
  // column); RT.4: the chip, or an audio track's input choosers (MixerStrip::setInputLineHidden), give way to it.
  const int32_t qh = s.px(automation_metrics::kChooserHeight);
  // BR22.A: a low row's sends take the line (they always show).
  const size_t sends = view_.sendCount(id_);
  const bool sendsHere = sends > 0 && mixer_metrics::headerSendLine(view_.isReturn(id_), sends, static_cast<float>(r.h) / pass.scale(), chooserWanted_) < 3.0f;
  const bool lineFits = !sendsHere && cy + ch <= r.bottom() - 1 && cw > s.px(12.0f);
  const bool chooser = chooserWanted_ && lineFits;
  const bool chipFits = lineFits && !chooser;
  if (chip_->visible() != chipFits) chip_->setVisible(chipFits);
  if (chipFits) pass.place(*chip_, {cx, cy, cw, ch});
  if (chooser_->visible() != chooser) chooser_->setVisible(chooser);
  if (chooser) pass.place(*chooser_, {cx, cy, std::max(0, t.right() - s.px(2.0f) - cx), qh});
  if (rename_) {
    const int32_t padL = fold_->visible() ? s.px(18.0f) : s.px(2.0f);
    pass.place(*rename_, {t.x + padL, t.y + 1, std::max(0, t.w - padL - s.px(2.0f)), std::max(0, t.h - 2)});
  }
}

void TrackHeader::paint(PaintContext& ctx) {
  const Theme* thp = ctx.res.theme;
  if (!thp) return;
  const Theme& th = *thp;
  const IRect r = rect();
  DrawList& dl = ctx.dl;
  const float x0 = static_cast<float>(r.x), y0 = static_cast<float>(r.y);
  const float x1 = static_cast<float>(r.right()), y1 = static_cast<float>(r.bottom());
  // Lighter while clips or a time in the track are selected (Live); BR25.B: tinted and framed when the track itself is.
  dl.addRectFilled({x0, y0, x1, y1 - 1.0f}, alone_      ? selected_track::body(th, th.arrangement.header)
                                            : selected_ ? th.mixer.selected
                                                        : th.arrangement.header);
  dl.addRectFilled({x0, y1 - 1.0f, x1, y1}, th.arrangement.separator);
  // Group stripes: one per enclosing group, in its colour, filling the indent (Live marks grouped tracks so).
  const float indent = static_cast<float>(ctx.scale.px(am::kGroupIndent));
  for (size_t i = 0; i < ancestorColours_.size(); ++i) {
    const float sx = x0 + indent * static_cast<float>(i);
    dl.addRectFilled({sx, y0, sx + indent - 1.0f, y1 - 1.0f}, lerp(hex(ancestorColours_[i]), th.arrangement.header, 0.35f));
  }
  const IRect t = titleRect();
  if (t.empty()) return;
  const Rgba fill = titleColour();
  dl.addRectFilled(t.toRect(), fill);
  // FZ.3: a frozen track's title bar: the snowflake badge at its right end (the error colour when the render failed)
  // and, while it renders, a progress bar along its bottom edge.
  const IRect badge = freezeBadgeRect();
  if (!badge.empty()) {
    const bool failed = freeze_.state == FreezeView::State::Failed;
    dl.addRoundedRectFilled(badge.toRect(), static_cast<float>(ctx.scale.px(2.0f)), failed ? th.code.error : th.track.frozen);
    const float rad = 0.36f * static_cast<float>(std::min(badge.w, badge.h));
    paint::snowflake(dl, {static_cast<float>(badge.x) + 0.5f * static_cast<float>(badge.w), static_cast<float>(badge.y) + 0.5f * static_cast<float>(badge.h)},
                     rad, std::max(1.0f, static_cast<float>(ctx.scale.px(1.0f))), th.surface.background);
    if (freeze_.state == FreezeView::State::Rendering) {
      const float h = static_cast<float>(std::max(2, ctx.scale.px(2.0f)));
      const float bx0 = static_cast<float>(t.x), bx1 = static_cast<float>(t.right()), by1 = static_cast<float>(t.bottom());
      dl.addRectFilled({bx0, by1 - h, bx1, by1}, withAlpha(th.surface.background, 160));
      const float p = std::clamp(freeze_.progress, 0.0f, 1.0f);
      if (p > 0.0f) dl.addRectFilled({bx0, by1 - h, bx0 + std::round((bx1 - bx0) * p), by1}, th.track.frozen);
    }
  }
  if (rename_) return;  // the text field draws the name
  const Rgba text = view_.model().clipTextColour(th, fill);
  if (const ThemeFonts* f = ctx.res.uiFonts) {
    const int32_t padL = fold_->visible() ? ctx.scale.px(18.0f) : ctx.scale.px(6.0f);
    int32_t padR = lanesToggle_->visible() ? ctx.scale.px(18.0f) : ctx.scale.px(4.0f);  // T3.15: the lanes toggle
    if (!badge.empty()) padR = t.right() - badge.x + ctx.scale.px(3.0f);
    paint::text(ctx, f->bodyStrong, t, name_, text, TextAlign::Left, padL, padR);
  }
}

void TrackHeader::paintOver(PaintContext& ctx) {
  const IRect r = rect();
  if (alone_ && ctx.res.theme != nullptr) selected_track::frame(ctx.dl, *ctx.res.theme, {r.x, r.y, r.w, r.h - 1}, ctx.scale);
}

IRect TrackHeader::freezeBadgeRect() const noexcept {
  if (!frozen_) return {};
  const IRect t = titleRect();
  const UiScale s = tree() ? tree()->uiScale() : UiScale{};
  const int32_t side = std::min(t.h - 2 * s.px(2.0f), s.px(13.0f));
  if (side < s.px(6.0f) || t.w < side + s.px(40.0f)) return {};
  const int32_t right = t.right() - (lanesToggle_->visible() ? s.px(18.0f) : s.px(3.0f));
  return {right - side, t.y + (t.h - side) / 2, side, side};
}

std::string_view TrackHeader::tooltip() const { return tip_; }

bool TrackHeader::onResizeEdge(Vec2 pos) const noexcept {
  const float scale = tree() ? tree()->scale() : 1.0f;
  return rect().contains(pos) && pos.y >= static_cast<float>(rect().bottom()) - std::max(2.0f, am::kResizeGrab * scale) - 1.0f;
}

Cursor TrackHeader::cursorAt(Vec2 pos) const {
  if (view_.editor().draggingTracks()) return Cursor::Move;
  if (resizing_ || onResizeEdge(pos)) return Cursor::ResizeNS;
  return Control::cursorAt(pos);
}

bool TrackHeader::onPointer(const PointerEvent& e) {
  const float scale = tree() ? tree()->scale() : 1.0f;
  // Height resize: the bottom edge (Live drags the track's lower border).
  if (resizing_) {
    if (e.type == PointerType::Move) {
      const float h = resizeStartH_ + (e.pos.y - resizeStartY_) / scale;
      // T4.17 (Live): the edge of a selected track resizes every selected track to the same height.
      if (view_.editor().trackSelected(id_))
        for (const doc::TrackId t : view_.selection().tracks)
          if (t != id_) view_.setTrackHeight(t, h);
      view_.setTrackHeight(id_, h);
      return true;
    }
    if (e.type == PointerType::Up && e.button == PointerButton::Left) {
      resizing_ = false;
      return true;
    }
  }
  if (e.type == PointerType::Down && e.button == PointerButton::Left && onResizeEdge(e.pos)) {
    resizing_ = true;
    resizeStartY_ = e.pos.y;
    resizeStartH_ = view_.trackHeight(id_);
    return true;
  }
  // Right-click: the track menu (the track is selected first unless it already is).
  if (e.type == PointerType::Down && e.button == PointerButton::Right) {
    if (!view_.editor().trackSelected(id_)) view_.selectTrack(id_, mod::kNone);
    (void)view_.openTrackMenu(id_, e.pos);
    return true;
  }
  // Double-click on a group's title folds it (as the triangle does).
  if (e.type == PointerType::Down && e.button == PointerButton::Left && e.clickCount == 2 && group_ &&
      titleRect().contains(e.pos)) {
    view_.toggleFold(id_);
    return true;
  }
  // A click selects the track (Shift, Ctrl: several, Editor::selectTrack): `0` then toggles its activator (T3.9, Q15). BR23.A:
  // a drag moves it (Editor::pressTrack).
  if (e.type == PointerType::Down && e.button == PointerButton::Left) {
    view_.editor().pressTrack(id_, e);
    return true;
  }
  if (view_.editor().trackPressed() && e.type == PointerType::Move) {
    dragPos_ = e.pos;
    view_.editor().dragTracks(e.pos);
    if (view_.editor().draggingTracks() && view_.scrollTracksForDrag(e.pos, 0.0)) requestFrame();
    return true;
  }
  if (view_.editor().trackPressed() && e.type == PointerType::Up && e.button == PointerButton::Left) {
    dragScrolled_ = 0.0;
    view_.editor().releaseTracks();
    return true;
  }
  return e.type == PointerType::Up && (e.button == PointerButton::Left || e.button == PointerButton::Right);
}

void TrackHeader::onCaptureLost() {
  resizing_ = false;
  dragScrolled_ = 0.0;
  view_.editor().cancelTrackDrag();
}

// --- rename (Ctrl+R) ------------------------------------------------------------------------------------------------------

void TrackHeader::beginRename() {
  if (rename_ || !track_) return;
  rename_ = &add<TextEdit>("rename", name_);
  renameDone_ = false;
  rename_->buffer().selectAll();
  rename_->onCommit = [this](const std::string&) { endRename(true); };
  rename_->onCancel = [this] { endRename(false); };
  rename_->onBlur = [this] { endRename(false); };  // AQ.21: left as it was, it stayed open and blocked the next rename
  invalidateArrange();
  markDirty();
  if (UiTree* t = tree()) {
    t->layoutNow();
    t->setFocus(rename_, true);
  }
}

void TrackHeader::endRename(bool commit) {
  if (!rename_ || renameDone_) return;
  renameDone_ = true;
  const std::string text = rename_->text();
  const doc::TrackId id = id_;
  // Removed at the next frame: this may run inside the field's own callback.
  requestFrame();
  UiTree* t = tree();
  if (t && t->focus() == rename_) t->setFocus(&view_);
  if (commit && !text.empty() && text != name_) {
    ViewContext& ctx = view_.context();
    const auto e = doc::ops::renameTrack(*ctx.doc(), id, text);
    if (!e) ctx.setStatus("Rename: " + e.error().message);
    else if (Status s = ctx.store().dispatch(e->command); !s) ctx.setStatus("Rename: " + s.error().message);
  }
}

void TrackHeader::onFrame(double now) {
  // BR23.A: a track held near the edge of the tracks scrolls them.
  if (view_.editor().draggingTracks() && tree() != nullptr && tree()->captured() == this) {
    const double dt = dragScrolled_ > 0.0 ? std::clamp(now - dragScrolled_, 0.0, 0.1) : 1.0 / 60.0;
    if (view_.scrollTracksForDrag(dragPos_, 0.0)) {
      dragScrolled_ = now;
      (void)view_.scrollTracksForDrag(dragPos_, dt);
      tree()->layoutNow();
      view_.editor().dragTracks(dragPos_);
      requestFrame();
    } else {
      dragScrolled_ = 0.0;
    }
  }
  if (rename_ && renameDone_) {
    (void)removeChild(*rename_);
    rename_ = nullptr;
    renameDone_ = false;
    markDirty();
  }
}

namespace arrangement {

FoldButton::FoldButton(ArrangementView& view) : Control("fold"), view_(view) {
  setCursor(Cursor::Pointer);  // T4.16a
  setInfo("Fold / Unfold", "Shows or hides the tracks inside this group, or this track's take lanes.");
  setCursor(Cursor::Pointer);  // T4.16b
}

void FoldButton::setTrack(doc::TrackId id, bool folded) {
  id_ = id;
  if (folded != folded_) markDirty();
  folded_ = folded;
}

void FoldButton::paint(PaintContext& ctx) {
  const IRect r = rect();
  if (r.empty()) return;
  const float cx = static_cast<float>(r.x) + static_cast<float>(r.w) * 0.5f;
  const float cy = static_cast<float>(r.y) + static_cast<float>(r.h) * 0.5f;
  const float a = std::round(static_cast<float>(ctx.scale.px(4.0f)));
  if (!ctx.res.theme) return;
  // Drawn in the title text's colour (the parent header's title bar is under it).
  const auto* header = static_cast<const TrackHeader*>(parent());
  const Rgba col = view_.model().clipTextColour(*ctx.res.theme, header->titleColour());
  const Rgba c = hovered() ? lerp(col, rgba(255, 255, 255), 0.25f) : col;
  if (folded_)  // ▶
    ctx.dl.addTriangleFilled({cx - a * 0.6f, cy - a}, {cx + a * 0.8f, cy}, {cx - a * 0.6f, cy + a}, c);
  else  // ▼
    ctx.dl.addTriangleFilled({cx - a, cy - a * 0.6f}, {cx + a, cy - a * 0.6f}, {cx, cy + a * 0.8f}, c);
}

bool FoldButton::onPointer(const PointerEvent& e) {
  if (e.type == PointerType::Down && e.button == PointerButton::Left) {
    view_.toggleFold(id_);
    return true;
  }
  return e.type == PointerType::Up && e.button == PointerButton::Left;
}

}  // namespace arrangement

}  // namespace pq::views
