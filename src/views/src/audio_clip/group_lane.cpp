// ZW.7: the lane behind the sample window's clips (group_lane.h).

#include "group_lane.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "../arrangement/internal.h"
#include "../arrangement/lane_paint.h"

namespace pq::views::audio_clip {

using namespace pq::ui;
using arrangement::Editor;
using arrangement::Surfaces;

ArrangementView* GroupLane::ready() const {
  if (set() != nullptr) return arr_;
  const UiTree* t = in_.tree();
  arr_ = t != nullptr ? dynamic_cast<ArrangementView*>(t->find("main/body/top/track-area/arrangement")) : nullptr;
  if (arr_ != nullptr) arr_->surfaces().add(const_cast<GroupLane&>(*this));
  return arr_;
}

// --- input ----------------------------------------------------------------------------------------------------------

bool GroupLane::pointer(const PointerEvent& e) {
  ArrangementView* const arr = ready();
  if (arr == nullptr) return false;
  const Surfaces::Bind bind(arr->surfaces(), this);
  if (e.type == PointerType::Down) arr->automation().clearSelection();  // (one selection at a time: Delete, Ctrl+D)
  const bool handled = arr->editor().pointer(e);
  arr->editor().dragStateChanged();
  return handled;
}

void GroupLane::hover(Vec2 p) {
  ArrangementView* const arr = ready();
  if (arr == nullptr || arr->editor().dragging()) return;
  const Surfaces::Bind bind(arr->surfaces(), this);
  arr->editor().hoverAt(p);
  hovers_ = arr->clipHover().clip.clip.valid();
}

void GroupLane::clearHover() {
  hovers_ = false;
  if (ArrangementView* const arr = ready()) arr->editor().clearHover();
}

void GroupLane::modsChanged(Mods m) {
  if (dragging()) ready()->editor().modsChanged(m);
}

Cursor GroupLane::cursor(Vec2 p) const {
  ArrangementView* const arr = ready();
  if (arr == nullptr) return Cursor::Arrow;
  const Surfaces::Bind bind(arr->surfaces(), const_cast<GroupLane*>(this));
  return arr->editor().cursorAt(p);
}

bool GroupLane::dragging() const { return set() != nullptr && arr_->editor().dragSurface() == this; }

bool GroupLane::abort() {
  if (!dragging()) return false;
  const Surfaces::Bind bind(arr_->surfaces(), this);
  arr_->editor().abortDrag();
  arr_->editor().dragStateChanged();
  return true;
}

namespace {
// Not here: what moves clips to another track or steps the tracks (there is one), zooms and scrolls the arrangement, or drops
// its selection (Esc).
constexpr std::array<std::string_view, 20> kActions = {
    "arrangement.copy",           "arrangement.cut",           "arrangement.paste",         "arrangement.duplicate",
    "arrangement.delete",         "arrangement.split",         "arrangement.consolidate",   "arrangement.loopSelection",
    "arrangement.insertTime",     "arrangement.duplicateTime", "arrangement.deleteTime",    "arrangement.toggleActive",
    "arrangement.selectAll",      "arrangement.markerLeft",    "arrangement.markerRight",   "arrangement.nudgeFineLeft",
    "arrangement.nudgeFineRight", "arrangement.extendLeft",    "arrangement.extendRight",   "arrangement.reverse"};
}  // namespace

std::string_view GroupLane::action(const KeyEvent& e) const {
  const std::string_view id = ctx_.keymap().lookup(ctx_.scope("arrangement"), chordOf(e));
  return std::find(kActions.begin(), kActions.end(), id) != kActions.end() ? id : std::string_view{};
}

bool GroupLane::invoke(std::string_view action, bool repeat) {
  ArrangementView* const arr = ready();
  const ActionRegistry& actions = ctx_.actions();
  const ActionIndex a = arr != nullptr ? actions.find(action) : kNoAction;
  if (a == kNoAction) return false;
  if (repeat && !actions.repeats(a)) return true;  // a held chord fires once
  const Surfaces::Bind bind(arr->surfaces(), this);
  return ctx_.actions().invoke(a);
}

bool GroupLane::run(const std::function<void(ActionIndex)>& how, std::string_view action) {
  ArrangementView* const arr = ready();
  const ActionIndex a = arr != nullptr ? ctx_.actions().find(action) : kNoAction;
  if (a == kNoAction || !ctx_.actions().enabled(a)) return false;
  const Surfaces::Bind bind(arr->surfaces(), this);
  how(a);
  return true;
}

// --- what is shown --------------------------------------------------------------------------------------------------

bool GroupLane::selected(doc::ClipId id) const { return ready() != nullptr && arr_->editor().selected(id); }

ArrangementView::ClipHover GroupLane::hovered() const {
  return hovers_ && ready() != nullptr ? arr_->clipHover() : ArrangementView::ClipHover{};
}

GroupLane::Step GroupLane::step() const {
  if (!dragging()) return {};
  const Editor::DragStep s = arr_->editor().dragStep();
  return {s.dt != 0, s.dt, static_cast<int>(s.kind), s.copy};
}

std::optional<GroupLane::Result> GroupLane::result() const {
  if (!dragging()) return std::nullopt;
  std::optional<Editor::DragResult> r = arr_->editor().dragResult();
  if (!r) return std::nullopt;
  return Result{std::move(r->doc), std::move(r->clips)};
}

std::optional<TickRange> GroupLane::range() const {
  if (!dragging() || arr_->editor().dragKind() != arrangement::DragKind::Range) return std::nullopt;
  const ArrangementView::Selection& s = arr_->selection();
  return s.range ? s.time : std::nullopt;
}

TimeWarp GroupLane::groove() const { return ready() != nullptr ? arr_->model().trackWarp(place_().track) : TimeWarp{}; }

void GroupLane::paintGrid(PaintContext& ctx, const IRect& over, const HitLines* clip) const {
  ArrangementView* const arr = ready();
  const Place p = place_();
  // (The lines within reach of a hit that is painted, too: they make its line as strong as it is.)
  const auto more = clip != nullptr ? static_cast<int32_t>(std::ceil(clip->reach)) : 0;
  const IRect r{p.rect.x, over.y, p.rect.w, over.h}, c = intersect(over, {ctx.clip.x - more, ctx.clip.y, ctx.clip.w + 2 * more, ctx.clip.h});
  if (arr == nullptr || ctx.res.theme == nullptr || c.empty() || !(p.k > 0.0)) return;
  arrangement::LanePaint lp{ctx, *ctx.res.theme, arr->model(), *arr, *ctx_.doc(), r, c, p.k, p.t0,
                            static_cast<Ticks>(std::floor(p.t0 + (static_cast<double>(c.x - r.x) - 1.0) / p.k)),
                            static_cast<Ticks>(std::ceil(p.t0 + (static_cast<double>(c.right() - r.x) + 1.0) / p.k)), 0};
  lp.arrangementLanes = false;
  const Rgba tick = ctx.res.theme->face.tick;
  const arrangement::GridInk light{withAlpha(tick, 150), withAlpha(tick, 90), withAlpha(tick, 48), clip};
  arrangement::paintGrid(lp, static_cast<float>(c.y), static_cast<float>(c.bottom()), clip != nullptr ? &light : nullptr);
}

// --- the surface ----------------------------------------------------------------------------------------------------

bool GroupLane::active() const {
  if (in_.tree() == nullptr || !place_().track.valid()) return false;
  for (const Widget* w = &in_; w != nullptr; w = w->parent())
    if (!w->visible()) return false;
  return true;
}

std::span<const ArrangementRow> GroupLane::rows() const {
  const doc::TrackId id = place_().track;
  const doc::Snapshot& now = ctx_.doc();
  if (doc_ != now || row_.id != id) {
    doc_ = now;
    row_ = {};
    row_.track = id.valid() ? doc::findTrackPtr(*now, id) : nullptr;
    if (row_.track != nullptr) row_.id = id;
  }
  return {&row_, row_.track != nullptr ? size_t{1} : size_t{0}};
}

int32_t GroupLane::rowAt(float y) const {
  const IRect r = place_().rect;
  return !rows().empty() && y >= static_cast<float>(r.y) && y < static_cast<float>(r.bottom()) ? 0 : -1;
}

// The editor draws and hit-tests a row's clips over [y + 1, bottom - 1).
IRect GroupLane::rowLaneRect(int32_t) const {
  const IRect r = place_().rect;
  return {r.x, r.y - 1, r.w, r.h + 2};
}

arrangement::TimeAxis GroupLane::axis(int32_t) const {
  const Place p = place_();
  return {static_cast<double>(p.rect.x), p.t0, std::max(1e-9, p.k)};
}

double GroupLane::gridPxPerTick() const { return axis(0).k / static_cast<double>(in_.tree() != nullptr ? in_.tree()->scale() : 1.0f); }

}  // namespace pq::views::audio_clip
