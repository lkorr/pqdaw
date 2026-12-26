// IS.5: going about in a layout that shows the whole song (ProjectPatchView::wholeSong, "levels" in project_patch_view.h): where
// the view is, from the song down to a group's inside, for the path bar; the camera to a level or to what is selected in the
// arrangement; one layer out; and the picture standing still while an edit lays the song out again.
//
// WHERE THE VIEW IS. A level is entered when the view's middle is on it and the view is about as large as it (0.95 of the zoom that
// frames it), and left again under 0.75 of that, so that a wheel step back and forth does not flicker. Whoever was sent to a level is
// on it, whatever its size, until the view is moved by hand: a small track beside a large one is as good a place as any.
//
// COST. Nothing runs by itself: the levels are read at the frame after the view moved (as rootCheck) and after a rebuild: the tracks
// and the blocks of the levels on the way, a few comparisons each. The bar is touched only when they changed.
//
// UI thread only.

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "internal.h"
#include "path_bar.h"
#include "space_layer.h"
#include "pq/document/devices.h"
#include "pq/document/panel.h"
#include "pq/ui/theme.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

using View = circuit::CircuitCanvas::View;
using Level = ProjectPatchView::Level;

namespace {

constexpr double kEnter = kLevelEnter, kLeave = kLevelLeave;  // of a level's zoom: from there it is entered, under that left
constexpr double kDeeper = kLevelDeeper;                      // … and so much closer than all of what is around it
constexpr double kAsLarge = 1.0;                // a small one, which is framed larger than this, is entered from here on
constexpr double kStillFramed = 1.25, kStillSeen = 0.6;  // closer than that, or less of it in view: Zoom out shows all of it first
constexpr double kRevealMargin = 12.0;                   // logical px
constexpr size_t kAnchors = 12;

// How a level is framed: free around it (of the canvas, each side), and no closer than.
struct Frame {
  double margin, maxZoom;
};
constexpr Frame frameOf(Level::Kind k) noexcept {
  switch (k) {
    case Level::Kind::Song: return {0.02, 1.5};
    case Level::Kind::Track: return {0.04, 3.0};  // (NV.1: a track of two modules fills the view too)
    case Level::Kind::Group: return {0.05, 3.0};
    case Level::Kind::Area: return {0.03, 1e300};
    case Level::Kind::Folder: return {0.03, 1e300};  // SS.1
    case Level::Kind::Away: return {0.02, 1e300};    // (as the song it will be)
  }
  return {0.04, 1.5};
}

View fitted(double lw, double lh, const ui::Rect& r, const Frame& f) noexcept {
  View v;
  const double w = std::max(1e-6, static_cast<double>(r.x1) - r.x0), h = std::max(1e-6, static_cast<double>(r.y1) - r.y0);
  v.zoom = std::min(f.maxZoom, (1.0 - 2.0 * f.margin) * std::min(lw / w, lh / h));
  v.x = 0.5 * (static_cast<double>(r.x0) + r.x1) - 0.5 * lw / v.zoom;
  v.y = 0.5 * (static_cast<double>(r.y0) + r.y1) - 0.5 * lh / v.zoom;
  return v;
}

bool hasCircuitArea(const doc::Device& d) noexcept {
  if (!d.hasPanel()) return false;
  return std::any_of(d.panel->elements.begin(), d.panel->elements.end(), [](const doc::PanelElement& e) { return e.kind == doc::kCircuitKind; });
}

// The tracks from the outermost group to `id` in `tracks`, onto `out`.
bool trackPath(const std::vector<doc::TrackPtr>& tracks, uint32_t id, std::vector<Level>& out) {
  for (const doc::TrackPtr& t : tracks) {
    out.push_back(ProjectPatchView::levelOf(t->id));
    if (t->id.value == id || trackPath(t->children, id, out)) return true;
    out.pop_back();
  }
  return false;
}

}  // namespace

// The canvas in logical px (0: not laid out).
static void canvasSize(const ProjectPatchView& v, double& lw, double& lh) noexcept {
  const ui::IRect r = v.canvas().rect();
  const double us = v.tree() != nullptr ? static_cast<double>(v.tree()->scale()) : 1.0;
  lw = r.w / us, lh = r.h / us;
}

// ---- the document's levels -------------------------------------------------------------------------------------------

std::vector<Level> ProjectPatchView::pathTo(const Level& l) const {
  const doc::Snapshot& snap = ctx_.doc();
  if (!snap) return {};
  if (SpaceLayer::beyond(l)) return space_ != nullptr ? space_->pathTo(l) : std::vector<Level>{};  // SS.1
  std::vector<Level> out = space_ != nullptr ? space_->outside() : std::vector<Level>{};
  out.push_back(Level{});
  const auto toTrack = [&](uint32_t id) {
    return (snap->master && snap->master->id.value == id) || trackPath(snap->tracks, id, out) || trackPath(snap->returns, id, out);
  };
  switch (l.kind) {
    case Level::Kind::Song: return out;
    case Level::Kind::Track: return toTrack(l.id) ? out : std::vector<Level>{};  // (the master's own: the song)
    default: break;
  }
  const doc::DeviceLoc at = doc::findDevice(*snap, doc::DeviceId{l.id});
  if (at.device == nullptr || at.track == nullptr || !toTrack(at.track->id.value)) return {};
  std::vector<Level> in;  // from it outwards
  for (const doc::Device* d = at.device; d != nullptr; d = d->group.valid() ? doc::findDevice(*snap, d->group).device : nullptr) {
    if (in.size() > doc::kMaxGroupDepth) return {};
    if (!doc::isGroupDevice(*d)) return {};
    if (groupOpen(d->id)) in.push_back({Level::Kind::Group, d->id.value});
    else if (hasCircuitArea(*d)) in.push_back({Level::Kind::Area, d->id.value});
    else return {};  // (closed: what is in it is not to be seen)
  }
  if (in.front() != l) return {};
  out.insert(out.end(), in.rbegin(), in.rend());
  return out;
}

std::vector<Level> ProjectPatchView::levelsIn(const Level& l) const {
  const doc::Snapshot& snap = ctx_.doc();
  std::vector<Level> out;
  if (!snap) return out;
  if (SpaceLayer::beyond(l)) return space_ != nullptr ? space_->levelsIn(l) : out;  // SS.1
  const auto blocksOf = [&](const doc::Track& t, doc::DeviceId in) {
    for (const doc::DevicePtr& d : t.devices) {
      if (d->group != in || !doc::isGroupDevice(*d)) continue;
      if (groupOpen(d->id)) out.push_back({Level::Kind::Group, d->id.value});
      else if (hasCircuitArea(*d)) out.push_back({Level::Kind::Area, d->id.value});
    }
  };
  if (l.kind == Level::Kind::Song) {
    for (const doc::TrackPtr& t : snap->tracks) out.push_back(levelOf(t->id));
    for (const doc::TrackPtr& t : snap->returns) out.push_back(levelOf(t->id));
    if (snap->master) blocksOf(*snap->master, {});
  } else if (l.kind == Level::Kind::Track) {
    if (const doc::Track* t = doc::findTrackPtr(*snap, doc::TrackId{l.id}); t != nullptr) {
      for (const doc::TrackPtr& c : t->children) out.push_back(levelOf(c->id));
      blocksOf(*t, {});
    }
  } else if (const doc::DeviceLoc at = doc::findDevice(*snap, doc::DeviceId{l.id}); at.track != nullptr) {
    blocksOf(*at.track, doc::DeviceId{l.id});
  }
  return out;
}

std::string ProjectPatchView::levelName(const Level& l) const {
  const doc::Snapshot& snap = ctx_.doc();
  if (space_ != nullptr && (SpaceLayer::beyond(l) || (l.kind == Level::Kind::Song && space_->present()))) return space_->nameOf(l);  // SS.1
  if (!snap || l.kind == Level::Kind::Song) return "Master";
  if (l.kind == Level::Kind::Track) {
    const doc::Track* t = doc::findTrackPtr(*snap, doc::TrackId{l.id});
    return t != nullptr && !t->name.empty() ? t->name : std::string("Track");
  }
  const doc::Device* d = doc::findDevice(*snap, doc::DeviceId{l.id}).device;
  return d != nullptr && !d->name.empty() ? d->name : std::string("Group");
}

// ---- the model's -----------------------------------------------------------------------------------------------------

bool ProjectPatchView::levelRect(const Level& l, ui::Rect& r) const {
  const ProjectPatch& pp = patch_;
  const auto island = [&](uint32_t region) {
    if (region >= pp.islands.size() || pp.islands[region].outline.empty()) return false;
    const IslandRect& o = pp.islands[region].outline.outerBounds;
    r = {o.x0, o.y0, o.x1, o.y1};
    return true;
  };
  switch (l.kind) {
    case Level::Kind::Song:
      if (pp.rooted || pp.bands.empty()) return false;
      if (!island(pp.master)) r = {pp.x0, pp.y0, pp.x1, pp.y1};
      return true;
    case Level::Kind::Track: return island(pp.bandOf(doc::TrackId{l.id}));
    case Level::Kind::Folder:
    case Level::Kind::Away: return space_ != nullptr && space_->rect(l, r);  // SS.1
    case Level::Kind::Group:
    case Level::Kind::Area: break;
  }
  const uint32_t n = pp.nodeOf(doc::DeviceId{l.id});
  if (n == kNone || pp.nodes[n].device.value != l.id) return false;  // (or in a closed one)
  const Node& nd = pp.nodes[n];
  if (l.kind == Level::Kind::Area) {
    if (!nd.circuit) return false;
    r = {nd.areaX, nd.areaY, nd.areaX + nd.areaW, nd.areaY + nd.areaH};
    return true;
  }
  if (!nd.groupOpen) return false;
  for (uint32_t k = static_cast<uint32_t>(pp.bands.size()); k < pp.regions.size(); ++k)
    if (pp.regions[k].node == n && island(k)) return true;
  r = {nd.frameX0, nd.frameY0, nd.frameX1, nd.frameY1};
  return true;
}

bool ProjectPatchView::levelView(const Level& l, View& to) const {
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  ui::Rect r;
  if (!(lw > 0.0) || !(lh > 0.0) || !levelRect(l, r)) return false;
  to = fitted(lw, lh, r, frameOf(l.kind));
  if (l.kind == Level::Kind::Song)  // IS.16: where its cable goes out stands outside its line: in view too, on whichever side it is
    for (const Node& n : patch_.nodes) {
      if (n.kind != NodeKind::Output || n.band != patch_.master) continue;
      if (n.x >= to.x && n.y >= to.y && n.x + n.w <= to.x + lw / to.zoom && n.y + n.h <= to.y + lh / to.zoom) continue;
      const ui::Rect all{std::min(r.x0, n.x), std::min(r.y0, n.y), std::max(r.x1, n.x + n.w), std::max(r.y1, n.y + n.h)};
      to = fitted(lw, lh, all, frameOf(l.kind));
    }
  return true;
}

bool ProjectPatchView::framePicture(ui::Rect& island, ui::Rect& all, std::vector<graph::Point2>& outline) {
  sync();
  ui::Rect r;
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  if (!wholeSong() || !(lw > 0.0) || !(lh > 0.0) || !levelRect({}, r) || !(r.x1 > r.x0) || !(r.y1 > r.y0) || patch_.master >= patch_.islands.size()) return false;
  constexpr float kRound = 0.03f;  // of its longer side: what glows round it
  const float by = kRound * std::max(r.x1 - r.x0, r.y1 - r.y0);
  ui::Rect most{r.x0 - by, r.y0 - by, r.x1 + by, r.y1 + by};
  float end = -1.0f;  // where its cable goes out: from there its name reads to the right, as large at every zoom (CircuitCanvas, the terminals' names)
  constexpr double kNameWide = 34.0;  // logical px
  for (const Node& n : patch_.nodes)
    if (n.kind == NodeKind::Output && n.band == patch_.master) end = n.x + 0.5f * n.w, most = {std::min(most.x0, n.x - 4.0f), std::min(most.y0, n.y - 4.0f), std::max(most.x1, n.x + n.w + 4.0f), std::max(most.y1, n.y + n.h + 4.0f)};
  View v = fitted(lw, lh, most, {0.0, 3.0});
  for (int i = 0; i < 3 && end >= 0.0f && end + kNameWide / v.zoom > most.x1; ++i) most.x1 = end + static_cast<float>(1.02 * kNameWide / v.zoom), v = fitted(lw, lh, most, {0.0, 3.0});
  if (!(v == canvas_->view())) canvas_->setView(v);
  const ui::Vec2 a = canvas_->toDevice({r.x0, r.y0}), b = canvas_->toDevice({r.x1, r.y1}), c = canvas_->toDevice({most.x0, most.y0}), d = canvas_->toDevice({most.x1, most.y1});
  island = {a.x, a.y, b.x, b.y}, all = {c.x, c.y, d.x, d.y};
  outline.clear();
  for (const graph::Point2 p : patch_.islands[patch_.master].outline.line(0)) outline.push_back({(p.x - r.x0) / (r.x1 - r.x0), (p.y - r.y0) / (r.y1 - r.y0)});
  return true;
}

double ProjectPatchView::levelZoom(const Level& l) const {
  View v;
  return levelView(l, v) ? v.zoom : 0.0;
}

bool ProjectPatchView::projectTargetView(View& to) const {
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  if (!(lw > 0.0) || !(lh > 0.0)) return false;
  ui::Rect all;
  if (animTarget_.level) return levelView(*animTarget_.level, to);
  bool any = false;
  for (const doc::TrackId t : animTarget_.tracks) {
    ui::Rect r;
    if (!levelRect(levelOf(t), r)) continue;
    all = any ? ui::Rect{std::min(all.x0, r.x0), std::min(all.y0, r.y0), std::max(all.x1, r.x1), std::max(all.y1, r.y1)} : r;
    any = true;
  }
  if (any) to = fitted(lw, lh, all, frameOf(Level::Kind::Track));
  return any;
}

bool ProjectPatchView::levelFramed(const Level& l) const {
  if (viewAnim_.active && framed_.level == l && animTarget_.on) return true;  // on the way there
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  ui::Rect r;
  if (!levelRect(l, r)) return false;
  const View v = canvas_->view();
  if (v.zoom > kStillFramed * fitted(lw, lh, r, frameOf(l.kind)).zoom) return false;
  const double w = std::min(static_cast<double>(r.x1), v.x + lw / v.zoom) - std::max(static_cast<double>(r.x0), v.x);
  const double h = std::min(static_cast<double>(r.y1), v.y + lh / v.zoom) - std::max(static_cast<double>(r.y0), v.y);
  return w > 0.0 && h > 0.0 && w * h >= kStillSeen * (static_cast<double>(r.x1) - r.x0) * (static_cast<double>(r.y1) - r.y0);
}

// ---- the camera ------------------------------------------------------------------------------------------------------

bool ProjectPatchView::framedNow() const noexcept {
  return (framed_.inProject() || framed_.group.valid() || framed_.frame.valid()) && canvas_->view() == framedView_;
}

bool ProjectPatchView::go(AnimTarget t, std::vector<Level> to, bool animate) {
  if (space_ != nullptr) space_->settle();  // SS.1
  animTarget_ = t;
  animTarget_.on = true;
  View there;
  if (animate && animTargetView(there) && there == canvas_->view()) animate = false;  // (no frames for nothing)
  if (!goTo(t, animate)) return false;
  framed_ = std::move(t);
  framedView_ = canvas_->view();
  levels_ = std::move(to);
  showLevels();
  if (space_ != nullptr && !levels_.empty() && SpaceLayer::beyond(levels_.back())) space_->look();  // SS.1
  return true;
}

bool ProjectPatchView::goToLevel(Level l, bool animate) {
  if (!wholeSong()) return false;
  sync();
  std::vector<Level> path = pathTo(l);
  // An area too deep in others to be in the model of where the view is now: the nearest around it that is.
  for (; !path.empty(); path.pop_back()) {
    l = path.back();
    AnimTarget t;
    if (l.kind == Level::Kind::Area) t.group = doc::DeviceId{l.id};
    else t.level = l;
    if (go(t, path, animate)) return true;
    if (!rootPath_.empty()) {
      leaveRootsHere();
      if (go(t, path, animate)) return true;
    }
    if (l.kind != Level::Kind::Area) return false;
  }
  return false;
}

bool ProjectPatchView::goToTracks(std::span<const doc::TrackId> tracks, bool animate) {
  if (!wholeSong()) return false;
  sync();
  std::vector<Level> path;  // to what is around all of them
  AnimTarget t;
  for (const doc::TrackId id : tracks) {
    const std::vector<Level> p = pathTo(levelOf(id));
    if (p.empty()) continue;
    if (p.back() == Level{}) return goToLevel({}, animate);  // the master's: the song
    t.tracks.push_back(id);
    if (path.empty()) path = p;
    else path.erase(std::mismatch(path.begin(), path.end(), p.begin(), p.end()).first, path.end());
  }
  if (t.tracks.empty()) return false;
  if (t.tracks.size() == 1) return goToLevel(levelOf(t.tracks.front()), animate);
  if (!rootPath_.empty()) leaveRootsHere();
  return go(std::move(t), std::move(path), animate);
}

bool ProjectPatchView::canZoomOut() const { return wholeSong() && !levels_.empty() && (levels_.size() > 1 || !levelFramed(levels_.back())); }

bool ProjectPatchView::zoomOut(bool animate) {
  if (!wholeSong()) return false;
  sync();
  if (levels_.empty()) return goToLevel({}, animate);
  const Level here = levels_.back();
  if (!levelFramed(here)) return goToLevel(here, animate);
  if (levels_.size() < 2) return space_ != nullptr && space_->chosen() && space_->goOut();  // SS.1
  return goToLevel(levels_[levels_.size() - 2], animate);
}

void ProjectPatchView::reveal(std::span<const doc::DeviceId> devices) {
  if (!wholeSong() || (dropping_ && settleHeld_ && !turning_.valid())) return;  // (IS.7b: it is put where it was let go next, in view)
  sync();
  double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
  for (const doc::DeviceId d : devices) {
    const uint32_t n = patch_.nodeOf(d);
    if (n == kNone) continue;
    const Node& nd = patch_.nodes[n];
    ui::Rect r{nd.x, nd.y, nd.x + nd.w, nd.y + nd.h};
    if (nd.group && nd.groupOpen) (void)levelRect({Level::Kind::Group, d.value}, r);  // (with its name)
    x0 = std::min(x0, static_cast<double>(r.x0)), x1 = std::max(x1, static_cast<double>(r.x1));
    y0 = std::min(y0, static_cast<double>(r.y0)), y1 = std::max(y1, static_cast<double>(r.y1));
  }
  if (x0 <= x1) reveal(x0, y0, x1, y1);
}

void ProjectPatchView::reveal(doc::TrackId track) {
  if (!wholeSong()) return;
  sync();
  if (ui::Rect r; levelRect(levelOf(track), r)) reveal(r.x0, r.y0, r.x1, r.y1);
}

void ProjectPatchView::reveal(double x0, double y0, double x1, double y1) {
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  if (!(lw > 0.0) || !(lh > 0.0)) return;
  // From where the view is going, if it is.
  const View from = viewAnim_.active ? viewAnim_.to : canvas_->view();
  View v = from;
  v.zoom = std::min({v.zoom, (lw - 2.0 * kRevealMargin) / (x1 - x0), (lh - 2.0 * kRevealMargin) / (y1 - y0)});
  if (!(v.zoom > 0.0)) return;
  if (v.zoom != from.zoom) {  // (they do not fit: from the middle of what is seen)
    v.x += 0.5 * (lw / from.zoom - lw / v.zoom);
    v.y += 0.5 * (lh / from.zoom - lh / v.zoom);
  }
  const double m = kRevealMargin / v.zoom, w = lw / v.zoom, h = lh / v.zoom;
  v.x = std::clamp(v.x, x1 + m - w, std::max(x1 + m - w, x0 - m));
  v.y = std::clamp(v.y, y1 + m - h, std::max(y1 + m - h, y0 - m));
  if (viewIsOurs()) ownView_ = v;  // IS.7b
  if (v != from) animateViewTo(v);
}

// Islands lie in each other: between the tracks is the song's ground, or their group's, and most of what is dropped there is not
// meant for the master or the group. Off the blocks it has itself, a group's (the master's) ground passes it on to a track in it: the
// one the view is on, else the one selected, else (nothing is) the nearest.
uint32_t ProjectPatchView::takerOf(uint32_t band, graph::Point2 at) const {
  const ProjectPatch& pp = patch_;
  if (!wholeSong() || band >= pp.bands.size()) return band;
  const auto in = [&](uint32_t b) { return within(b, band); };
  constexpr float kBeside = 2.0f * metrics::kNodeGap;
  for (const Node& n : pp.nodes)
    if (n.band == band && !n.folded && at.x >= n.x - kBeside && at.x <= n.x + n.w + kBeside && at.y >= n.y - kBeside && at.y <= n.y + n.h + kBeside) return band;
  uint32_t to = kNone;
  for (const Level& l : levels_)
    if (l.kind == Level::Kind::Track) to = pp.bandOf(doc::TrackId{l.id});
  if (in(to)) return to;
  if (const doc::TrackId sel = ctx_.selectedTrack(); sel.valid()) {
    to = pp.bandOf(sel);
    return in(to) ? to : band;
  }
  to = band;
  double best = 1e300;
  for (uint32_t b = 0; b < pp.bands.size(); ++b)
    if (IslandRect r; in(b) && pp.bands[b].kind != doc::TrackKind::Group && !(r = pp.islands[b].outline.outerBounds, r.x0 >= r.x1)) {
      const double d = std::hypot(std::max({r.x0 - at.x, 0.0f, at.x - r.x1}), std::max({r.y0 - at.y, 0.0f, at.y - r.y1}));
      if (d < best) best = d, to = b;
    }
  return to;
}

// A block dragged out onto the ground around its track stays on its track.
uint32_t ProjectPatchView::keeperOf(uint32_t band, doc::DeviceId device) const {
  if (!wholeSong() || band == kNone) return band;
  const uint32_t n = patch_.nodeOf(device);
  return n != kNone && within(patch_.nodes[n].band, band) ? patch_.nodes[n].band : band;
}

bool ProjectPatchView::within(uint32_t band, uint32_t outer) const noexcept {
  if (band == kNone || band == outer) return false;
  if (outer == patch_.master) return true;
  while (band != kNone && band != outer) band = patch_.regions[band].parent;
  return band == outer;
}

// ---- where the view is -----------------------------------------------------------------------------------------------

void ProjectPatchView::readLevels() {
  if (!wholeSong() || canvas_->scene() == nullptr) return;
  if (viewAnim_.active && animTarget_.on) return;  // (levels_: where it goes)
  if (space_ != nullptr && space_->gliding()) return;  // SS.1: (what is around it goes elsewhere, not the view)
  if (framedNow() && !levels_.empty()) {
    // Sent there, and still there: but the level may have gone, or be another now (a group closed or opened).
    if (std::vector<Level> now = pathTo(levels_.back()); !now.empty()) {
      levels_ = std::move(now);
      showLevels();
      return;
    }
  }
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  if (!(lw > 0.0) || !(lh > 0.0)) return;
  const View v = canvas_->view();
  const auto cx = static_cast<float>(v.x + 0.5 * lw / v.zoom), cy = static_cast<float>(v.y + 0.5 * lh / v.zoom);
  if (space_ != nullptr && rootPath_.empty())  // SS.1: past the song
    if (std::optional<std::vector<Level>> beyond = space_->read(v, v.x + 0.5 * lw / v.zoom, v.y + 0.5 * lh / v.zoom, levels_); beyond) {
      levels_ = std::move(*beyond);
      showLevels();
      return;
    }
  std::vector<Level> path = pathTo(Level{});
  if (!rootPath_.empty())
    if (std::vector<Level> p = pathTo({Level::Kind::Area, rootPath_.back().id.value}); !p.empty()) path = std::move(p);
  for (bool in = true; in && path.size() < 64;) {
    in = false;
    const double around = levelZoom(path.back());
    for (const Level& l : levelsIn(path.back())) {
      ui::Rect r;
      if (!levelRect(l, r) || cx < r.x0 || cx > r.x1 || cy < r.y0 || cy > r.y1) continue;
      const double z = std::min(kAsLarge, fitted(lw, lh, r, frameOf(l.kind)).zoom);
      const bool was = std::find(levels_.begin(), levels_.end(), l) != levels_.end();
      if (was ? v.zoom < kLeave * z : v.zoom < kEnter * z || v.zoom < kDeeper * around) continue;
      path.push_back(l);
      in = true;
      break;
    }
  }
  levels_ = std::move(path);
  showLevels();
}

void ProjectPatchView::showLevels() {
  if (pathBar_ == nullptr || levels_.empty()) return;
  const doc::Snapshot& snap = ctx_.doc();
  if (!snap) return;
  const ui::PaintResources* res = tree() != nullptr ? tree()->resources() : nullptr;
  const ui::Theme* th = res != nullptr ? res->theme : nullptr;
  PathBar::State s;
  s.canZoomOut = canZoomOut() || (space_ != nullptr && space_->asks());
  if (space_ != nullptr && SpaceLayer::beyond(levels_.back())) s.songsBy = space_->arrangedBy(levels_.back());
  for (size_t i = 0; i < levels_.size(); ++i) {
    const Level& l = levels_[i];
    PathBar::Step& step = s.path.emplace_back();
    step.name = levelName(l);
    step.holds = i + 1 < levels_.size() || !levelsIn(l).empty();
    if (SpaceLayer::beyond(l)) {
      step.kind = space_ != nullptr ? space_->kindOf(l) : std::string();
    } else if (l.kind == Level::Kind::Song) {
      step.kind = "The whole song";
    } else if (l.kind == Level::Kind::Track) {
      if (const doc::Track* t = doc::findTrackPtr(*snap, doc::TrackId{l.id}); t != nullptr) {
        step.colour = ui::hex(t->colour.rgb);
        step.kind = t->kind == doc::TrackKind::Group ? "Group track" : t->kind == doc::TrackKind::Return ? "Return track"
                    : t->kind == doc::TrackKind::Midi ? "MIDI track" : "Audio track";
      }
    } else {
      const uint32_t n = patch_.nodeOf(doc::DeviceId{l.id});
      const bool instrument = n != kNone && patch_.nodes[n].device.value == l.id && patch_.nodes[n].instrument;
      step.kind = l.kind == Level::Kind::Area ? "The circuit in this module" : instrument ? "Instrument" : "Device group";
      if (th != nullptr) step.colour = instrument ? th->accent.primary : th->circuit.wireAudio;
    }
  }
  pathBar_->set(std::move(s));
}

std::vector<ui::MenuItem> ProjectPatchView::levelItems(size_t step) {
  std::vector<ui::MenuItem> items;
  if (step >= levels_.size()) return items;
  if (SpaceLayer::beyond(levels_[step])) return space_ != nullptr ? space_->menuOf(levels_[step], true) : std::move(items);  // SS.1
  const doc::Snapshot& snap = ctx_.doc();
  bool tracks = false;
  for (const Level& l : levelsIn(levels_[step])) {
    if (l.kind != Level::Kind::Track && tracks) items.push_back(ui::MenuItem::sep());
    tracks = l.kind == Level::Kind::Track;
    ui::MenuItem m = ui::MenuItem::item(levelName(l), [this, l] { (void)goToLevel(l); });
    if (tracks)
      if (const doc::Track* t = doc::findTrackPtr(*snap, doc::TrackId{l.id}); t != nullptr) m.swatch = ui::hex(t->colour.rgb);
    m.checked = step + 1 < levels_.size() && levels_[step + 1] == l;
    items.push_back(std::move(m));
  }
  return items;
}

// ---- a rebuild -------------------------------------------------------------------------------------------------------

// What the picture is held by, best first: the block the pointer is on (or one of whose edges it drags), then those nearest to the
// view's middle, by their top left corners. IS.8c: a group that opens or closes: its track's row stays where it is, unless the opened
// one would then not be where the closed one is (its middle).
static ui::Rect boxOf(const Node& n) noexcept { return {n.x, n.y, n.x + n.w, n.y + n.h}; }  // (an opened group's: its island's)

std::vector<ProjectPatchView::Anchor> ProjectPatchView::anchors() const {
  std::vector<Anchor> out;
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  if (!(lw > 0.0) || !(lh > 0.0) || patch_.rooted) return out;
  const View v = canvas_->view();
  const double w = lw / v.zoom, h = lh / v.zoom, cx = v.x + 0.5 * w, cy = v.y + 0.5 * h;
  const uint32_t still = turning_.valid() ? patch_.nodeOf(turning_) : dropping_ ? kNone : canvas_->stillNode();
  const graph::Point2 near = dropping_ ? canvas_->toWorld(dropping_->at) : graph::Point2{static_cast<float>(cx), static_cast<float>(cy)};
  uint32_t row = kNone;  // IS.7b: a block or a mixer put on its own island: only what is in it holds
  if (dropping_ && dropping_->here) {
    if (const uint32_t b = patch_.bandOf(dropping_->track); dropping_->track.valid() && b < patch_.bands.size() && patch_.bands[b].source != kNone) {
      const Node& n = patch_.nodes[patch_.bands[b].source];  // tracks: they stand where they were let go
      ui::Rect r = boxOf(n);
      r.x0 += dropping_->by.x, r.x1 += dropping_->by.x, r.y0 += dropping_->by.y, r.y1 += dropping_->by.y;
      return {Anchor{n.kind, n.device.value, dropping_->track.value, false, r, -1.0}};
    }
    const uint32_t n = dropping_->devices.empty() ? kNone : patch_.nodeOf(dropping_->devices.front());
    row = dropping_->mixer.valid() ? patch_.bandOf(dropping_->mixer) : n != kNone ? patch_.nodes[n].band : kNone;
  }
  const auto carried = [&](uint32_t i) {  // IS.7a
    if (!dropping_) return false;
    if (dropping_->here && patch_.nodes[i].band != row) return true;
    if (dropping_->mixer.valid()) return patch_.nodes[i].kind == NodeKind::Mixer;
    if (dropping_->track.valid()) return canvas_->bandCarried(patch_.nodes[i].band);
    for (uint32_t c = i, guard = 0; c != kNone && guard < 32; c = patch_.nodes[c].capsule, ++guard)
      if (std::find(dropping_->devices.begin(), dropping_->devices.end(), patch_.nodes[c].device) != dropping_->devices.end() && patch_.nodes[c].device.valid()) return true;
    return false;
  };
  for (uint32_t i = 0; i < patch_.nodes.size(); ++i) {
    const Node& n = patch_.nodes[i];
    if (n.band >= patch_.bands.size() || (n.capsule != kNone && patch_.nodes[n.capsule].circuit)) continue;
    const bool frame = n.group && n.groupOpen;
    const ui::Rect r = boxOf(n);
    if (r.x1 < v.x || r.x0 > v.x + w || r.y1 < v.y || r.y0 > v.y + h) continue;
    const double off = i == still ? -1.0 : std::hypot(0.5 * (static_cast<double>(r.x0) + r.x1) - near.x, 0.5 * (static_cast<double>(r.y0) + r.y1) - near.y);
    if ((out.size() == kAnchors && off >= out.back().off) || carried(i)) continue;
    const Anchor a{n.kind, n.device.value, patch_.bands[n.band].track.value, frame, r, off};
    if (out.size() == kAnchors) out.pop_back();
    out.insert(std::upper_bound(out.begin(), out.end(), off, [](double o, const Anchor& b) { return o < b.off; }), a);
  }
  if (turning_.valid() && still < patch_.nodes.size() && !out.empty() && out.front().off == -1.0)
    for (const Node& n : patch_.nodes)
      if (n.band == patch_.nodes[still].band && (n.kind == NodeKind::Track || n.kind == NodeKind::Sum)) {
        out.insert(out.begin(), Anchor{n.kind, n.device.value, patch_.bands[n.band].track.value, false, boxOf(n), -2.0});
        break;
      }
  return out;
}

View ProjectPatchView::heldBy(std::span<const Anchor> anchors, const View& v) const {
  std::optional<graph::Point2> row;  // how far the row of the group's track has moved
  for (const Anchor& a : anchors)
    for (const Node& n : patch_.nodes) {
      if (n.kind != a.kind || n.device.value != a.device || n.band >= patch_.bands.size() || patch_.bands[n.band].track.value != a.track) continue;
      const bool frame = n.group && n.groupOpen;
      const ui::Rect r = boxOf(n);
      const graph::Point2 by{r.x0 - a.at.x0, r.y0 - a.at.y0};
      if (a.off == -2.0) {
        row = by;
        break;
      }
      if (frame == a.frame) return {v.x + by.x, v.y + by.y, v.zoom};
      const graph::Point2 to = row.value_or(by);
      const auto held = [&](float move, float was0, float was1, float now0, float now1) {
        const float shut = 0.5f * (frame ? was0 + was1 : now0 + now1);
        return frame ? std::clamp(move, now0 - shut, now1 - shut) : std::clamp(move, shut - was1, shut - was0);
      };
      return {v.x + held(to.x, a.at.x0, a.at.x1, r.x0, r.x1), v.y + held(to.y, a.at.y0, a.at.y1, r.y0, r.y1), v.zoom};
    }
  return v;
}

void ProjectPatchView::levelsChanged(bool wasFramed, bool anew) {
  if (!wholeSong()) return;
  if (wasFramed && dropping_ && settleHeld_) {  // IS.7b: what was let go is not yet where it goes (ProjectCanvas::finishIslandMove asks again)
    framedView_ = canvas_->view();
    return;
  }
  // IS.7b: … but what the user has just let go stays in view, also where that is off the level (a block onto another island).
  const auto keepsDropped = [&](const View& v) {
    if (!dropping_) return true;
    double lw = 0.0, lh = 0.0;
    canvasSize(*this, lw, lh);
    const auto in = [&](float x, float y) { return x > v.x && x < v.x + lw / v.zoom && y > v.y && y < v.y + lh / v.zoom; };
    if (ui::Rect r; dropping_->track.valid() && levelRect(levelOf(dropping_->track), r)) return in(0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1));
    return std::all_of(dropping_->devices.begin(), dropping_->devices.end(), [&](doc::DeviceId d) {
      const uint32_t n = patch_.nodeOf(d);
      return n == kNone || in(patch_.nodes[n].x + 0.5f * patch_.nodes[n].w, patch_.nodes[n].y + 0.5f * patch_.nodes[n].h);
    });
  };
  // IS.7b: put somewhere on its own ground: the picture stands while all of the level is still in it.
  bool stands = false;
  if (wasFramed && dropping_ && dropping_->here && framed_.level) {
    double lw = 0.0, lh = 0.0;
    canvasSize(*this, lw, lh);
    const View v = canvas_->view();
    if (ui::Rect r; levelRect(*framed_.level, r) && r.x0 >= v.x && r.y0 >= v.y && r.x1 <= v.x + lw / v.zoom && r.y1 <= v.y + lh / v.zoom)
      framedView_ = v, stands = true;
  }
  // All of something was in view: all of it still is (it may be larger now). Not under a drag: at its end it is where it was let go.
  if (wasFramed && !stands && !viewAnim_.active && canvas_->drag() == ProjectCanvas::Drag::None) {
    animTarget_ = framed_;
    View to;
    const bool there = animTargetView(to) && keepsDropped(to);
    animTarget_ = {};
    // IS.7a: some blocks or tracks changed places in it: it stands as a whole (not one of them, and then a flight back).
    if (there && dropping_ && std::fabs(to.zoom / canvas_->view().zoom - 1.0) < 0.02) canvas_->setView(to);
    if (there && to == canvas_->view()) framedView_ = to;  // (as it was: no frames for nothing)
    else if (there && goTo(AnimTarget(framed_), !anew)) {
      framedView_ = canvas_->view();  // (at once: it has arrived)
      return showLevels();
    }
  }
  readLevels();
}

void ProjectPatchView::leaveRootsHere() {
  if (rootPath_.empty()) return;
  const std::vector<RootLevel> path = std::exchange(rootPath_, {});
  View v = canvas_->view();
  const auto up = [&](const RootLevel& l) { v = {l.ox + v.x * l.k, l.oy + v.y * l.k, v.zoom / l.k}; };
  for (size_t i = path.size(); i-- > 1;) up(path[i]);
  viewAnim_.active = false;
  animTarget_ = {};
  stale_ = true;
  rebuild();
  RootLevel l = path.front();
  for (const Node& n : patch_.nodes)  // where it is drawn in the project's frame as that is now
    if (n.circuit && !n.rootHost && n.device == l.id) {
      l.ox = n.areaOx, l.oy = n.areaOy, l.k = static_cast<double>(n.areaScale);
      break;
    }
  up(l);
  canvas_->setView(v);
  ++stats_.reroots;
}

// SS.1: … or, where nothing is known of what is around the song, asks for it.
void ProjectPatchView::goOneOut() {
  if (!zoomOut() && space_ != nullptr) (void)space_->goOut();
}

void ProjectPatchView::showSongsAround() {
  if (space_ == nullptr && !embedded() && ctx_.songSpace() != nullptr && ctx_.projectTabs() != nullptr)
    space_ = std::make_unique<SpaceLayer>(*this, *ctx_.songSpace(), *ctx_.projectTabs());
}

// ---- the layout ------------------------------------------------------------------------------------------------------

void ProjectPatchView::layoutChanged() {
  if (wholeSong() && pathBar_ == nullptr) {
    pathBar_ = &add<PathBar>(ctx_);
    pathBar_->onZoomOut = [this] { goOneOut(); };
    pathBar_->onGo = [this](size_t step) {
      if (step < levels_.size()) (void)goToLevel(levels_[step]);
    };
    pathBar_->inside = [this](size_t step) { return levelItems(step); };
    // IS.16: of the song, or of the folder of songs the view is in
    pathBar_->onShuffle = [this] {
      if (space_ != nullptr && !levels_.empty() && SpaceLayer::beyond(levels_.back())) space_->shuffle(levels_.back());
      else shuffleLayout();
    };
    pathBar_->songOrders = [this] { return space_ != nullptr && !levels_.empty() ? space_->arrangeItems(levels_.back()) : std::vector<ui::MenuItem>{}; };
  }
  if (pathBar_ != nullptr) pathBar_->setVisible(wholeSong());
  levels_.clear();
  framed_ = {};
  invalidateArrange();
}

}  // namespace pq::views::project_patch
