// MX.18 (docs/plans/MX.md "MX.18"): UNBOUNDED ZOOM INTO NESTED CIRCUIT AREAS — a floating origin per container.
//
// A circuit area draws a group's interior small inside the group's face, and an interior nested N deep at the product
// of N such scales: in one float32 world its blocks are soon a few ulps across. So the view ROOTS itself: while the
// canvas shows nothing but the inside of one circuit area (the area's rect covers the whole canvas), the model is that
// interior alone, laid out in the group's own units — origin (0, 0), scale 1 (LayoutOptions::root, ProjectPatch::rooted)
// — and the canvas's view (pan, zoom) is relative to it. The chain of roots (rootPath_: the group ids, outermost first)
// is the view's position; with the local view it is the whole transform, in doubles.
//
//  - Re-rooting is geometric only: the same blocks, places, sockets, cables and levels of detail, × 1 / areaScale about
//    the interior's origin (Node::areaOx / areaOy / areaScale of the group's block in the outer model). The view goes
//    through the same map, so what is on screen does not move (tests: a marker's device rect across a re-root).
//  - DOWN when an area covers the canvas (one level per step: each step converts through the model that draws the
//    area), UP as soon as the root's area no longer does. Nothing outside the root is ever visible while rooted, so
//    nothing outside it is in the model; the canvas's background is the area's plate.
//  - Checked at the frame after the view moved (CircuitCanvas::onViewMoved), never inside a pointer event and never
//    while nothing moves.
//  - PRECISION: world coordinates in a rooted model are the interior's own (hundreds of units, float ulp ≤ 6e-5); a
//    step down happens before the zoom relative to the root passes zoomCapAt (≈ 2 × canvas / area, some tens), so a
//    world ulp is under 0.01 px at every depth. Only the path is unbounded, and that is a list of ids.
//
// UI thread only.

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "../common/paint.h"
#include "internal.h"
#include "pq/document/devices.h"
#include "pq/ui/theme.h"
#include "pq/document/panel.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

namespace {

using View = circuit::CircuitCanvas::View;

// A view of the frame an interior was entered from → the same picture in the interior's own frame, and back.
View viewDown(const View& v, const ProjectPatchView::RootLevel& l) noexcept { return {(v.x - l.ox) / l.k, (v.y - l.oy) / l.k, v.zoom * l.k}; }
View viewUp(const View& v, const ProjectPatchView::RootLevel& l) noexcept { return {l.ox + v.x * l.k, l.oy + v.y * l.k, v.zoom / l.k}; }

// The view that shows world rect (x, y, w, h) whole, centred, `margin` of the canvas free around it; zoom ≤ maxZoom.
View fitInto(double lw, double lh, double x, double y, double w, double h, double margin, double maxZoom) noexcept {
  View v;
  v.zoom = std::min(maxZoom, (1.0 - 2.0 * margin) * std::min(lw / std::max(w, 1e-30), lh / std::max(h, 1e-30)));
  v.x = x + w * 0.5 - lw / v.zoom * 0.5;
  v.y = y + h * 0.5 - lh / v.zoom * 0.5;
  return v;
}

constexpr double kInteriorMargin = 0.03;  // of the canvas, around an interior fitted to it
constexpr double kLeafZoom = 16.0;        // the most a wheel step reaches where there is no interior to go into
// … and over an interior, however near its edge the pointer is (the zoom relative to the frame the view is rooted in:
// a world ulp there, 6e-5 units, is still under a tenth of a px; face text is drawn at 256 px at most).
constexpr double kRootZoomMax = 1024.0;

bool hasCircuitArea(const doc::Device& d) noexcept {
  if (!d.hasPanel()) return false;
  for (const doc::PanelElement& e : d.panel->elements)
    if (e.kind == doc::kCircuitKind) return true;
  return false;
}

}  // namespace

// The canvas in logical px (0: not laid out).
static void canvasSize(const ProjectPatchView& v, double& lw, double& lh) noexcept {
  const ui::IRect r = v.canvas().rect();
  const double us = v.tree() ? static_cast<double>(v.tree()->scale()) : 1.0;
  lw = r.w / us, lh = r.h / us;
}

void ProjectPatchView::viewMoved() {
  canvas_->updateColumn();  // CI.2
  canvas_->renameMoved();
  if (onLanesMoved) onLanesMoved();  // PR.2: the tethers to its lanes follow
  if (rootCheck_) return;
  rootCheck_ = true;
  requestFrame();
}

void ProjectPatchView::dropLostRoots(const doc::Project& p) {
  while (!rootPath_.empty()) {
    const doc::Device* d = doc::findDevice(p, rootPath_.back().id).device;
    if (d != nullptr && hasCircuitArea(*d)) break;
    rootPath_.pop_back();
    rootLost_ = true;
  }
}

void ProjectPatchView::rootBuilt() {
  canvas_->setFarLevel(!patch_.rooted && patch_.islands.empty());  // IS.4: one look at every zoom
  canvas_->setLeastCable(patch_.islands.empty() ? 1.25f : 0.5f);
  if (patch_.rooted && !rootPath_.empty() && !patch_.nodes.empty()) {
    const Node& h = patch_.nodes[0];
    RootLevel& l = rootPath_.back();
    l.ax = h.areaX, l.ay = h.areaY, l.aw = h.areaW, l.ah = h.areaH;
  }
  if (ruler_ != nullptr && patch_.scoped && ruler_->visible()) ruler_->setVisible(false);
  else if (ruler_ != nullptr && !patch_.scoped && !embedded() && !ruler_->visible() && patch_.laneX1 > patch_.laneX0) ruler_->setVisible(true);
}

void ProjectPatchView::leaveRoots() {
  if (rootPath_.empty()) return;
  rootPath_.clear();
  animTarget_ = {};
  stale_ = true;
}

void ProjectPatchView::enterRoot(uint32_t node) {
  const Node& n = patch_.nodes[node];
  RootLevel l;
  l.id = n.device;
  l.ox = n.areaOx, l.oy = n.areaOy, l.k = static_cast<double>(n.areaScale);
  l.hx = n.x, l.hy = n.y, l.hw = n.w, l.hh = n.h;
  const View nv = viewDown(canvas_->view(), l);
  if (viewAnim_.active) viewAnim_.from = viewDown(viewAnim_.from, l), viewAnim_.to = viewDown(viewAnim_.to, l);
  rootPath_.push_back(l);
  stale_ = true;
  rootLost_ = false;
  rebuild();
  if (rootLost_ || root() != l.id) return;  // (no node with an area after all: the rebuild fitted what is left)
  canvas_->setView(nv);
  ++stats_.reroots;
}

void ProjectPatchView::exitRoot() {
  RootLevel l = rootPath_.back();
  rootPath_.pop_back();
  const View v = canvas_->view();
  stale_ = true;
  rootLost_ = false;
  rebuild();
  // Where the level is drawn in the model it was left for (as that model has it now).
  for (const Node& n : patch_.nodes)
    if (n.circuit && !n.rootHost && n.device == l.id) {
      l.ox = n.areaOx, l.oy = n.areaOy, l.k = static_cast<double>(n.areaScale);
      break;
    }
  canvas_->setView(viewUp(v, l));
  if (viewAnim_.active) viewAnim_.from = viewUp(viewAnim_.from, l), viewAnim_.to = viewUp(viewAnim_.to, l);
  ++stats_.reroots;
}

void ProjectPatchView::rootCheck() {
  rootCheck_ = false;
  if (!shown() || morph_.active || !canvas_->scene() || canvas_->painting()) return;
  if (canvas_->drag() != ProjectCanvas::Drag::None) return;  // (a gesture holds model places: at the next move after it)
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  if (!(lw > 0.0) || !(lh > 0.0)) return;
  for (uint32_t guard = 0; guard < 4 * doc::kMaxGroupDepth + 4; ++guard) {
    const View v = canvas_->view();
    const double x0 = v.x, y0 = v.y, x1 = v.x + lw / v.zoom, y1 = v.y + lh / v.zoom;
    auto covers = [&](const Node& n) {
      return x0 >= static_cast<double>(n.areaX) && y0 >= static_cast<double>(n.areaY) && x1 <= static_cast<double>(n.areaX) + static_cast<double>(n.areaW) &&
             y1 <= static_cast<double>(n.areaY) + static_cast<double>(n.areaH);
    };
    if (patch_.rooted && !patch_.nodes.empty() && !covers(patch_.nodes[0])) {
      exitRoot();
      continue;
    }
    if (viewAnim_.active && animTarget_.on && animTarget_.inProject()) break;  // IS.5: on its way out, or past it
    // The outermost area that covers the canvas (one level a step).
    uint32_t into = kNone;
    for (uint32_t i = 0; i < patch_.nodes.size(); ++i) {
      const Node& n = patch_.nodes[i];
      if (!n.circuit || n.rootHost || n.folded || !(n.areaScale > 0.0f) || !covers(n)) continue;
      if (into == kNone || n.areaW > patch_.nodes[into].areaW) into = i;
    }
    if (into == kNone) break;
    const size_t depth = rootPath_.size();
    enterRoot(into);
    if (rootPath_.size() <= depth) break;  // (it could not be rooted)
  }
}

double ProjectPatchView::zoomCapAt(ui::Vec2 device) const {
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  const graph::Point2 w = canvas_->toWorld(device);
  // Inside an area there is an interior to go into: far enough that it covers the canvas (the view roots there and
  // the zoom is relative to it from then on) — twice that, so a pointer off its middle still gets there.
  uint32_t at = kNone;
  for (uint32_t i = 0; i < patch_.nodes.size(); ++i) {
    const Node& n = patch_.nodes[i];
    if (!n.circuit || n.rootHost || n.folded) continue;
    if (w.x < n.areaX || w.x > n.areaX + n.areaW || w.y < n.areaY || w.y > n.areaY + n.areaH) continue;
    if (at == kNone || n.areaW > patch_.nodes[at].areaW) at = i;
  }
  if (at == kNone) return kLeafZoom;
  // The zoom at which that area covers the canvas with the point under the pointer staying where it is (a hair more).
  const Node& n = patch_.nodes[at];
  const ui::IRect r = canvas_->rect();
  const double us = tree() ? static_cast<double>(tree()->scale()) : 1.0;
  const double lx = (static_cast<double>(device.x) - r.x) / us, ly = (static_cast<double>(device.y) - r.y) / us;
  const View v = canvas_->view();
  const double wx = v.x + lx / v.zoom, wy = v.y + ly / v.zoom;
  auto need = [](double screen, double world) { return screen <= 0.0 ? 0.0 : screen / std::max(world, 1e-30); };
  const double z = std::max({need(lx, wx - n.areaX), need(lw - lx, static_cast<double>(n.areaX) + n.areaW - wx), need(ly, wy - n.areaY),
                             need(lh - ly, static_cast<double>(n.areaY) + n.areaH - wy)});
  return std::max(kLeafZoom, std::min(1.02 * z, kRootZoomMax));
}

uint32_t ProjectPatchView::containerNode() const {
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  // The innermost area that takes at least half of the canvas (the root's always does).
  const View v = canvas_->view();
  const double x0 = v.x, y0 = v.y, x1 = v.x + lw / v.zoom, y1 = v.y + lh / v.zoom;
  uint32_t at = kNone;
  for (uint32_t i = 0; i < patch_.nodes.size(); ++i) {  // (an area's blocks come after its module: the last is the innermost)
    const Node& n = patch_.nodes[i];
    if (!n.circuit || n.folded) continue;
    const double w = std::min(x1, static_cast<double>(n.areaX) + n.areaW) - std::max(x0, static_cast<double>(n.areaX));
    const double h = std::min(y1, static_cast<double>(n.areaY) + n.areaH) - std::max(y0, static_cast<double>(n.areaY));
    if (n.rootHost || (w > 0.0 && h > 0.0 && w * h >= 0.5 * (x1 - x0) * (y1 - y0))) at = i;
  }
  return at;
}

bool ProjectPatchView::animTargetView(View& to) const {
  double lw = 0.0, lh = 0.0;
  canvasSize(*this, lw, lh);
  if (!(lw > 0.0) || !(lh > 0.0)) return false;
  if (animTarget_.inProject()) return projectTargetView(to);  // IS.5
  const size_t n = rootPath_.size();
  if (animTarget_.group.valid()) {
    for (size_t j = 0; j < n; ++j)
      if (rootPath_[j].id == animTarget_.group) {  // a level of the path: its area in its own frame, down to this one
        const RootLevel& l = rootPath_[j];
        View v = fitInto(lw, lh, l.ax, l.ay, l.aw, l.ah, kInteriorMargin, 1e300);
        for (size_t i = j + 1; i < n; ++i) v = viewDown(v, rootPath_[i]);
        to = v;
        return true;
      }
    for (const Node& nd : patch_.nodes)
      if (nd.circuit && !nd.rootHost && nd.device == animTarget_.group) {
        to = fitInto(lw, lh, nd.areaX, nd.areaY, nd.areaW, nd.areaH, kInteriorMargin, 1e300);
        return true;
      }
    return false;
  }
  if (!animTarget_.frame.valid()) return false;
  // The project's frame, on a module there.
  const double top = static_cast<double>(rulerInset()) / (tree() ? static_cast<double>(tree()->scale()) : 1.0);
  auto frame = [&](double x, double y, double w, double h) {
    View v = fitInto(lw, std::max(1.0, lh - top), x, y, w, h, 0.12, 1.5);
    v.y -= top / v.zoom;
    return v;
  };
  if (n == 0) {
    for (const Node& nd : patch_.nodes)
      if (nd.kind == NodeKind::Device && nd.device == animTarget_.frame) {
        to = frame(nd.x, nd.y, nd.w, nd.h);
        return true;
      }
    return false;
  }
  if (rootPath_[0].id != animTarget_.frame) return false;
  View v = frame(rootPath_[0].hx, rootPath_[0].hy, rootPath_[0].hw, rootPath_[0].hh);
  for (size_t i = 0; i < n; ++i) v = viewDown(v, rootPath_[i]);
  to = v;
  return true;
}

bool ProjectPatchView::goTo(AnimTarget t, bool animate) {
  animTarget_ = t;
  animTarget_.on = true;
  View to;
  if (!animTargetView(to)) {
    animTarget_ = {};
    return false;
  }
  if (animate) {
    viewAnim_.active = true;
    viewAnim_.start = -1.0;
    viewAnim_.from = canvas_->view();
    viewAnim_.to = to;
    requestFrame();
    return true;
  }
  // At once: there, then the roots; from the frame it ends in the target is exact (a level entered long ago was
  // remembered where it was then).
  viewAnim_.active = false;
  for (int pass = 0; pass < 3; ++pass) {
    canvas_->setView(to);
    rootCheck();
    View again;
    if (!animTargetView(again) || again == to) break;
    to = again;
  }
  animTarget_ = {};
  return true;
}

bool ProjectPatchView::enterInterior(doc::DeviceId group, bool animate) {
  sync();
  AnimTarget t;
  t.group = group;
  return goTo(t, animate);
}

bool ProjectPatchView::leaveInterior(bool animate) {
  sync();
  const uint32_t c = containerNode();
  AnimTarget t;
  if (c != kNone && !patch_.nodes[c].rootHost) {
    const uint32_t up = patch_.nodes[c].capsule;
    if (up < patch_.nodes.size() && patch_.nodes[up].circuit) t.group = patch_.nodes[up].device;  // the area it is drawn in
    else t.frame = patch_.nodes[c].device;                                                          // in the project: its module
    return goTo(t, animate);
  }
  if (rootPath_.empty()) return false;
  if (rootPath_.size() >= 2) t.group = rootPath_[rootPath_.size() - 2].id;
  else t.frame = rootPath_[0].id;
  return goTo(t, animate);
}

std::vector<ProjectPatchView::Crumb> ProjectPatchView::crumbs() const {
  std::vector<Crumb> out;
  const doc::Snapshot& snap = ctx_.doc();
  if (!snap) return out;
  std::vector<doc::DeviceId> chain;
  for (const RootLevel& l : rootPath_) chain.push_back(l.id);
  std::vector<doc::DeviceId> inner;
  for (uint32_t c = containerNode(); c < patch_.nodes.size() && patch_.nodes[c].circuit && !patch_.nodes[c].rootHost; c = patch_.nodes[c].capsule)
    inner.push_back(patch_.nodes[c].device);
  chain.insert(chain.end(), inner.rbegin(), inner.rend());
  if (chain.empty()) return out;
  const doc::DeviceLoc top = doc::findDevice(*snap, chain.front());
  out.push_back({top.track != nullptr ? top.track->name : std::string("Project"), {}, chain.front()});
  for (const doc::DeviceId id : chain) {
    const doc::Device* d = doc::findDevice(*snap, id).device;
    out.push_back({d != nullptr && !d->name.empty() ? d->name : std::string("Group"), id, {}});
  }
  return out;
}

// ---- the container path on the canvas ---------------------------------------------------------------------------------

void ProjectCanvas::paintCrumbs(ui::PaintContext& ctx) {
  crumbRects_.clear();
  if (view_.wholeSong()) return;  // IS.5: the path bar over the canvas has it
  if (ctx.res.uiFonts == nullptr || ctx.res.text == nullptr || ctx.res.theme == nullptr || paintLayer() != 0) return;
  const std::vector<ProjectPatchView::Crumb> cs = view_.crumbs();
  if (cs.empty()) return;
  const ui::Theme& th = *ctx.res.theme;
  ui::DrawList& dl = ctx.dl;
  const float us = ctx.scale.factor;
  const ui::FontId font = ctx.res.uiFonts->small;
  const auto px = static_cast<int32_t>(ctx.res.text->metrics(font).pixelSize);
  const float pad = std::round(8.0f * us), sep = std::round(14.0f * us), h = static_cast<float>(px) + std::round(10.0f * us);
  const ui::Widget* ruler = view_.ruler();
  const float x0 = static_cast<float>(rect().x) + std::round(8.0f * us);
  const float y0 = static_cast<float>(rect().y) + std::round(8.0f * us) + (ruler != nullptr && ruler->visible() ? static_cast<float>(ruler->rect().h) : 0.0f);
  std::vector<ui::TextRun> runs;
  float w = pad;
  for (const ProjectPatchView::Crumb& c : cs) {
    runs.push_back(ctx.res.text->shapeTruncated(font, c.name, static_cast<int32_t>(std::round(160.0f * us))));
    w += static_cast<float>(runs.back().advance) + sep;
  }
  w += pad - sep;
  const ui::Rect plate{x0, y0, x0 + w, y0 + h};
  dl.addRoundedRectFilled(plate, std::round(5.0f * us), ui::withAlpha(th.face.body, 235));
  dl.addRoundedRectStroke(plate, std::round(5.0f * us), th.face.frame, 1.0f);
  const auto base = static_cast<float>(paint::capCentredBaseline(static_cast<int32_t>(y0), static_cast<int32_t>(h), static_cast<uint32_t>(px)));
  float x = x0 + pad;
  for (size_t i = 0; i < cs.size(); ++i) {
    const auto adv = static_cast<float>(runs[i].advance);
    const bool last = i + 1 == cs.size();
    ui::TextSystem::drawRun(dl, runs[i], {x, base}, last ? th.circuit.symbolText : th.circuit.pinText);
    crumbRects_.push_back({x - sep * 0.5f, y0, x + adv + sep * 0.5f, y0 + h});
    if (!last) {  // a chevron between two levels
      const float cx = x + adv + sep * 0.5f, cy = y0 + h * 0.5f, a = std::round(3.0f * us);
      dl.addTriangleFilled({cx - a * 0.5f, cy - a}, {cx + a * 0.5f, cy}, {cx - a * 0.5f, cy + a}, th.circuit.pinText);
    }
    x += adv + sep;
  }
}

int32_t ProjectCanvas::crumbAt(ui::Vec2 d) const noexcept {
  for (size_t i = 0; i + 1 < crumbRects_.size(); ++i)  // (the last is where the view is: no press)
    if (d.x >= crumbRects_[i].x0 && d.x < crumbRects_[i].x1 && d.y >= crumbRects_[i].y0 && d.y < crumbRects_[i].y1) return static_cast<int32_t>(i);
  return -1;
}

bool ProjectPatchView::goToCrumb(size_t i, bool animate) {
  const std::vector<Crumb> c = crumbs();
  if (i >= c.size()) return false;
  AnimTarget t;
  t.group = c[i].group;
  t.frame = c[i].frame;
  return goTo(t, animate);
}

}  // namespace pq::views::project_patch
