// Automation (T3.15): the arrangement's lane state, geometry, breakpoint editing (add / move / delete / select,
// Alt-drag curves, time selection, shapes) and the envelope menus.
//
// Like the clip drags (T3.9), a breakpoint drag never touches the document while it runs: the bands draw the lane's
// points as they will be (Drag::preview) and every frame damages only the columns between the moved points' unmoved
// neighbours, in every band showing that parameter. The edit is one pq::doc::ops builder dispatched on release: one
// undo step, an Automation-only ChangeSet (a lane created by the first edit of a parameter makes it Structural).

#include <algorithm>
#include <cmath>
#include <limits>

#include "../common/drag.h"
#include "groove_strip.h"
#include "internal.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/views/arrangement/automation.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_clips.h"

namespace pq::views {

using namespace pq::ui;
namespace am = arrangement_metrics;
namespace au = automation_metrics;
using arrangement::ClipIndex;
using arrangement::Model;

namespace {

// The id a point created by a click on the line has until the release dispatches it (the largest id: on a shared
// tick it sorts last, as the fresh id the document gives it will).
constexpr doc::BreakpointId kPendingPoint{std::numeric_limits<uint32_t>::max()};

bool pointLess(const doc::Breakpoint& a, const doc::Breakpoint& b) noexcept {
  return a.tick != b.tick ? a.tick < b.tick : a.id.value < b.id.value;
}

bool containsId(const std::vector<uint32_t>& sorted, uint32_t id) noexcept {
  return std::binary_search(sorted.begin(), sorted.end(), id);
}

}  // namespace

ArrangementAutomation::ArrangementAutomation(ArrangementView& view) : view_(view), ctx_(view.context()) {}
ArrangementAutomation::~ArrangementAutomation() = default;

Grid ArrangementAutomation::grid() const noexcept {
  return Grid(ctx_.grid(), view_.shown()->timeline->sigMap, geo().gridPxPerTick());
}

arrangement::EditSurface& ArrangementAutomation::geo() const noexcept {
  if (drag_.kind != DragKind::None && drag_.surface != nullptr) return *drag_.surface;
  return view_.surfaces().current();
}

// ---- mode and lanes --------------------------------------------------------------------------------------------

void ArrangementAutomation::setMode(bool on) {
  if (on == mode_) return;
  mode_ = on;
  if (on) view_.grooveStrip().leaveMode();  // GR.14: one overlay on the rows at a time
  if (drag_.kind != DragKind::None && drag_.band.overClips) cancelDrag();
  if (!on && selOverClips_) clearSelection();
  ctx_.setStatus(on ? "Automation Mode on" : "Automation Mode off");
  view_.rowsChanged();  // headers show / hide their choosers; the rows repaint
}

ArrangementAutomation::TrackState& ArrangementAutomation::state(doc::TrackId t) { return tracks_[t.value]; }

const ArrangementAutomation::TrackState* ArrangementAutomation::findState(doc::TrackId t) const noexcept {
  const auto it = tracks_.find(t.value);
  return it == tracks_.end() ? nullptr : &it->second;
}

bool ArrangementAutomation::lanesShown(doc::TrackId t) const noexcept {
  const TrackState* s = findState(t);
  return s && s->shown;
}

// The first time a track's lanes are shown: its automated parameters whose lanes are visible (LaneView) pinned (TL.5:
// the saved pins). Not the EQ brush's: they are seen and moved in the Visualizer, and stay in the lane chooser.
void ArrangementAutomation::initLanes(TrackState& s, doc::TrackId t) {
  if (s.initialised) return;
  s.initialised = true;
  const doc::Project& p = *ctx_.doc();
  const doc::Track* tr = doc::findTrackPtr(p, t);
  if (!tr) return;
  const doc::ViewState& vs = ctx_.store().view();
  for (const doc::LanePtr& l : tr->lanes) {
    const auto it = vs.lanes.find(l->id);
    if ((it == vs.lanes.end() || it->second.visible) && paramValid(p, l->param) && !drawnByBrush(p, l->param)) s.pinned.push_back(l->param);
  }
}

void ArrangementAutomation::showLanes(doc::TrackId t, bool on) {
  // TL.2: a return / master too — its lanes show under its band lane in the project patch view (the arrangement's pinned
  // rows have none: A mode only; rebuildRows lays lanes out for the main rows).
  if (doc::findTrackPtr(*ctx_.doc(), t) == nullptr) return;
  TrackState& s = state(t);
  if (s.shown == on) return;
  s.shown = on;
  if (on) {
    initLanes(s, t);
    std::erase_if(s.pinned, [&](const doc::ParamRef& r) { return !paramValid(*ctx_.doc(), r); });
    if (!s.follow || !paramValid(*ctx_.doc(), *s.follow)) s.follow = chosen(t);
    s.followHidden = false;
  }
  view_.rowsChanged();
}

std::vector<doc::ParamRef> ArrangementAutomation::shownLanes(doc::TrackId t) const {
  std::vector<doc::ParamRef> out;
  if (const doc::Track* tr = doc::findTrackPtr(*ctx_.doc(), t)) lanesFor(*ctx_.doc(), *tr, out);
  return out;
}

// TL.5: the pinned lanes, then the follow lane unless its parameter is pinned (one lane per parameter) or it was hidden.
void ArrangementAutomation::lanesFor(const doc::Project& p, const doc::Track& t, std::vector<doc::ParamRef>& out) const {
  out.clear();
  const TrackState* s = findState(t.id);
  if (!s || !s->shown) return;
  for (const doc::ParamRef& r : s->pinned)
    if (paramValid(p, r) && std::find(out.begin(), out.end(), r) == out.end()) out.push_back(r);
  if (s->follow && !s->followHidden && paramValid(p, *s->follow) && std::find(out.begin(), out.end(), *s->follow) == out.end())
    out.push_back(*s->follow);
}

bool ArrangementAutomation::pinned(doc::TrackId t, const doc::ParamRef& p) const noexcept {
  const TrackState* s = findState(t);
  return s && std::find(s->pinned.begin(), s->pinned.end(), p) != s->pinned.end();
}

std::optional<doc::ParamRef> ArrangementAutomation::followParam(doc::TrackId t) const {
  const TrackState* s = findState(t);
  if (!s || !s->follow || !paramValid(*ctx_.doc(), *s->follow)) return std::nullopt;
  return s->follow;
}

bool ArrangementAutomation::isFollowLane(doc::TrackId t, const doc::ParamRef& p) const {
  const TrackState* s = findState(t);
  return s && s->shown && !s->followHidden && s->follow && *s->follow == p && !pinned(t, p);
}

// A lane's LaneView::visible (view state saved with the project): marks the project dirty when it changes.
void ArrangementAutomation::setLaneVisible(doc::LaneId lane, bool visible) {
  doc::LaneView& v = ctx_.store().view().lanes[lane];
  if (v.visible == visible) return;
  v.visible = visible;
  ctx_.viewStateChanged();
}

void ArrangementAutomation::setLaneParam(doc::TrackId t, size_t index, const doc::ParamRef& p) {
  TrackState& s = state(t);
  const std::vector<doc::ParamRef> shown = shownLanes(t);
  if (index >= shown.size() || shown[index] == p || !paramValid(*ctx_.doc(), p)) return;
  const doc::ParamRef cur = shown[index];
  const auto at = std::find(s.pinned.begin(), s.pinned.end(), cur);
  const auto other = std::find(s.pinned.begin(), s.pinned.end(), p);
  if (at != s.pinned.end()) {  // a pinned lane shows p (a pinned p swaps places; the follow lane's p swaps with it)
    if (other != s.pinned.end()) std::swap(*at, *other);
    else {
      *at = p;
      // The follow lane showing p swaps with it; one merged with this lane (the same parameter) moves along with it.
      if (s.follow && (*s.follow == p || *s.follow == cur)) s.follow = *s.follow == p ? cur : p;
    }
  } else {  // the follow lane: re-pointed (a pinned p: the two swap)
    if (other != s.pinned.end()) *other = cur;
    s.follow = p;
    s.followHidden = false;
  }
  if (const LaneLookup l = view_.model().lane(p); l.lane && pinned(t, p)) setLaneVisible(l.lane->id, true);
  view_.rowsChanged();
}

void ArrangementAutomation::showParam(doc::TrackId t, const doc::ParamRef& p) {
  const doc::Track* tr = doc::findTrackPtr(*ctx_.doc(), t);
  if (!tr || !paramValid(*ctx_.doc(), p)) return;
  choose(t, p);
  // TL.2: a return / master's lane is shown too (under its band lane in the project patch view; the arrangement's pinned
  // rows show only the chosen parameter, in A mode). TL.5: the follow lane is re-pointed (one lane, not one per press);
  // a pinned p is revealed.
  TrackState& s = state(t);
  const bool wasShown = s.shown;
  if (!wasShown) showLanes(t, true);  // (init, the follow lane's default)
  if (std::find(s.pinned.begin(), s.pinned.end(), p) != s.pinned.end()) {
    if (wasShown) return;  // its pinned lane is shown already
  } else {
    if (wasShown && s.follow && *s.follow == p && !s.followHidden) return;  // shown already: nothing changes
    s.follow = p;
    s.followHidden = false;
  }
  view_.rowsChanged();
}

void ArrangementAutomation::touchParam(doc::TrackId t, const doc::ParamRef& p) {  // PB.7
  if (doc::findTrackPtr(*ctx_.doc(), t) == nullptr || !paramValid(*ctx_.doc(), p)) return;
  choose(t, p);
  TrackState& s = state(t);
  if (!s.shown || std::find(s.pinned.begin(), s.pinned.end(), p) != s.pinned.end()) return;
  if (s.follow && *s.follow == p && !s.followHidden) return;
  s.follow = p;
  s.followHidden = false;
  view_.rowsChanged();
}

void ArrangementAutomation::pin(doc::TrackId t, const doc::ParamRef& p) {
  if (doc::findTrackPtr(*ctx_.doc(), t) == nullptr || !paramValid(*ctx_.doc(), p)) return;
  TrackState& s = state(t);
  initLanes(s, t);
  if (std::find(s.pinned.begin(), s.pinned.end(), p) != s.pinned.end()) return;
  s.pinned.push_back(p);
  if (!s.shown) {
    s.shown = true;
    if (!s.follow || !paramValid(*ctx_.doc(), *s.follow)) s.follow = p;
    s.followHidden = false;
  }
  if (const LaneLookup l = view_.model().lane(p); l.lane) setLaneVisible(l.lane->id, true);
  ctx_.setStatus("Pinned " + paramName(*ctx_.doc(), p, ctx_.deviceLibrary()));
  view_.rowsChanged();
}

void ArrangementAutomation::unpin(doc::TrackId t, const doc::ParamRef& p) {
  TrackState& s = state(t);
  if (std::erase(s.pinned, p) == 0) return;
  const bool stays = s.shown && s.follow && *s.follow == p && !s.followHidden;  // the follow lane keeps showing it
  if (!stays) {
    if (const LaneLookup l = view_.model().lane(p); l.lane) setLaneVisible(l.lane->id, false);
    if (drag_.kind != DragKind::None && !drag_.band.overClips && drag_.band.param == p && drag_.band.track == t) cancelDrag();
  }
  if (shownLanes(t).empty()) s.shown = false;
  ctx_.setStatus("Unpinned " + paramName(*ctx_.doc(), p, ctx_.deviceLibrary()));
  view_.rowsChanged();
}

bool ArrangementAutomation::addLane(doc::TrackId t) {
  const doc::Project& p = *ctx_.doc();
  const doc::Track* tr = doc::findTrackPtr(p, t);
  if (!tr) return false;
  TrackState& s = state(t);
  initLanes(s, t);
  const std::vector<doc::ParamRef> shown = shownLanes(t);
  const std::vector<ParamChoice> choices = paramChoices(p, *tr, ctx_.deviceLibrary());
  const ParamChoice* pick = nullptr;
  for (int pass = 0; pass < 2 && !pick; ++pass)  // automated parameters first (Live adds the next automated one)
    for (const ParamChoice& c : choices)
      if ((pass == 1 || c.automated) && std::find(shown.begin(), shown.end(), c.param) == shown.end() &&
          std::find(s.pinned.begin(), s.pinned.end(), c.param) == s.pinned.end()) {
        pick = &c;
        break;
      }
  if (!pick) {
    ctx_.setStatus("Every parameter of this track already has a lane");
    return false;
  }
  s.pinned.push_back(pick->param);  // TL.5: a lane of its own (pinned), above the follow lane
  if (!s.shown) {
    s.shown = true;
    if (!s.follow || !paramValid(p, *s.follow)) s.follow = pick->param;
    s.followHidden = false;
  }
  if (const LaneLookup l = view_.model().lane(pick->param); l.lane) setLaneVisible(l.lane->id, true);
  view_.rowsChanged();
  return true;
}

void ArrangementAutomation::hideLane(doc::TrackId t, size_t index) {
  TrackState& s = state(t);
  // `index` counts the shown (valid) lanes: map it onto the pinned list / the follow lane.
  const std::vector<doc::ParamRef> shown = shownLanes(t);
  if (index >= shown.size()) return;
  const doc::ParamRef r = shown[index];
  if (std::erase(s.pinned, r) > 0)
    if (const LaneLookup l = view_.model().lane(r); l.lane) setLaneVisible(l.lane->id, false);
  if (s.follow && *s.follow == r) s.followHidden = true;
  if (drag_.kind != DragKind::None && !drag_.band.overClips && drag_.band.param == r) cancelDrag();
  if (shownLanes(t).empty()) s.shown = false;
  view_.rowsChanged();
}

void ArrangementAutomation::hideLaneLater(doc::TrackId t, size_t index) {
  pendingHide_ = {t, index};
  view_.requestFrame();
}

void ArrangementAutomation::togglePinLater(doc::TrackId t, const doc::ParamRef& p) {
  pendingPin_ = {t, p};
  view_.requestFrame();
}

void ArrangementAutomation::runPending() {
  if (pendingPin_) {
    const auto [t, p] = *pendingPin_;
    pendingPin_.reset();
    setPinned(t, p, !pinned(t, p));
  }
  if (!pendingHide_) return;
  const auto [t, i] = *pendingHide_;
  pendingHide_.reset();
  hideLane(t, i);
}

doc::ParamRef ArrangementAutomation::chosen(doc::TrackId t) const {
  const doc::Project& p = *ctx_.doc();
  if (const TrackState* s = findState(t); s && s->chosen && paramValid(p, *s->chosen)) return *s->chosen;
  if (const doc::Track* tr = doc::findTrackPtr(p, t))
    for (const doc::LanePtr& l : tr->lanes)
      if (paramValid(p, l->param)) return l->param;
  return doc::ParamRef::track(doc::ParamKind::TrackVolume, t);
}

void ArrangementAutomation::choose(doc::TrackId t, const doc::ParamRef& p) {
  TrackState& s = state(t);
  if (s.chosen && *s.chosen == p) return;
  if (drag_.kind != DragKind::None && drag_.band.overClips && drag_.band.track == t) cancelDrag();
  s.chosen = p;
  view_.rowsChanged();
}

float ArrangementAutomation::laneHeight(doc::TrackId t, const doc::ParamRef& p) const {
  if (const LaneLookup l = view_.model().lane(p); l.lane) {
    const auto& lanes = ctx_.store().view().lanes;
    if (const auto it = lanes.find(l.lane->id); it != lanes.end() && it->second.height > 0)
      return std::clamp(static_cast<float>(it->second.height), au::kMinLaneHeight, au::kMaxLaneHeight);
  }
  if (const TrackState* s = findState(t))
    for (const auto& [r, h] : s->heights)
      if (r == p) return h;
  return au::kLaneHeight;
}

void ArrangementAutomation::setLaneHeight(doc::TrackId t, const doc::ParamRef& p, float logicalPx) {
  const float h = std::round(std::clamp(logicalPx, au::kMinLaneHeight, au::kMaxLaneHeight));
  if (h == laneHeight(t, p)) return;
  if (const LaneLookup l = view_.model().lane(p); l.lane) {
    ctx_.store().view().lanes[l.lane->id].height = static_cast<int32_t>(h);
    ctx_.viewStateChanged();
  } else {
    TrackState& s = state(t);
    auto it = std::find_if(s.heights.begin(), s.heights.end(), [&](const auto& e) { return e.first == p; });
    if (it == s.heights.end()) s.heights.emplace_back(p, h);
    else it->second = h;
  }
  view_.rowsChanged();
}

// ---- geometry ------------------------------------------------------------------------------------------------

AutomationBand ArrangementAutomation::laneBand(size_t i) const { return laneBand(geo(), i); }

std::optional<AutomationBand> ArrangementAutomation::rowBand(int32_t row, bool pinned) const { return rowBand(geo(), row, pinned); }

AutomationBand ArrangementAutomation::laneBand(const arrangement::EditSurface& s, size_t i) const {
  const AutomationLaneRow& lr = s.laneRows()[i];
  AutomationBand b;
  b.track = lr.track;
  b.param = lr.param;
  b.owner = lr.owner;
  b.lane = lr.lane;
  b.laneIndex = static_cast<int32_t>(i);
  b.row = lr.row;
  IRect r = s.laneRect(i);
  r.h = std::max(0, r.h - 1);  // the separator row
  b.rect = r;
  const UiScale us = view_.tree() ? view_.tree()->uiScale() : UiScale{};
  int32_t pad = us.px(au::kLanePad);
  if (r.h - 2 * pad < 4) pad = std::max(0, (r.h - 4) / 2);
  b.top = static_cast<float>(r.y + pad);
  b.bottom = static_cast<float>(r.bottom() - pad - 1);
  return b;
}

std::optional<AutomationBand> ArrangementAutomation::rowBand(const arrangement::EditSurface& surf, int32_t row, bool pinned) const {
  const auto rows = pinned ? surf.bottomRows() : surf.rows();
  if (row < 0 || static_cast<size_t>(row) >= rows.size()) return std::nullopt;
  const ArrangementRow& ar = rows[static_cast<size_t>(row)];
  AutomationBand b;
  b.track = ar.id;
  b.param = chosen(ar.id);
  const LaneLookup l = view_.model().lane(b.param);
  b.owner = l.owner;
  b.lane = l.lane;
  b.overClips = true;
  b.pinned = pinned;
  b.row = pinned ? -1 : row;
  IRect r = pinned ? surf.pinnedRowRect(static_cast<size_t>(row)) : surf.rowLaneRect(row);
  r.h = std::max(0, r.h - 1);
  b.rect = r;
  const UiScale s = view_.tree() ? view_.tree()->uiScale() : UiScale{};
  // Under the clips' title strips (Live draws the envelope over the clip bodies), when the row is tall enough.
  int32_t top = r.y + surf.clipTitleHeight(row) + s.px(2.0f);
  int32_t bottom = r.bottom() - s.px(3.0f);
  if (bottom - top < s.px(8.0f)) {
    top = r.y + std::min(2, r.h / 4);
    bottom = r.bottom() - std::min(2, r.h / 4) - 1;
  }
  b.top = static_cast<float>(top);
  b.bottom = static_cast<float>(std::max(top + 1, bottom));
  return b;
}

std::optional<AutomationBand> ArrangementAutomation::band(doc::TrackId t, const doc::ParamRef& p, bool overClips) const {
  if (overClips) {
    if (!mode_ || chosen(t) != p) return std::nullopt;
    const arrangement::EditSurface& s = geo();
    const auto rows = s.rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].id == t) return rowBand(static_cast<int32_t>(i), false);
    const auto pinned = s.bottomRows();
    for (size_t i = 0; i < pinned.size(); ++i)
      if (pinned[i].id == t) return rowBand(static_cast<int32_t>(i), true);
    return std::nullopt;
  }
  const auto lanes = geo().laneRows();
  for (size_t i = 0; i < lanes.size(); ++i)
    if (lanes[i].track == t && lanes[i].param == p) return laneBand(i);
  return std::nullopt;
}

std::optional<AutomationBand> ArrangementAutomation::bandAt(Vec2 p) const {
  const arrangement::EditSurface& s = geo();
  const IRect lv = s.viewport();
  if (lv.contains(p)) {
    const auto lanes = s.laneRows();
    if (!lanes.empty()) {
      const int32_t top0 = s.laneRect(0).y - lanes.front().y;  // the track content's top (window y)
      const auto local = static_cast<int32_t>(std::floor(p.y)) - top0;
      const auto it = std::upper_bound(lanes.begin(), lanes.end(), local,
                                       [](int32_t y, const AutomationLaneRow& r) { return y < r.y + r.h; });
      if (it != lanes.end() && local >= it->y && local < it->y + it->h - 1)
        return laneBand(static_cast<size_t>(it - lanes.begin()));
    }
    if (mode_) {
      const int32_t row = s.rowAt(p.y);
      if (row >= 0) {
        std::optional<AutomationBand> b = rowBand(row, false);
        if (b && b->rect.contains(p)) return b;
      }
    }
    return std::nullopt;
  }
  if (!mode_) return std::nullopt;
  const auto pinned = s.bottomRows();
  for (size_t i = 0; i < pinned.size(); ++i) {
    std::optional<AutomationBand> b = rowBand(static_cast<int32_t>(i), true);
    if (b && b->rect.contains(p) && intersect(b->rect, s.bottomRect()).contains(p)) return b;
  }
  return std::nullopt;
}

bool ArrangementAutomation::envelopePoints(const arrangement::EditSurface& s, size_t laneIndex, float x0, float x1,
                                           std::span<Vec2> out) const {
  if (laneIndex >= s.laneRows().size() || out.size() < 2) return false;
  const AutomationBand b = laneBand(s, laneIndex);
  const std::span<const doc::Breakpoint> pts = pointsOf(b);
  const double fallback = currentParamValue(*view_.shown(), b.param, ctx_.deviceLibrary());
  const arrangement::TimeAxis ax = s.axis(b.row);
  const size_t n = out.size();
  for (size_t i = 0; i < n; ++i) {
    const float x = x0 + (x1 - x0) * static_cast<float>(i) / static_cast<float>(n - 1);
    const double tick = std::max(0.0, ax.tick(x));
    out[i] = {x, yOfValue(b, pts.empty() ? fallback : pq::evalAutomation(pts, tick, fallback))};
  }
  return true;
}

float ArrangementAutomation::yOfValue(const AutomationBand& b, double v) const {
  const double n = displayNorm(paramDisplay(*view_.shown(), b.param), v);
  return static_cast<float>(static_cast<double>(b.bottom) - n * static_cast<double>(b.bottom - b.top));
}

std::span<const doc::Breakpoint> ArrangementAutomation::pointsOf(const AutomationBand& b) const noexcept {
  if (drag_.kind != DragKind::None && drag_.previewValid && drag_.band.param == b.param) return drag_.preview;
  return b.lane ? std::span<const doc::Breakpoint>(b.lane->points) : std::span<const doc::Breakpoint>{};
}

std::optional<Vec2> ArrangementAutomation::pointPos(const AutomationBand& b, doc::BreakpointId id) const {
  for (const doc::Breakpoint& pt : pointsOf(b))
    if (pt.id == id) return Vec2{geo().axis(b.row).x(static_cast<double>(pt.tick)), yOfValue(b, pt.value)};
  return std::nullopt;
}

// ---- selection -------------------------------------------------------------------------------------------------

void ArrangementAutomation::select(doc::TrackId t, const doc::ParamRef& p, std::vector<doc::BreakpointId> points,
                                   std::optional<TickRange> range) {
  damageSelection();
  // One selection at a time in the arrangement: the clips / time selection of T3.9 go.
  if (!view_.selection().empty()) view_.clearSelection();
  selTrack_ = t;
  selParam_ = p;
  selPoints_ = std::move(points);
  selIds_.clear();
  for (doc::BreakpointId id : selPoints_) selIds_.push_back(id.value);
  std::sort(selIds_.begin(), selIds_.end());
  selRange_ = range;
  selOverClips_ = drag_.kind != DragKind::None ? drag_.band.overClips : selOverClips_;
  view_.setTimeSelection(range && range->end > range->start ? range : std::nullopt);  // Z zooms to it
  damageSelection();
}

void ArrangementAutomation::clearSelection() {
  if (!hasSelection()) return;
  damageSelection();
  selPoints_.clear();
  selIds_.clear();
  selRange_.reset();
}

// ---- damage ----------------------------------------------------------------------------------------------------

namespace {
constexpr double kOpenTick = 1e15;  // an open end of a damaged tick range (beyond any band)
}  // namespace

void ArrangementAutomation::damageTicks(const doc::ParamRef& p, double t0, double t1, int32_t padL, int32_t padR) {
  UiTree* tr = view_.tree();
  if (!tr) return;
  const bool whole = t0 > t1;
  for (arrangement::EditSurface* s : view_.surfaces().all()) {
    if (!s->active()) continue;
    auto add = [&](const AutomationBand& b, const IRect& viewport) {
      IRect r = b.rect;
      if (!whole) {
        const arrangement::TimeAxis ax = s->axis(b.row);
        const double lo = static_cast<double>(b.rect.x) - 1.0, hi = static_cast<double>(b.rect.right()) + 1.0;
        const auto x0 = static_cast<int32_t>(std::floor(std::clamp(static_cast<double>(ax.x(t0)), lo, hi))) - padL;
        const auto x1 = static_cast<int32_t>(std::ceil(std::clamp(static_cast<double>(ax.x(t1)), lo, hi))) + padR;
        if (x1 <= x0) return;
        r = intersect(IRect{x0, b.rect.y, x1 - x0, b.rect.h}, b.rect);
      }
      r = intersect(r, viewport);
      if (!r.empty()) tr->damage().add(r.toRect());
    };
    const IRect lv = s->viewport();
    const auto lanes = s->laneRows();
    for (size_t i = 0; i < lanes.size(); ++i)
      if (lanes[i].param == p) add(laneBand(*s, i), lv);
    if (!mode_) continue;
    const auto rows = s->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (chosen(rows[i].id) == p)
        if (const auto b = rowBand(*s, static_cast<int32_t>(i), false)) add(*b, lv);
    const auto pinned = s->bottomRows();
    for (size_t i = 0; i < pinned.size(); ++i)
      if (chosen(pinned[i].id) == p)
        if (const auto b = rowBand(*s, static_cast<int32_t>(i), true)) add(*b, s->bottomRect());
  }
}

void ArrangementAutomation::damageSelection() {
  if (!hasSelection()) return;
  damageTicks(selParam_, 1.0, 0.0, 0, 0);
}

void ArrangementAutomation::damageLanes(std::span<const doc::LaneId> lanes) {
  for (doc::LaneId id : lanes)
    for (const Model::LaneEntry& e : view_.model().laneIndex)
      if (e.lane && e.lane->id == id) damageTicks(e.param, 1.0, 0.0, 0, 0);
}

void ArrangementAutomation::damageAll() {
  for (arrangement::EditSurface* s : view_.surfaces().all())
    if (s == &view_.surfaces().own() || s->active()) s->damageAll();
}

// The columns a drag frame changes: from the unmoved neighbour left of the leftmost moved point to the one right of
// the rightmost (the lane's edges when there is none: the envelope holds the end values out to them), plus the
// handles and the value readout. Damaged as ticks: every band showing the parameter, on every surface, on its axis.
void ArrangementAutomation::damageDrag() {
  if (drag_.kind == DragKind::None) return;
  const UiScale s = view_.tree() ? view_.tree()->uiScale() : UiScale{};
  double t0 = -kOpenTick, t1 = kOpenTick;
  int32_t padL = 0, padR = 0;
  const std::vector<doc::Breakpoint>& o = drag_.orig;
  if (drag_.kind == DragKind::Points && !o.empty()) {
    size_t lo = o.size(), hi = 0;
    for (size_t i = 0; i < o.size(); ++i)
      if (containsId(drag_.moving, o[i].id.value)) {
        lo = std::min(lo, i);
        hi = std::max(hi, i);
      }
    if (lo < o.size()) {
      if (lo > 0) t0 = static_cast<double>(o[lo - 1].tick);
      if (hi + 1 < o.size()) t1 = static_cast<double>(o[hi + 1].tick);
    }
    padL = s.px(au::kPointGrab) + 2;
    padR = s.px(au::kPointGrab) + s.px(96.0f);  // the readout sits right of the point
  } else if (drag_.kind == DragKind::Draw) {
    // The stroke's range (its ends hold the old envelope outside: nothing else changes).
    if (!drag_.stroke.empty() && drag_.previewValid) {
      const TickRange r = strokeRange();
      t0 = static_cast<double>(r.start);
      t1 = static_cast<double>(r.end);
    }
    padL = padR = s.px(au::kPointRadius) + 2;
  } else if (drag_.kind == DragKind::Curve) {
    for (size_t i = 0; i + 1 < o.size(); ++i)
      if (o[i].id == drag_.segment) {
        t0 = static_cast<double>(o[i].tick);
        t1 = static_cast<double>(o[i + 1].tick);
        padL = padR = 2;
      }
  }
  if (drag_.damaged)
    damageTicks(drag_.band.param, drag_.damageT0, drag_.damageT1, drag_.damagePadL, drag_.damagePadR);
  damageTicks(drag_.band.param, t0, t1, padL, padR);
  drag_.damageT0 = t0;
  drag_.damageT1 = t1;
  drag_.damagePadL = padL;
  drag_.damagePadR = padR;
  drag_.damaged = true;
}

// ---- input -----------------------------------------------------------------------------------------------------

bool ArrangementAutomation::dragging() const noexcept { return drag_.kind != DragKind::None; }

void ArrangementAutomation::cancelDrag() {
  if (drag_.kind == DragKind::None) return;
  const bool created = drag_.created;
  drag_.previewValid = false;
  damageDrag();
  drag_ = {};
  readoutText_.clear();
  if (created) clearSelection();
}

void ArrangementAutomation::abortDrag() {
  const bool range = drag_.kind == DragKind::Range;
  cancelDrag();
  if (range) clearSelection();
}

std::optional<AutomationBand> ArrangementAutomation::pressBand(Vec2 p) const {
  std::optional<AutomationBand> b = bandAt(p);
  if (!b) return std::nullopt;
  if (b->overClips && !b->pinned) {
    // Over the clips the title strips stay the clips' (move, Alt-copy, select): T3.9's editor takes them.
    const arrangement::EditSurface& s = geo();
    const int32_t row = s.rowAt(p.y);
    const ArrangementRow& ar = s.rows()[static_cast<size_t>(row)];
    if (!ar.group && !ar.track->clips.empty()) {
      const IRect lane = s.rowLaneRect(row);
      if (p.y < static_cast<float>(lane.y + 1 + s.clipTitleHeight(row))) {
        const ClipIndex& ix = view_.model().clips(*ar.track);
        const auto t = static_cast<Ticks>(std::floor(s.axis(row).tick(p.x)));
        const auto [a, z] = ix.visible(t, t + 1);
        if (a < z) return std::nullopt;
      }
    }
  }
  return b;
}

int32_t ArrangementAutomation::pointAt(const AutomationBand& b, std::span<const doc::Breakpoint> pts, Vec2 p) const {
  const UiScale s = view_.tree() ? view_.tree()->uiScale() : UiScale{};
  int32_t hit = -1;
  const float grab = static_cast<float>(s.px(au::kPointGrab));
  float best = grab * grab;
  const arrangement::TimeAxis ax = geo().axis(b.row);
  const auto t0 = static_cast<Ticks>(std::floor(ax.tick(p.x - grab)));
  const auto t1 = static_cast<Ticks>(std::ceil(ax.tick(p.x + grab)));
  auto it = std::lower_bound(pts.begin(), pts.end(), t0, [](const doc::Breakpoint& bp, Ticks t) { return bp.tick < t; });
  for (; it != pts.end() && it->tick <= t1; ++it) {
    const float dx = ax.x(static_cast<double>(it->tick)) - p.x;
    const float dy = yOfValue(b, it->value) - p.y;
    if (dx * dx + dy * dy <= best) {
      best = dx * dx + dy * dy;
      hit = static_cast<int32_t>(it - pts.begin());
    }
  }
  return hit;
}

bool ArrangementAutomation::segmentAt(std::span<const doc::Breakpoint> pts, double t) noexcept {
  if (pts.size() < 2) return false;
  auto it = std::upper_bound(pts.begin(), pts.end(), t, [](double x, const doc::Breakpoint& bp) { return x < static_cast<double>(bp.tick); });
  return it != pts.begin() && it != pts.end() && it->tick > (it - 1)->tick;
}

bool ArrangementAutomation::onLine(const AutomationBand& b, std::span<const doc::Breakpoint> pts, Vec2 p) const {
  const UiScale s = view_.tree() ? view_.tree()->uiScale() : UiScale{};
  const double tick = std::max(0.0, geo().axis(b.row).tick(p.x));
  const double fallback = currentParamValue(*view_.shown(), b.param, ctx_.deviceLibrary());
  const double lineValue = pts.empty() ? fallback : pq::evalAutomation(pts, tick, fallback);
  return std::fabs(yOfValue(b, lineValue) - p.y) <= static_cast<float>(s.px(au::kLineGrab));
}

std::optional<Cursor> ArrangementAutomation::cursorAt(Vec2 p, Mods mods) const {
  switch (drag_.kind) {
    case DragKind::Points: return Cursor::Move;
    case DragKind::Curve: return Cursor::ResizeNS;
    case DragKind::Range: return Cursor::Arrow;
    case DragKind::Draw: return Cursor::Crosshair;
    case DragKind::None: break;
  }
  const std::optional<AutomationBand> b = pressBand(p);
  if (!b) return std::nullopt;
  if (ctx_.drawMode()) return Cursor::Crosshair;  // BR.AE: a press draws (no breakpoint hit zones)
  const std::span<const doc::Breakpoint> pts = b->lane ? std::span<const doc::Breakpoint>(b->lane->points) : std::span<const doc::Breakpoint>{};
  // The same order as press(): Alt bends a segment (or does nothing), a breakpoint moves, the line adds one.
  if ((mods & mod::kAlt) && pts.size() >= 2) return segmentAt(pts, std::max(0.0, geo().axis(b->row).tick(p.x))) ? Cursor::ResizeNS : Cursor::Arrow;
  if (pointAt(*b, pts, p) >= 0) return Cursor::Move;
  if (!(mods & (mod::kCtrl | mod::kShift)) && onLine(*b, pts, p)) return Cursor::Pointer;
  return Cursor::Arrow;
}

void ArrangementAutomation::setHover(doc::TrackId track, const doc::ParamRef& param, bool overClips, doc::BreakpointId point, Ticks tick) {
  if (hover_.point == point && hover_.track == track && hover_.param == param && hover_.overClips == overClips) return;
  // The enlarged handle's columns (old and new) in the bands showing the parameter.
  const UiScale s = view_.tree() ? view_.tree()->uiScale() : UiScale{};
  const int32_t reach = s.px(au::kPointRadius + 4.0f) + 2;
  auto damage = [&](const Hover& h) {
    if (!h.valid()) return;
    damageTicks(h.param, static_cast<double>(h.tick), static_cast<double>(h.tick), reach + 1, reach + 1);
  };
  damage(hover_);
  hover_ = {track, param, overClips, point, tick};
  damage(hover_);
}

bool ArrangementAutomation::hoverAt(Vec2 p, Mods mods) {
  if (drag_.kind != DragKind::None) return true;
  const std::optional<AutomationBand> b = pressBand(p);
  if (!b) {
    clearHover();
    return false;
  }
  const std::span<const doc::Breakpoint> pts = b->lane ? std::span<const doc::Breakpoint>(b->lane->points) : std::span<const doc::Breakpoint>{};
  // Alt: a press bends the segment instead; draw mode (BR.AE): a press draws, no breakpoint is grabbed.
  const int32_t hit = (mods & mod::kAlt) || ctx_.drawMode() ? -1 : pointAt(*b, pts, p);
  if (hit < 0) clearHover();
  else setHover(b->track, b->param, b->overClips, pts[static_cast<size_t>(hit)].id, pts[static_cast<size_t>(hit)].tick);
  return true;
}

void ArrangementAutomation::clearHover() { setHover({}, {}, false, {}, 0); }

bool ArrangementAutomation::pointer(const PointerEvent& e) {
  switch (e.type) {
    case PointerType::Down: {
      if (e.button != PointerButton::Left && e.button != PointerButton::Right) return false;
      const std::optional<AutomationBand> b = pressBand(e.pos);
      if (!b) return false;
      clearHover();  // the gesture shows its own preview
      press(e, *b);
      return true;
    }
    case PointerType::Move:
      if (drag_.kind == DragKind::None) return false;
      dragTo(e);
      return true;
    case PointerType::Up:
      if (drag_.kind == DragKind::None) return false;
      if (e.button == PointerButton::Left) release();
      return true;
    default: return false;
  }
}

doc::TrackId ArrangementAutomation::frozenLane(const AutomationBand& b) const {
  if (!doc::isDeviceParamKind(b.param.kind)) return {};
  const doc::Project& p = *view_.shown();
  const doc::Track* home = b.owner.valid() ? doc::findTrackPtr(p, b.owner) : doc::laneHome(p, b.param);  // (its lane is there)
  return home != nullptr && home->frozen ? home->id : doc::TrackId{};
}

void ArrangementAutomation::press(const PointerEvent& e, const AutomationBand& b) {
  if (drag_.kind != DragKind::None) cancelDrag();
  // FZ.3: a frozen track's device lane is not offered for edits (doc::apply refuses them anyway).
  if (const doc::TrackId frozen = frozenLane(b); frozen.valid()) {
    ctx_.refuseFrozen(frozen);
    return;
  }
  if (UiTree* t = view_.tree()) t->setFocus(&geo().widget());
  drag_ = {};
  drag_.surface = &view_.surfaces().current();  // TX.lane-edit: the gesture stays on this surface
  const std::span<const doc::Breakpoint> pts = b.lane ? std::span<const doc::Breakpoint>(b.lane->points) : std::span<const doc::Breakpoint>{};
  const bool ctrl = (e.mods & mod::kCtrl) != 0, shift = (e.mods & mod::kShift) != 0, alt = (e.mods & mod::kAlt) != 0;
  const bool sameLane = selParam_ == b.param && selTrack_ == b.track;

  // The breakpoint under the pointer (the nearest within the grab radius; later points win ties: drawn on top).
  const int32_t hit = pointAt(b, pts, e.pos);

  if (e.button == PointerButton::Right) {
    if (hit >= 0 && !(sameLane && containsId(selIds_, pts[static_cast<size_t>(hit)].id.value)))
      select(b.track, b.param, {pts[static_cast<size_t>(hit)].id});
    (void)openMenu(e.pos, b);
    return;
  }

  drag_.band = b;
  drag_.press = e.pos;
  drag_.pressTick = geo().axis(b.row).tick(e.pos.x);
  // BR.AE: draw mode (B, as in the piano roll): every left press draws; the stroke replaces the swept range on release.
  if (ctx_.drawMode()) {
    clearSelection();
    drag_.kind = DragKind::Draw;
    drag_.orig.assign(pts.begin(), pts.end());
    drawTo(e.pos, shift);
    updatePreview();
    damageDrag();
    return;
  }
  const double tick = std::max(0.0, geo().axis(b.row).tick(e.pos.x));
  const double fallback = currentParamValue(*view_.shown(), b.param, ctx_.deviceLibrary());

  // Alt+drag on a segment: its curvature.
  if (alt && pts.size() >= 2) {
    auto it = std::upper_bound(pts.begin(), pts.end(), tick, [](double t, const doc::Breakpoint& bp) { return t < static_cast<double>(bp.tick); });
    if (it != pts.begin() && it != pts.end()) {
      const doc::Breakpoint& a = *(it - 1);
      const doc::Breakpoint& z = *it;
      if (z.tick > a.tick) {
        drag_.kind = DragKind::Curve;
        drag_.orig.assign(pts.begin(), pts.end());
        drag_.segment = a.id;
        drag_.curve0 = drag_.curve = a.curve;
        const ParamDisplay d = paramDisplay(*view_.shown(), b.param);
        // Up bulges the segment upwards: a rising segment then starts fast (curve < 0), a falling one slow (> 0).
        drag_.curveSign = displayNorm(d, z.value) > displayNorm(d, a.value) ? -1.0 : 1.0;
        return;
      }
    }
    drag_ = {};
    return;
  }

  // Points: [start, end) of the moved set's clamps (they cannot pass their unmoved neighbours, nor go below 0).
  auto beginPoints = [&](const doc::Breakpoint& pressed) {
    drag_.kind = DragKind::Points;
    drag_.pressed = pressed;
    drag_.moving = selIds_;
    const std::vector<doc::Breakpoint>& o = drag_.orig;
    Ticks minDt = std::numeric_limits<Ticks>::min() / 4, maxDt = std::numeric_limits<Ticks>::max() / 4;
    for (size_t i = 0; i < o.size(); ++i) {
      if (!containsId(drag_.moving, o[i].id.value)) continue;
      minDt = std::max(minDt, -o[i].tick);
      size_t j = i;
      while (j > 0 && containsId(drag_.moving, o[j - 1].id.value)) --j;
      if (j > 0) minDt = std::max(minDt, o[j - 1].tick - o[i].tick);
      size_t k = i;
      while (k + 1 < o.size() && containsId(drag_.moving, o[k + 1].id.value)) ++k;
      if (k + 1 < o.size()) maxDt = std::min(maxDt, o[k + 1].tick - o[i].tick);
    }
    drag_.minDt = std::min<Ticks>(0, minDt);
    drag_.maxDt = std::max<Ticks>(0, maxDt);
  };

  if (hit >= 0) {
    const doc::Breakpoint& pt = pts[static_cast<size_t>(hit)];
    if (e.clickCount >= 2 && !ctrl && !shift) {  // double-click deletes it
      drag_ = {};
      const doc::BreakpointId id = pt.id;
      const AutomationBand band = b;
      if (editLane(band, "Delete Breakpoint", [&](const doc::Project& p, doc::TrackId owner, doc::LaneId lane) {
            return doc::ops::deleteBreakpoints(p, owner, lane, std::span<const doc::BreakpointId>(&id, 1));
          }))
        clearSelection();
      return;
    }
    const bool was = sameLane && containsId(selIds_, pt.id.value);
    if (ctrl || shift) {
      std::vector<doc::BreakpointId> ids = sameLane ? selPoints_ : std::vector<doc::BreakpointId>{};
      if (was) std::erase(ids, pt.id);
      else ids.push_back(pt.id);
      select(b.track, b.param, std::move(ids), sameLane ? selRange_ : std::nullopt);
      if (was) {
        drag_ = {};
        return;  // toggled off: no drag
      }
    } else if (!was) {
      select(b.track, b.param, {pt.id});
    }
    drag_.orig.assign(pts.begin(), pts.end());
    beginPoints(pt);
    return;
  }

  // On the line: a new breakpoint there (snapped in time, on the envelope's value), dragged on from here.
  if (!ctrl && !shift && onLine(b, pts, e.pos)) {
    const Ticks at = std::max<Ticks>(0, grid().snap(static_cast<Ticks>(std::llround(tick))));
    const double v = pts.empty() ? fallback : pq::evalAutomation(pts, static_cast<double>(at), fallback);
    const doc::Breakpoint np{at, static_cast<float>(v), 0.0f, kPendingPoint};
    drag_.orig.assign(pts.begin(), pts.end());
    drag_.orig.insert(std::upper_bound(drag_.orig.begin(), drag_.orig.end(), np, pointLess), np);
    drag_.created = true;
    select(b.track, b.param, {kPendingPoint});
    beginPoints(np);
    updatePreview();
    damageDrag();
    return;
  }

  // Elsewhere: a time selection in this band (it selects the breakpoints inside it).
  const Ticks at = std::max<Ticks>(0, grid().snap(static_cast<Ticks>(std::llround(tick))));
  drag_.kind = DragKind::Range;
  drag_.anchor = at;
  select(b.track, b.param, {}, TickRange{at, at});
  selOverClips_ = b.overClips;
  // BR.ui (user 2026-11-13: "just clicking on a spot should generally make it be where the playhead spawns"): as a press
  // on a lane's empty space (Editor::press, SPEC §15 2026-11-08), a press here moves where play starts — on every
  // surface (the arrangement's automation lanes, the band lanes' automation sub-lanes), stopped or playing.
  ctx_.placeStart(at);
}

uint8_t ArrangementAutomation::dragScrolls() const noexcept {
  if (!drag_.moved) return 0;
  switch (drag_.kind) {
    case DragKind::Points:
    case DragKind::Range:
    case DragKind::Draw: return kDragX;
    case DragKind::Curve: return kDragFollows;
    case DragKind::None: break;
  }
  return 0;
}

void ArrangementAutomation::anchorDrag() {
  AutomationBand& b = drag_.band;
  if (const std::optional<AutomationBand> now = band(b.track, b.param, b.overClips)) {
    const float h0 = b.bottom - b.top, h1 = now->bottom - now->top;
    if (now->top != b.top || h0 != h1) drag_.press.y = now->top + (drag_.press.y - b.top) * (h0 > 0.0f ? h1 / h0 : 1.0f);
    b.rect = now->rect;
    b.top = now->top;
    b.bottom = now->bottom;
    b.row = now->row;
  }
  if (const float x = geo().axis(b.row).x(drag_.pressTick); std::fabs(x - drag_.press.x) > 0.01f) drag_.press.x = x;
}

void ArrangementAutomation::dragTo(const PointerEvent& e) {
  if (drag_.kind == DragKind::Draw) {  // BR.AE: every move draws (no slop: the stroke starts at the press)
    drag_.moved = true;
    anchorDrag();
    drawTo(e.pos, (e.mods & mod::kShift) != 0);
    drag_.previewDue = true;  // AQ.21: the paint's: a long stroke's fit takes ms, and it ran twice per move
    damageDrag();
    return;
  }
  const float scale = view_.tree() ? view_.tree()->scale() : 1.0f;
  if (!drag_.moved && !drag::beyondSlop(e.pos, drag_.press, scale))  // shared click slop (M17)
    return;
  const bool first = !drag_.moved;
  drag_.moved = true;
  anchorDrag();
  const AutomationBand& b = drag_.band;
  switch (drag_.kind) {
    case DragKind::Points: {
      const arrangement::TimeAxis ax = geo().axis(b.row);
      const auto raw = static_cast<Ticks>(std::llround(ax.tick(e.pos.x) - ax.tick(drag_.press.x)));
      const Grid g = grid();
      const Ticks dt = std::clamp(g.snapping() && !mod::snapFree(e.mods, e.pos.x - drag_.press.x, scale) ? g.snapDelta(drag_.pressed.tick, raw) : raw, drag_.minDt,
                                  drag_.maxDt);  // SW.7: Shift off the grid
      // The value moves in the lane's display scale (Live drags volume in fader positions).
      const ParamDisplay d = paramDisplay(*view_.shown(), b.param);
      const double span = std::max(1.0, static_cast<double>(b.bottom - b.top));
      const double n = displayNorm(d, drag_.pressed.value) + static_cast<double>(drag_.press.y - e.pos.y) / span;
      const double dv = displayValue(d, n) - static_cast<double>(drag_.pressed.value);
      if (!first && dt == drag_.dt && dv == drag_.dv) return;
      drag_.dt = dt;
      drag_.dv = dv;
      break;
    }
    case DragKind::Curve: {
      const double c = static_cast<double>(drag_.curve0) +
                       drag_.curveSign * static_cast<double>(drag_.press.y - e.pos.y) / static_cast<double>(au::kCurveDragPx * scale);
      const auto curve = static_cast<float>(std::clamp(c, -1.0, 1.0));
      if (!first && curve == drag_.curve) return;
      drag_.curve = curve;
      break;
    }
    case DragKind::Range: {
      const Ticks t = std::max<Ticks>(0, grid().snap(static_cast<Ticks>(std::llround(std::max(0.0, geo().axis(b.row).tick(e.pos.x))))));
      const TickRange r{std::min(drag_.anchor, t), std::max(drag_.anchor, t)};
      std::vector<doc::BreakpointId> ids;
      if (b.lane)
        for (const doc::Breakpoint& pt : b.lane->points)
          if (pt.tick >= r.start && pt.tick <= r.end && r.end > r.start) ids.push_back(pt.id);
      select(b.track, b.param, std::move(ids), r);
      return;
    }
    case DragKind::Draw:
    case DragKind::None: return;
  }
  updatePreview();
  damageDrag();
}

void ArrangementAutomation::updatePreview() {
  drag_.previewDue = false;
  drag_.preview = drag_.orig;
  const doc::ParamRange range = editRange(*view_.shown(), drag_.band.param);
  readoutText_.clear();
  if (drag_.kind == DragKind::Points) {
    for (doc::Breakpoint& p : drag_.preview) {
      if (!containsId(drag_.moving, p.id.value)) continue;
      p.tick += drag_.dt;
      p.value = static_cast<float>(std::clamp(static_cast<double>(p.value) + drag_.dv, range.min, range.max));
      if (p.id == drag_.pressed.id) readoutText_ = formatParamValue(*view_.shown(), drag_.band.param, p.value, ctx_.deviceLibrary());
    }
    // The moves are clamped between unmoved neighbours and shift together, so the order holds except for ties on a
    // neighbour's tick (ordered by id): one insertion pass, O(n) on sorted input (no n log n sort per frame).
    auto& pv = drag_.preview;
    for (size_t i = 1; i < pv.size(); ++i)
      for (size_t j = i; j > 0 && pointLess(pv[j], pv[j - 1]); --j) std::swap(pv[j], pv[j - 1]);
  } else if (drag_.kind == DragKind::Curve) {
    for (doc::Breakpoint& p : drag_.preview)
      if (p.id == drag_.segment) p.curve = drag_.curve;
  } else if (drag_.kind == DragKind::Draw) {
    // The envelope before the stroke, its value at the stroke's ends (kept outside: a jump there), the stroke, after.
    const std::vector<doc::Breakpoint> drawn = strokePoints();
    const std::vector<doc::Breakpoint>& o = drag_.orig;
    std::vector<doc::Breakpoint>& pv = drag_.preview;
    pv.clear();
    if (!drawn.empty()) {
      const Ticks a = drawn.front().tick, z = drawn.back().tick;
      const double fallback = currentParamValue(*view_.shown(), drag_.band.param, ctx_.deviceLibrary());
      for (const doc::Breakpoint& p : o)
        if (p.tick < a) pv.push_back(p);
      if (!o.empty()) pv.push_back({a, static_cast<float>(pq::evalAutomation(std::span<const doc::Breakpoint>(o), static_cast<double>(a), fallback)), 0.0f, {}});
      pv.insert(pv.end(), drawn.begin(), drawn.end());
      if (!o.empty()) pv.push_back({z, static_cast<float>(pq::evalAutomation(std::span<const doc::Breakpoint>(o), static_cast<double>(z), fallback)), 0.0f, {}});
      for (const doc::Breakpoint& p : o)
        if (p.tick > z) pv.push_back(p);
    } else {
      pv = o;
    }
  }
  drag_.previewValid = true;
}

// BR.AE: a pointer sample of the stroke. Moving back in time trims the samples after the pointer (the stroke never
// folds over itself); a sample on the last one's tick replaces its value.
void ArrangementAutomation::drawTo(Vec2 pos, bool steps) {
  const AutomationBand& b = drag_.band;
  const auto tick = std::max<Ticks>(0, static_cast<Ticks>(std::llround(geo().axis(b.row).tick(pos.x))));
  const double span = std::max(1.0, static_cast<double>(b.bottom - b.top));
  const auto norm = static_cast<float>(std::clamp((static_cast<double>(b.bottom) - static_cast<double>(pos.y)) / span, 0.0, 1.0));
  std::vector<doc::Breakpoint>& st = drag_.stroke;
  while (!st.empty() && st.back().tick > tick) st.pop_back();
  if (!st.empty() && st.back().tick == tick) st.back().value = norm;
  else st.push_back({tick, norm, 0.0f, {}});
  drag_.steps = steps;
}

// BR.AE: the stroke in parameter units. BR.AI: with the grid snapping, one flat step per grid cell the stroke crossed,
// at the last value drawn in it (a cell jumped over keeps the previous one); with it off, freehand: the fewest points
// whose curved segments (each its own Breakpoint::curve) stay within max(0.3 %, 0.75 px) of the stroke on the lane's
// display position (doc::ops::fitAutomation). Shift swaps the two (freehand while snapping; steps of a beat, or of
// the grid's cells, without). A click (one tick): one grid cell (a beat without a grid) at its value.
bool ArrangementAutomation::strokeSteps() const {
  return drag_.stroke.back().tick == drag_.stroke.front().tick || grid().snapping() != drag_.steps;
}

TickRange ArrangementAutomation::strokeCell(Ticks t) const {
  const Grid g = grid();
  return g.enabled() ? g.cellAt(t) : TickRange{t, t + kPpq};
}

TickRange ArrangementAutomation::strokeRange() const {
  const Ticks a = drag_.stroke.front().tick, z = drag_.stroke.back().tick;
  return strokeSteps() ? TickRange{strokeCell(a).start, strokeCell(z).end} : TickRange{a, z};
}

std::vector<doc::Breakpoint> ArrangementAutomation::strokePoints() {
  std::vector<doc::Breakpoint> out;
  const std::vector<doc::Breakpoint>& st = drag_.stroke;
  if (st.empty()) return out;
  ++stats_.strokeFits;
  const ParamDisplay d = paramDisplay(*view_.shown(), drag_.band.param);
  const doc::ParamRange range = editRange(*view_.shown(), drag_.band.param);
  auto value = [&](double norm) { return static_cast<float>(std::clamp(displayValue(d, norm), range.min, range.max)); };
  if (strokeSteps()) {
    TickRange c = strokeCell(st.front().tick);
    size_t i = 0;
    double v = st.front().value;
    constexpr int kMaxCells = 4096;
    for (int n = 0; n < kMaxCells && c.end > c.start; ++n) {
      while (i < st.size() && st[i].tick < c.end) v = st[i++].value;
      out.push_back({c.start, value(v), 0.0f, {}});
      out.push_back({c.end, value(v), 0.0f, {}});
      if (c.end > st.back().tick) break;
      c = strokeCell(c.end);
    }
    return out;
  }
  std::vector<doc::Breakpoint> vals(st.begin(), st.end());
  for (doc::Breakpoint& p : vals) p.value = value(p.value);
  const double span = std::max(1.0, static_cast<double>(drag_.band.bottom - drag_.band.top));
  return doc::ops::fitAutomation(vals, std::max(0.003, 0.75 / span), [&](double v) { return displayNorm(d, v); });
}

void ArrangementAutomation::release() {
  // The preview goes: repaint its columns (a dispatched edit repaints its lanes too).
  drag_.previewValid = false;
  damageDrag();
  Drag d = std::move(drag_);
  drag_ = {};
  readoutText_.clear();
  const AutomationBand& b = d.band;
  switch (d.kind) {
    case DragKind::Points: {
      if (d.created) {
        const doc::ParamRange range = editRange(*view_.shown(), b.param);
        const Ticks at = d.pressed.tick + d.dt;
        const double v = std::clamp(static_cast<double>(d.pressed.value) + d.dv, range.min, range.max);
        doc::ops::Edit made;
        const bool ok = editLane(b, "Add Breakpoint", [&](const doc::Project& p, doc::TrackId owner, doc::LaneId lane) {
          auto e = doc::ops::addBreakpoint(p, ctx_.store().ids(), owner, lane, at, v);
          if (e) made = *e;
          return e;
        });
        if (ok) select(b.track, b.param, made.points);
        else clearSelection();
        return;
      }
      if (!d.moved || (d.dt == 0 && d.dv == 0.0)) return;  // a click: selection only
      std::vector<doc::BreakpointId> ids;
      for (uint32_t raw : d.moving) ids.push_back(doc::BreakpointId{raw});
      (void)editLane(b, ids.size() == 1 ? "Move Breakpoint" : "Move Breakpoints",
                     [&](const doc::Project& p, doc::TrackId owner, doc::LaneId lane) {
                       return doc::ops::moveBreakpoints(p, owner, lane, ids, d.dt, d.dv);
                     });
      return;
    }
    case DragKind::Curve:
      if (d.curve != d.curve0)
        (void)editLane(b, "Curve Segment", [&](const doc::Project& p, doc::TrackId owner, doc::LaneId lane) {
          return doc::ops::setSegmentCurve(p, owner, lane, d.segment, d.curve);
        });
      return;
    case DragKind::Range:
      if (selRange_ && selRange_->end <= selRange_->start && selPoints_.empty()) {  // a click
        clearSelection();
        // BR23.A: over the clips it leaves the insert marker there, as a click on the lane out of automation mode does:
        // Ctrl+E cuts the clip at the click, Ctrl+V pastes there.
        if (d.band.overClips) {
          ArrangementView::Selection s;
          s.tracks = {d.band.track};
          s.time = TickRange{d.anchor, d.anchor};
          view_.setSelection(std::move(s), false);
        }
      } else if (selRange_ && selRange_->end > selRange_->start) {
        ctx_.startAtRange(*selRange_);  // (the press put the marker at the anchor)
      }
      return;
    case DragKind::Draw: {
      const AutomationBand band = d.band;
      drag_ = std::move(d);  // (strokePoints reads the stroke from drag_)
      const std::vector<doc::Breakpoint> drawn = strokePoints();
      drag_ = {};
      if (drawn.size() >= 2)
        (void)editLane(band, "Draw Automation", [&](const doc::Project& p, doc::TrackId owner, doc::LaneId lane) {
          return doc::ops::drawAutomation(p, ctx_.store().ids(), owner, lane, drawn);
        });
      return;
    }
    case DragKind::None: return;
  }
}

// ---- edits -----------------------------------------------------------------------------------------------------

bool ArrangementAutomation::commit(const doc::ops::EditResult& e, const AutomationBand&, std::string_view what) {
  if (!e) {
    ctx_.setStatus(std::string(what) + ": " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  if (Status st = ctx_.store().dispatch(e->command); !st) {
    ctx_.setStatus(std::string(what) + ": " + st.error().message);
    return false;
  }
  return true;
}

template <class Make>
bool ArrangementAutomation::editLane(const AutomationBand& b, std::string_view what, Make&& make) {
  const doc::Snapshot snap = ctx_.doc();
  if (b.lane) return commit(make(*snap, b.owner, b.lane->id), b, what);
  // No lane yet: create it on the band's track, then the edit on that scratch snapshot; one Batch = one undo step.
  auto lane = std::make_shared<doc::AutomationLane>();
  lane->id = ctx_.store().ids().lane();
  lane->param = b.param;
  lane->paramName = doc::deviceParamNameOf(*snap, ctx_.deviceLibrary(), b.param);  // T4.18: a device param's name
  const doc::Command add = doc::AddAutomationLane{b.track, lane};
  doc::ChangeSet scratch;
  Result<doc::Snapshot> s1 = doc::apply(snap, add, scratch);
  if (!s1) {
    ctx_.setStatus(std::string(what) + ": " + s1.error().message);
    return false;
  }
  const doc::ops::EditResult e = make(**s1, b.track, lane->id);
  if (!e) {
    ctx_.setStatus(std::string(what) + ": " + e.error().message);
    return false;
  }
  doc::Batch batch;
  batch.label = std::string(what);
  batch.commands.push_back(add);
  for (const doc::Command& c : e->batch().commands) batch.commands.push_back(c);
  if (Status st = ctx_.store().dispatch(batch); !st) {
    ctx_.setStatus(std::string(what) + ": " + st.error().message);
    return false;
  }
  return true;
}

bool ArrangementAutomation::deleteSelected() {
  if (selPoints_.empty()) return false;
  const LaneLookup l = view_.model().lane(selParam_);
  if (!l.lane) return false;
  const std::vector<doc::BreakpointId> ids = selPoints_;
  AutomationBand b;
  b.track = selTrack_;
  b.param = selParam_;
  b.owner = l.owner;
  b.lane = l.lane;
  if (!editLane(b, ids.size() == 1 ? "Delete Breakpoint" : "Delete Breakpoints",
                [&](const doc::Project& p, doc::TrackId owner, doc::LaneId lane) { return doc::ops::deleteBreakpoints(p, owner, lane, ids); }))
    return false;
  selPoints_.clear();
  selIds_.clear();
  damageSelection();
  return true;
}

bool ArrangementAutomation::nudgeSelected(int32_t cells, double steps) {
  if (selPoints_.empty() || (cells == 0 && steps == 0.0)) return false;
  const LaneLookup l = view_.model().lane(selParam_);
  if (!l.lane) return false;
  Ticks first = std::numeric_limits<Ticks>::max();
  double v0 = 0.0;
  for (const doc::Breakpoint& pt : l.lane->points)
    if (std::binary_search(selIds_.begin(), selIds_.end(), pt.id.value) && pt.tick < first) {
      first = pt.tick;
      v0 = pt.value;
    }
  if (first == std::numeric_limits<Ticks>::max()) return false;
  Ticks dt = 0;
  if (cells != 0) {
    const Grid g(ctx_.grid(), view_.shown()->timeline->sigMap, geo().gridPxPerTick());
    dt = std::max<Ticks>(0, drag::stepByCells(g, first, cells)) - first;
  }
  double dv = 0.0;
  if (steps != 0.0) {  // a step of the display range, measured at the earliest point (as a drag measures at its press)
    const auto disp = paramDisplay(*view_.shown(), selParam_);
    dv = displayValue(disp, std::clamp(displayNorm(disp, v0) + 0.01 * steps, 0.0, 1.0)) - v0;
  }
  if (dt == 0 && dv == 0.0) return false;
  AutomationBand b;
  b.track = selTrack_;
  b.param = selParam_;
  b.owner = l.owner;
  b.lane = l.lane;
  const std::vector<doc::BreakpointId> ids = selPoints_;
  return editLane(b, ids.size() == 1 ? "Move Breakpoint" : "Move Breakpoints",
                  [&](const doc::Project& p, doc::TrackId owner, doc::LaneId lane) {
                    return doc::ops::moveBreakpoints(p, owner, lane, ids, dt, dv);
                  });
}

bool ArrangementAutomation::insertShape(doc::ops::ShapeKind kind) {
  if (!selRange_ || selRange_->end <= selRange_->start) {
    ctx_.setStatus("Insert Shape: make a time selection in an automation lane first");
    return false;
  }
  const LaneLookup l = view_.model().lane(selParam_);
  AutomationBand b;
  b.track = selTrack_;
  b.param = selParam_;
  b.owner = l.owner;
  b.lane = l.lane;
  const ParamDisplay d = paramDisplay(*view_.shown(), selParam_);
  doc::ops::ShapeParams sp;
  sp.kind = kind;
  sp.low = displayValue(d, 0.0);
  sp.high = displayValue(d, 1.0);
  const Ticks len = selRange_->end - selRange_->start;
  sp.cycles = static_cast<int32_t>(std::clamp<Ticks>((len + kTicksPerWhole / 2) / kTicksPerWhole, 1, 256));
  const TickRange range = *selRange_;
  doc::ops::Edit made;
  if (!editLane(b, "Insert Shape", [&](const doc::Project& p, doc::TrackId owner, doc::LaneId lane) {
        auto e = doc::ops::insertShape(p, ctx_.store().ids(), owner, lane, range.start, range.end, sp);
        if (e) made = *e;
        return e;
      }))
    return false;
  select(b.track, b.param, made.points, range);
  return true;
}

void ArrangementAutomation::reenable() { ctx_.reenableAutomation(); }

void ArrangementAutomation::documentReset() {
  tracks_.clear();
  drag_ = {};
  readoutText_.clear();
  selPoints_.clear();
  selIds_.clear();
  selRange_.reset();
}

// AQ.21 (audit views-timeline-10, -11): this ran before the rows were renewed. A selected point an undo took away was looked
// up in the old lane and stayed selected (Delete and the arrows were then refused for all of them), and any change from
// elsewhere — a mapped knob, a plugin's own window, a take coming in — ended a drag, whose release did nothing.
void ArrangementAutomation::afterDocumentChange() {
  if (drag_.kind == DragKind::Points || drag_.kind == DragKind::Curve) {
    // (lane nodes are shared between snapshots: the same node is the same envelope)
    const std::optional<AutomationBand> b = band(drag_.band.track, drag_.band.param, drag_.band.overClips);
    if (b && b->lane == drag_.band.lane) {
      drag_.band = *b;
    } else {  // the lane changed under the drag
      drag_ = {};
      readoutText_.clear();
    }
  } else if (drag_.kind == DragKind::Range) {  // AU.2: it selects the points of the lane as it is now
    const LaneLookup l = view_.model().lane(drag_.band.param);
    drag_.band.lane = l.lane;
    drag_.band.owner = l.owner;
  }
  // Drop selected points that are gone (undo, delete).
  if (!selPoints_.empty()) {
    const LaneLookup l = view_.model().lane(selParam_);
    std::erase_if(selPoints_, [&](doc::BreakpointId id) {
      return !l.lane || std::none_of(l.lane->points.begin(), l.lane->points.end(), [&](const doc::Breakpoint& b) { return b.id == id; });
    });
    selIds_.clear();
    for (doc::BreakpointId id : selPoints_) selIds_.push_back(id.value);
    std::sort(selIds_.begin(), selIds_.end());
  }
}

// ---- menus -----------------------------------------------------------------------------------------------------

namespace {

std::vector<MenuItem> chooserItems(const doc::Project& p, const doc::Track& t, const doc::ParamRef& current,
                                   const doc::DeviceLibrary* lib, std::function<void(doc::ParamRef)> pick) {
  std::vector<MenuItem> items;
  std::vector<ParamChoice> choices = paramChoices(p, t, lib);
  std::vector<std::pair<const ParamChoice*, size_t>> subs;  // the submenus so far: a choice of each, its item
  for (const ParamChoice& c : choices) {
    std::vector<MenuItem>* into = &items;
    if (c.group != "Mixer") {
      // From the back: a module's blocks are mostly neighbours.
      const auto it = std::find_if(subs.rbegin(), subs.rend(),
                                   [&](const auto& s) { return s.first->head == c.head && s.first->group == c.group; });
      const size_t at = it != subs.rend() ? it->second : items.size();
      if (it == subs.rend()) {
        items.push_back(MenuItem::sub(c.group, {}));
        subs.push_back({&c, at});
      }
      into = &items[at].submenu;
    }
    std::string label = c.label;
    if (c.automated) label += c.elsewhere ? " (automated on another track)" : " (automated)";
    MenuItem m = MenuItem::item(std::move(label), [pick, r = c.param] { pick(r); });
    m.checked = c.param == current;
    into->push_back(std::move(m));
  }
  return items;
}

}  // namespace

Menu* ArrangementAutomation::openChooser(Widget& from, doc::TrackId t, int32_t laneIndex) {
  const doc::Project& p = *ctx_.doc();
  const doc::Track* tr = doc::findTrackPtr(p, t);
  if (!tr) return nullptr;
  doc::ParamRef current = chosen(t);
  if (laneIndex >= 0) {
    const auto lanes = view_.laneRows();
    if (static_cast<size_t>(laneIndex) < lanes.size()) current = lanes[static_cast<size_t>(laneIndex)].param;
  }
  const uint32_t index = laneIndex >= 0 ? view_.laneRows()[static_cast<size_t>(laneIndex)].index : 0;
  std::vector<MenuItem> items = chooserItems(p, *tr, current, ctx_.deviceLibrary(), [this, t, laneIndex, index](doc::ParamRef r) {
    if (laneIndex >= 0) setLaneParam(t, index, r);
    else choose(t, r);
  });
  if (laneIndex >= 0) {  // TL.5: the lane's pin as a menu item (first)
    const bool on = pinned(t, current);
    std::vector<MenuItem> all;
    all.push_back(MenuItem::item(on ? "Unpin Lane" : "Pin Lane", [this, t, current, on] { setPinned(t, current, !on); }));
    all.push_back(MenuItem::sep());
    for (MenuItem& m : items) all.push_back(std::move(m));
    items = std::move(all);
  }
  const IRect r = from.rect();
  return ui::openContextMenu(view_, {static_cast<float>(r.x), static_cast<float>(r.bottom())}, std::move(items));
}

std::vector<MenuItem> ArrangementAutomation::parameterItems(doc::TrackId t) {
  const doc::Project& p = *ctx_.doc();
  const doc::Track* tr = doc::findTrackPtr(p, t);
  if (!tr) return {};
  return chooserItems(p, *tr, mode_ ? chosen(t) : doc::ParamRef{}, ctx_.deviceLibrary(), [this, t](doc::ParamRef r) {
    choose(t, r);
    setMode(true);
  });
}

Menu* ArrangementAutomation::openMenu(Vec2 at, const AutomationBand& b) {
  const doc::Project& p = *ctx_.doc();
  const bool range = selRange_ && selRange_->end > selRange_->start && selParam_ == b.param;
  std::vector<MenuItem> shapes;
  const std::pair<const char*, doc::ops::ShapeKind> kinds[] = {
      {"Ramp Up", doc::ops::ShapeKind::RampUp},     {"Ramp Down", doc::ops::ShapeKind::RampDown},
      {"Sine", doc::ops::ShapeKind::Sine},          {"Triangle", doc::ops::ShapeKind::Triangle},
      {"Square", doc::ops::ShapeKind::Square},      {"Saw", doc::ops::ShapeKind::Saw}};
  for (const auto& [label, kind] : kinds) {
    MenuItem m = MenuItem::item(label, [this, k = kind] { (void)insertShape(k); });
    m.enabled = range;
    shapes.push_back(std::move(m));
  }
  std::vector<MenuItem> items;
  MenuItem shape = MenuItem::sub("Insert Shape", std::move(shapes));
  shape.enabled = range;
  items.push_back(std::move(shape));
  MenuItem del = MenuItem::item("Delete Breakpoints", [this] { (void)deleteSelected(); }, "Del");
  del.enabled = !selPoints_.empty() && selParam_ == b.param;
  items.push_back(std::move(del));
  items.push_back(MenuItem::sep());
  MenuItem re = MenuItem::item("Re-enable Automation", [this] { reenable(); });
  re.enabled = ctx_.anyAutomationOverridden();
  items.push_back(std::move(re));
  items.push_back(MenuItem::sep());
  if (const doc::Track* tr = doc::findTrackPtr(p, b.track)) {
    const doc::TrackId t = b.track;
    const bool over = b.overClips;
    // TX.lane-edit / TL.2: the band's lane index is on its own surface (a band lane's sub-lane: the project patch view's).
    const auto lanes = geo().laneRows();
    const uint32_t index = b.laneIndex >= 0 && static_cast<size_t>(b.laneIndex) < lanes.size() ? lanes[static_cast<size_t>(b.laneIndex)].index : 0;
    items.push_back(MenuItem::sub("Parameter", chooserItems(p, *tr, b.param, ctx_.deviceLibrary(), [this, t, over, index](doc::ParamRef r) {
      if (over) choose(t, r);
      else setLaneParam(t, index, r);
    })));
    // TL.2: on another surface (a band lane, which has no lane header with its "−") the lane can be hidden here, and a
    // return / master shows lanes there.
    const bool own = &geo() == &view_.surfaces().own();
    if (!over) {  // TL.5: pin / unpin the lane (the follow lane's parameter kept as a lane of its own)
      const bool on = pinned(t, b.param);
      items.push_back(MenuItem::item(on ? "Unpin Lane" : "Pin Lane", [this, t, r = b.param, on] { setPinned(t, r, !on); }));
    }
    if (!own && !over) items.push_back(MenuItem::item("Hide This Lane", [this, t, index] { hideLane(t, index); }));
    if (!own || (tr->kind != doc::TrackKind::Return && tr->kind != doc::TrackKind::Master)) {
      const bool shown = lanesShown(t);
      items.push_back(MenuItem::item(shown ? "Hide Automation Lanes" : "Show Automation Lanes", [this, t, shown] { showLanes(t, !shown); }));
    }
  }
  MenuItem mode = MenuItem::item("Automation Mode", {}, "A");
  mode.action = "arrangement.toggleAutomationMode";
  mode.checked = mode_;
  items.push_back(std::move(mode));
  MenuItem gm = MenuItem::item("Groove Curves on Tracks", {}, "");  // GR.14
  gm.action = "arrangement.toggleGrooveMode";
  gm.checked = view_.grooveStrip().kept();
  items.push_back(std::move(gm));
  return ui::openContextMenu(geo().widget(), at, std::move(items));
}

}  // namespace pq::views
