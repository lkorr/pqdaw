// PR.2: tethers from floating windows to what they show (pq/views/shell/tethers.h).

#include "pq/views/shell/tethers.h"

#include <algorithm>
#include <cmath>

#include "pq/ui/color.h"
#include "pq/ui/theme.h"
#include "pq/views/shell/shell.h"

namespace pq::views {

using namespace pq::ui;

namespace {

bool emptyRect(const Rect& r) noexcept { return !(r.x1 > r.x0) || !(r.y1 > r.y0); }
Vec2 clampTo(Vec2 p, const Rect& r) noexcept { return {std::clamp(p.x, r.x0, r.x1), std::clamp(p.y, r.y0, r.y1)}; }
bool inside(Vec2 p, const Rect& r) noexcept { return p.x >= r.x0 && p.x <= r.x1 && p.y >= r.y0 && p.y <= r.y1; }

}  // namespace

std::optional<TetherPath> tetherPath(const Rect& window, const Rect& target, const Rect& visible) {
  if (emptyRect(window) || (!(target.x1 >= target.x0) || !(target.y1 >= target.y0)) || (target.x1 == target.x0 && target.y1 == target.y0))
    return std::nullopt;
  TetherPath p;
  Rect t = target;
  if (!emptyRect(visible)) {
    const Rect in{std::max(target.x0, visible.x0), std::max(target.y0, visible.y0), std::min(target.x1, visible.x1),
                  std::min(target.y1, visible.y1)};
    if (emptyRect(in)) {
      // Off screen: to the visible area's border, towards the target, with an arrow.
      const Vec2 c{0.5f * (target.x0 + target.x1), 0.5f * (target.y0 + target.y1)};
      const Vec2 e = clampTo(c, visible);
      const float dx = c.x - e.x, dy = c.y - e.y, len = std::sqrt(dx * dx + dy * dy);
      if (!(len > 0.0f)) return std::nullopt;
      p.arrow = true;
      p.dir = {dx / len, dy / len};
      t = {e.x, e.y, e.x, e.y};
    } else {
      t = in;
    }
  }
  Vec2 tc{0.5f * (t.x0 + t.x1), 0.5f * (t.y0 + t.y1)};
  bool partial = false;
  if (inside(tc, window)) {
    // Partly under the window (a track's whole lane): to the biggest part of it beside the window; wholly: none.
    if (p.arrow) return std::nullopt;
    const Rect parts[4] = {{t.x0, t.y0, std::min(t.x1, window.x0), t.y1}, {std::max(t.x0, window.x1), t.y0, t.x1, t.y1},
                           {t.x0, t.y0, t.x1, std::min(t.y1, window.y0)}, {t.x0, std::max(t.y0, window.y1), t.x1, t.y1}};
    float best = 0.0f;
    for (const Rect& r : parts)
      if (!emptyRect(r) && r.width() * r.height() > best) best = r.width() * r.height(), t = r;
    if (!(best > 0.0f)) return std::nullopt;
    tc = {0.5f * (t.x0 + t.x1), 0.5f * (t.y0 + t.y1)};
    partial = true;  // (its nearest point touches the window: the tether lands in the part's middle)
  }
  p.a = clampTo(tc, window);
  p.b = partial ? tc : clampTo(p.a, t);
  const float dx = p.b.x - p.a.x, dy = p.b.y - p.a.y;
  if (dx * dx + dy * dy < 16.0f) return std::nullopt;
  // Whole device px: a path that did not move compares equal (no damage).
  p.a = {std::round(p.a.x), std::round(p.a.y)};
  p.b = {std::round(p.b.x), std::round(p.b.y)};
  return p;
}

TetherLayer::TetherLayer(ViewContext& ctx) : Widget("tethers"), ctx_(ctx) {
  setHittable(false);
  docSub_ = ctx_.subscribe([this](const doc::StoreEvent&) { update(); });
  viewSub_ = ctx_.observe([this](uint32_t bits) {
    if (bits & (view_change::kTimeWindow | view_change::kDetailClip | view_change::kLayout | view_change::kPrefs)) update();
  });
}

TetherLayer::~TetherLayer() {
  if (observing_) observing_->removeObserver(this);
}

void TetherLayer::observe() {
  if (tree() == observing_) return;
  if (observing_) observing_->removeObserver(this);
  observing_ = tree();
  if (observing_) observing_->addObserver(this);
}

void TetherLayer::addSource(Source s) {
  sources_.push_back(std::move(s));
  observe();
  update();
}

void TetherLayer::damage(const TetherPath& p) {
  UiTree* t = tree();
  if (t == nullptr) return;
  const float m = std::ceil(t->scale() * (kArrow + kDotRadius)) + 2.0f;
  t->damage().add({std::min(p.a.x, p.b.x) - m, std::min(p.a.y, p.b.y) - m, std::max(p.a.x, p.b.x) + m, std::max(p.a.y, p.b.y) + m});
}

void TetherLayer::update() {
  if (sources_.empty()) return;
  specs_.clear();
  for (const Source& s : sources_) s(specs_);
  next_.clear();
  for (const Spec& s : specs_)
    if (const std::optional<TetherPath> p = tetherPath(s.window, s.target, s.visible)) next_.push_back(*p);
  if (next_ == paths_) return;
  ++changes_;
  for (const TetherPath& p : paths_) damage(p);
  paths_.swap(next_);
  for (const TetherPath& p : paths_) damage(p);
}

void TetherLayer::paint(PaintContext& ctx) {
  if (paths_.empty()) return;
  const Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  const float sc = ctx.scale.factor;
  const float step = std::max(2.0f, std::round(kDotStep * sc)), rad = std::max(0.75f, kDotRadius * sc), arrow = kArrow * sc;
  const Rgba dot = mulAlpha(th->circuit.wireNotes, kAlpha);
  const Rgba head = mulAlpha(th->circuit.wireNotes, std::min(1.0f, 2.0f * kAlpha));
  const Rect clip = ctx.clip.toRect();
  for (const TetherPath& p : paths_) {
    const float m = arrow + rad;
    if (std::max(p.a.x, p.b.x) + m < clip.x0 || std::min(p.a.x, p.b.x) - m > clip.x1 || std::max(p.a.y, p.b.y) + m < clip.y0 ||
        std::min(p.a.y, p.b.y) - m > clip.y1)
      continue;
    const float dx = p.b.x - p.a.x, dy = p.b.y - p.a.y, len = std::sqrt(dx * dx + dy * dy);
    if (!(len > 0.0f)) continue;
    const float ux = dx / len, uy = dy / len;
    // Dots from the target end back (the window's end is under the window's edge), only those inside the clip.
    const auto n = static_cast<int32_t>(len / step);
    for (int32_t i = 0; i <= n; ++i) {
      const Vec2 c{p.b.x - ux * step * static_cast<float>(i), p.b.y - uy * step * static_cast<float>(i)};
      if (c.x + rad < clip.x0 || c.x - rad > clip.x1 || c.y + rad < clip.y0 || c.y - rad > clip.y1) continue;
      ctx.dl.addCircleFilled(c, rad, dot);
    }
    if (p.arrow) {
      // A small arrowhead at the border, pointing to where the target is.
      const Vec2 tip{p.b.x, p.b.y};
      const Vec2 base{tip.x - p.dir.x * arrow, tip.y - p.dir.y * arrow};
      const Vec2 nrm{-p.dir.y * arrow * 0.5f, p.dir.x * arrow * 0.5f};
      ctx.dl.addTriangleFilled(tip, {base.x + nrm.x, base.y + nrm.y}, {base.x - nrm.x, base.y - nrm.y}, head);
    } else {
      ctx.dl.addCircleFilled(p.b, 2.0f * rad, head);  // where it lands on the clip
    }
  }
}

TetherLayer& tetherLayer(Shell& shell) {
  Widget& slot = shell.slot(ShellSlot::Cables);
  if (auto* l = dynamic_cast<TetherLayer*>(slot.find("tethers"))) return *l;
  return slot.add<TetherLayer>(shell.context());
}

}  // namespace pq::views
