// PR.2 / TT.1: tethers from floating windows to what they show, as loose cables (pq/views/shell/tethers.h).

#include "pq/views/shell/tethers.h"

#include <algorithm>
#include <cmath>

#include "pq/ui/color.h"
#include "pq/ui/theme.h"
#include "pq/views/circuit/cable_paint.h"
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
  // BR22.A: overlapping it at all (its centre just outside: its nearest point is under the window too, no length left).
  if (inside(tc, window) || (!p.arrow && t.x0 < window.x1 && t.x1 > window.x0 && t.y0 < window.y1 && t.y1 > window.y0)) {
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
    // (kSelection: the circuit window's goes to the selected track; no layout pass comes with a click on a track)
    if (bits & (view_change::kTimeWindow | view_change::kDetailClip | view_change::kSelection | view_change::kLayout | view_change::kPrefs)) update();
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

void TetherLayer::damageBox(const circuit::CableSim::Box& b) {
  UiTree* t = tree();
  if (t == nullptr || !(b.x1 >= b.x0)) return;
  const float sc = scale_ > 0.0f ? scale_ : t->scale();
  const float m = std::ceil(circuit::hangingCablePad(std::max(1.0f, kTube * sc), sc) + kArrow * sc) + 2.0f;
  t->damage().add({b.x0 * sc - m, b.y0 * sc - m, b.x1 * sc + m, b.y1 * sc + m});
}

void TetherLayer::update() {
  if (sources_.empty()) return;
  specs_.clear();
  for (const Source& s : sources_) s(specs_);
  next_.clear();
  for (size_t i = 0; i < specs_.size(); ++i)
    if (std::optional<TetherPath> p = tetherPath(specs_[i].window, specs_[i].target, specs_[i].visible)) {
      p->key = specs_[i].key != 0 ? specs_[i].key : static_cast<uint64_t>(i) + 1;
      next_.push_back(*p);
    }
  const float sc = tree() != nullptr ? tree()->scale() : 1.0f;
  if (next_ == paths_ && sc == scale_) return;
  ++changes_;
  // The ropes in logical px (the circuit's world units at zoom 1: the same sag and swing). A new scale: placed afresh.
  if (sc != scale_) {
    for (uint32_t i = 0; i < sim_.size(); ++i) damageBox(sim_.bounds(i));
    const bool animated = sim_.animated();
    sim_ = circuit::CableSim{};
    sim_.setAnimated(animated);
    paths_.clear();
    scale_ = sc;
  }
  const float inv = 1.0f / scale_;
  bool sameKeys = next_.size() == paths_.size();
  for (size_t i = 0; sameKeys && i < next_.size(); ++i) sameKeys = next_[i].key == paths_[i].key;
  if (sameKeys) {
    // The same tethers: only the moved ones change (their ends move; animated, the rope swings).
    for (uint32_t i = 0; i < next_.size(); ++i) {
      if (next_[i] == paths_[i]) continue;
      const circuit::CableSim::Box before = sim_.bounds(i);
      sim_.setEnds(i, {next_[i].a.x * inv, next_[i].a.y * inv}, {next_[i].b.x * inv, next_[i].b.y * inv});
      damageBox(before);
      damageBox(sim_.bounds(i));
    }
  } else {
    // Tethers came or went: the set again (a kept key keeps its rope and swings to its new ends).
    oldBoxes_.clear();
    for (uint32_t i = 0; i < sim_.size(); ++i) oldBoxes_.push_back(sim_.bounds(i));
    simSpecs_.clear();
    for (const TetherPath& p : next_) {
      circuit::CableSim::Spec s;
      s.key = p.key;
      s.slack = kSlack;  // sag ∝ span (cableRestSolved: placed when an end moves)
      s.a = {p.a.x * inv, p.a.y * inv};
      s.b = {p.b.x * inv, p.b.y * inv};
      simSpecs_.push_back(s);
    }
    sim_.sync(simSpecs_);
    for (const circuit::CableSim::Box& b : oldBoxes_) damageBox(b);
    for (uint32_t i = 0; i < sim_.size(); ++i) damageBox(sim_.bounds(i));
  }
  paths_.swap(next_);
  if (sim_.awake()) requestFrame();
}

void TetherLayer::onFrame(double now) {
  if (!sim_.awake()) {
    simLast_ = -1.0;
    return;
  }
  const double dt = simLast_ < 0.0 ? circuit::kCableStep : now - simLast_;
  simLast_ = now;
  awake_.clear();
  for (uint32_t i = 0; i < sim_.size(); ++i)
    if (sim_.awake(i)) awake_.push_back(i);
  if (sim_.advance(dt))
    for (const uint32_t i : awake_) {
      const circuit::CableSim::Box &a = sim_.previousBounds(i), &b = sim_.bounds(i);
      damageBox({std::min(a.x0, b.x0), std::min(a.y0, b.y0), std::max(a.x1, b.x1), std::max(a.y1, b.y1)});
    }
  if (sim_.awake()) requestFrame();
  else simLast_ = -1.0;
}

void TetherLayer::paint(PaintContext& ctx) {
  if (paths_.empty() || sim_.size() != paths_.size()) return;
  const Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  const float sc = scale_ > 0.0f ? scale_ : ctx.scale.factor;
  const float w = std::max(1.0f, kTube * sc), arrow = kArrow * sc;
  const float pad = circuit::hangingCablePad(w, sc) + arrow;
  const Rgba col = th->circuit.wireNotes;
  const Rect clip = ctx.clip.toRect();
  for (uint32_t i = 0; i < paths_.size(); ++i) {
    const TetherPath& p = paths_[i];
    const circuit::CableSim::Box& bx = sim_.bounds(i);
    if (bx.x1 * sc + pad < clip.x0 || bx.x0 * sc - pad > clip.x1 || bx.y1 * sc + pad < clip.y0 || bx.y0 * sc - pad > clip.y1) continue;
    const std::span<const graph::Point2> P = sim_.points(i);
    dev_.clear();
    for (const graph::Point2 q : P) dev_.push_back({q.x * sc, q.y * sc});
    line_.clear();
    circuit::cableSpline(dev_.data(), static_cast<uint32_t>(dev_.size()), line_);
    circuit::HangingCableLook look;
    look.col = col;
    look.w = w;
    look.alpha = kAlpha;
    look.us = sc;
    look.plugB = !p.arrow;  // off screen: an arrow at the border instead
    circuit::paintHangingCable(ctx.dl, *th, line_, nrm_, look);
    if (p.arrow) {
      // The arrowhead at the border, pointing to where the target is.
      const Vec2 tip{p.b.x + p.dir.x * 0.5f * arrow, p.b.y + p.dir.y * 0.5f * arrow};
      const Vec2 base{tip.x - p.dir.x * arrow * 1.2f, tip.y - p.dir.y * arrow * 1.2f};
      const Vec2 nrm{-p.dir.y * arrow * 0.6f, p.dir.x * arrow * 0.6f};
      ctx.dl.addTriangleFilled(tip, {base.x + nrm.x, base.y + nrm.y}, {base.x - nrm.x, base.y - nrm.y},
                               mulAlpha(col, std::min(1.0f, 1.4f * kAlpha)));
    }
  }
}

TetherLayer& tetherLayer(Shell& shell) {
  Widget& slot = shell.slot(ShellSlot::Cables);
  if (auto* l = dynamic_cast<TetherLayer*>(slot.find("tethers"))) return *l;
  return slot.add<TetherLayer>(shell.context());
}

}  // namespace pq::views
