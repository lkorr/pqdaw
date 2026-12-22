// GR.7: the shared groove editor (groove_editor.h).

#include "groove_editor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

#include "pq/ui/lines.h"
#include "pq/ui/theme.h"

namespace pq::views::groove {

using ui::IRect;
using ui::Rgba;
using ui::Vec2;

// ---- fractional warp lookups --------------------------------------------------------------------------------------

double warpFwdReal(const TimeWarp& w, double x, WarpCursor& c) noexcept {
  if (w.identity() || !std::isfinite(x)) return x;
  const double fl = std::floor(x);
  if (fl < -4.0e18 || fl > 4.0e18) return x;
  const Ticks xi = static_cast<Ticks>(fl);
  const Ticks yi = w.fwd(xi, c);
  // fwd(xi) lies in the y range of xi's own segment (the map is strictly increasing on every segment), so the piece
  // segmentAtY finds there is the one holding xi.
  const WarpSegment s = w.segmentAtY(yi, c);
  if (s.identity()) return x;
  return static_cast<double>(s.y0) + (x - static_cast<double>(s.x0)) * static_cast<double>(s.dy) / static_cast<double>(s.dx);
}

double warpInvReal(const TimeWarp& w, double y, WarpCursor& c) noexcept {
  if (w.identity() || !std::isfinite(y)) return y;
  const double fl = std::floor(y);
  if (fl < -4.0e18 || fl > 4.0e18) return y;
  const WarpSegment s = w.segmentAtY(static_cast<Ticks>(fl), c);
  if (s.identity()) return y;
  return static_cast<double>(s.x0) + (y - static_cast<double>(s.y0)) * static_cast<double>(s.dx) / static_cast<double>(s.dy);
}

// ---- snap targets -------------------------------------------------------------------------------------------------

std::span<const double> simpleFractions() noexcept {
  // Every reduced p/q in (0, 1) for q = 2, 3, 4, 6, 8, 12, 16, in that order (simplest first: a drag takes the first
  // within reach, so 2/3 wins over a 16th next to it). Built once; immutable after.
  static const std::vector<double> fr = [] {  // lint-static-ok: immutable after its first use (UI thread)
    std::vector<double> v;
    for (const int q : {2, 3, 4, 6, 8, 12, 16})
      for (int p = 1; p < q; ++p)
        if (std::gcd(p, q) == 1) v.push_back(static_cast<double>(p) / static_cast<double>(q));
    return v;
  }();
  return fr;
}

// ---- the editor ---------------------------------------------------------------------------------------------------

void GrooveEditor::setGroove(const doc::Groove& g) {
  if (g == groove_) return;
  groove_ = doc::normalizeGroove(g);
  doc::grooveNodes(groove_, nodes_);
}

doc::GrooveNode GrooveEditor::nodeAt(int i) const noexcept {
  const std::span<const doc::GrooveNode> nd = nodes();
  if (i < 0) return {0, 0};
  if (static_cast<size_t>(i) >= nd.size()) return {groove().period, groove().period};
  return nd[static_cast<size_t>(i)];
}

double GrooveEditor::nodePhase(int node) const noexcept {
  const std::span<const doc::GrooveNode> nd = nodes();
  const Ticks P = groove().period;
  if (node < 0 || static_cast<size_t>(node) >= nd.size() || P <= 0) return 0.0;
  return static_cast<double>(nd[static_cast<size_t>(node)].src) / static_cast<double>(P);
}

float GrooveEditor::nodeX(Ticks cycleStart, int node) const noexcept {
  return axis_.xOf(static_cast<double>(cycleStart + nodeAt(node).dst));
}

float GrooveEditor::phaseY(double phase, const IRect& rect) const noexcept {
  const float pad = std::round(pad_ * scale_);
  const float h = std::max(1.0f, static_cast<float>(rect.h) - 2.0f * pad);
  return static_cast<float>(rect.bottom()) - pad - h * static_cast<float>(std::clamp(phase, 0.0, 1.0));
}

template <class F>
void GrooveEditor::forCycles(float xa, float xb, F&& f) const {
  const Ticks P = groove().period;
  if (P < 2 || axis_.pxPerTick <= 0.0) return;
  const double ta = axis_.tickAt(xa), tb = axis_.tickAt(xb);
  for (const CycleRange& r : ranges_) {
    // First whole cycle at or after begin, cycles while they end at or before end.
    const Ticks off = r.begin - r.origin;
    Ticks k = off >= 0 ? (off + P - 1) / P : -((-off) / P);
    Ticks cs = r.origin + k * P;
    // Skip to the view.
    if (static_cast<double>(cs + P) < ta) {
      const Ticks skip = static_cast<Ticks>(std::floor((ta - static_cast<double>(cs)) / static_cast<double>(P))) - 1;
      if (skip > 0) cs += skip * P;
    }
    for (; cs + P <= r.end; cs += P) {
      if (static_cast<double>(cs) > tb) break;
      if (static_cast<double>(cs + P) < ta) continue;
      f(cs);
    }
  }
}

void GrooveEditor::paint(ui::DrawList& dl, const ui::Theme& th, Rgba accent, const IRect& rect, const IRect& vis, Look look) const {
  const doc::Groove& g = groove();
  if (g.period < 2 || vis.empty()) return;
  const float sc = scale_;
  const float xa = static_cast<float>(vis.x) - 8.0f * sc, xb = static_cast<float>(vis.right()) + 8.0f * sc;
  const float top = static_cast<float>(rect.y), bottom = static_cast<float>(rect.bottom());
  const float y0 = phaseY(0.0, rect), y1 = phaseY(1.0, rect);
  const float thin = std::max(1.0f, std::round(sc));
  const float line = std::max(1.0f, 1.5f * sc);
  const float dot = std::max(2.5f, 3.0f * sc);
  const std::span<const doc::GrooveNode> nodes = this->nodes();
  const size_t n = nodes.size();
  const double P = static_cast<double>(g.period);
  const bool blended = g.amount < 1.0f;
  // The nodes the clip plays at with amount < 1 (as WarpPool::addCycle: rounded, then forced monotone).
  const bool lane = look == Look::Lane;
  std::vector<Ticks>& eff = eff_;
  if (blended) {
    eff.resize(n);
    for (size_t i = 0; i < n; ++i) {
      const double s = static_cast<double>(nodes[i].src), d = static_cast<double>(nodes[i].dst);
      eff[i] = static_cast<Ticks>(std::llround(s + static_cast<double>(g.amount) * (d - s)));
    }
    for (size_t i = 0; i < n; ++i) eff[i] = std::clamp<Ticks>(eff[i], (i ? eff[i - 1] : 0) + 1, g.period - static_cast<Ticks>(n - i));
  }
  std::vector<Vec2>& pts = pts_;
  pts.clear();
  pts.reserve(n + 2);
  const Rgba edgeCol = th.grid.bar;
  const Rgba diagCol = lane ? ui::mulAlpha(th.text.disabled, 0.55f) : ui::mulAlpha(th.text.primary, 0.45f);
  const Rgba dropCol = ui::mulAlpha(accent, 0.35f);
  const Rgba effCol = ui::mulAlpha(accent, 0.45f);
  const Rgba divCol = th.grid.beat;  // GR.11: the division lines (the grid's beat lines: faint), under everything else
  forCycles(xa, xb, [&](Ticks cs) {
    const float cx0 = axis_.xOf(static_cast<double>(cs)), cx1 = axis_.xOf(static_cast<double>(cs) + P);
    // GR.11: a faint horizontal line at each division's phase (every node's src / period) across the cycle, so a node
    // sits on its line's crossing with the diagonal while straight.
    for (size_t i = 0; lane && i < n; ++i) {
      const float y = std::round(phaseY(static_cast<double>(nodes[i].src) / P, rect));
      dl.addRectFilled(ui::Rect{std::round(cx0), y, std::round(cx1), y + thin}, divCol);
    }
    // Cycle edges (the overlay: the accent, faint, so they read over any clip colour).
    const Rgba ec = lane ? edgeCol : ui::mulAlpha(accent, 0.3f);
    dl.addRectFilled(ui::Rect{std::round(cx0), top, std::round(cx0) + thin, bottom}, ec);
    dl.addRectFilled(ui::Rect{std::round(cx1), top, std::round(cx1) + thin, bottom}, ec);
    // Identity diagonal.
    const Vec2 diag[2] = {{cx0, y0}, {cx1, y1}};
    ui::smoothPolyline(dl, diag, 2, diagCol, thin);
    // Drop lines: each node up to the rect's top (towards the notes).
    for (size_t i = 0; lane && i < n; ++i) {
      const float x = std::round(axis_.xOf(static_cast<double>(cs + nodes[i].dst)));
      const float y = phaseY(static_cast<double>(nodes[i].src) / P, rect);
      dl.addRectFilled(ui::Rect{x, top, x + thin, y}, dropCol);
    }
    // What plays with amount < 1.
    if (blended) {
      pts.clear();
      pts.push_back({cx0, y0});
      for (size_t i = 0; i < n; ++i)
        pts.push_back({axis_.xOf(static_cast<double>(cs + eff[i])), phaseY(static_cast<double>(nodes[i].src) / P, rect)});
      pts.push_back({cx1, y1});
      ui::strokePolyline(dl, pts, effCol, thin);
    }
    // The warped polyline.
    pts.clear();
    pts.push_back({cx0, y0});
    for (size_t i = 0; i < n; ++i)
      pts.push_back({axis_.xOf(static_cast<double>(cs + nodes[i].dst)), phaseY(static_cast<double>(nodes[i].src) / P, rect)});
    pts.push_back({cx1, y1});
    ui::strokePolyline(dl, pts, accent, line);
    // Node dots (the dragged / hovered one ringed).
    for (size_t i = 0; look != Look::Curve && i < n; ++i) {
      const Vec2 c{axis_.xOf(static_cast<double>(cs + nodes[i].dst)), phaseY(static_cast<double>(nodes[i].src) / P, rect)};
      const bool hot = (drag_ && grab_.node == static_cast<int>(i)) || (!drag_ && hover_.node == static_cast<int>(i) && hover_.cycleStart == cs);
      if (hot) dl.addCircleStroke(c, dot + 2.5f * sc, th.text.primary, thin);
      dl.addCircleFilled(c, dot, accent);
      dl.addCircleFilled(c, std::max(1.0f, dot - 1.5f * sc), (drag_ && grab_.node == static_cast<int>(i)) ? th.text.primary : th.surface.panel);
    }
  });
}

void GrooveEditor::paintDropLines(ui::DrawList& dl, Rgba accent, const IRect& rect, const IRect& vis) const {
  const doc::Groove& g = groove();
  const std::span<const doc::GrooveNode> nodes = this->nodes();
  if (g.period < 2 || nodes.empty() || vis.empty()) return;
  const float thin = std::max(1.0f, std::round(scale_));
  const Rgba col = ui::mulAlpha(accent, 0.22f);
  const float y0 = static_cast<float>(vis.y), y1 = static_cast<float>(vis.bottom());
  (void)rect;
  forCycles(static_cast<float>(vis.x) - 2.0f, static_cast<float>(vis.right()) + 2.0f, [&](Ticks cs) {
    for (const doc::GrooveNode& nd : nodes) {
      const float x = std::round(axis_.xOf(static_cast<double>(cs + nd.dst)));
      if (x < static_cast<float>(vis.x) - 1.0f || x > static_cast<float>(vis.right())) continue;
      dl.addRectFilled(ui::Rect{x, y0, x + thin, y1}, col);
    }
  });
}

GrooveEditor::Hit GrooveEditor::hitTest(Vec2 p, const IRect& rect) const {
  Hit best;
  const doc::Groove& g = groove();
  const std::span<const doc::GrooveNode> nodes = this->nodes();
  if (g.period < 2 || nodes.empty()) return best;
  const float reach = kHitPx * scale_;
  float bestD = reach * reach;
  const double P = static_cast<double>(g.period);
  forCycles(p.x - reach, p.x + reach, [&](Ticks cs) {
    for (size_t i = 0; i < nodes.size(); ++i) {
      const float dx = axis_.xOf(static_cast<double>(cs + nodes[i].dst)) - p.x;
      const float dy = phaseY(static_cast<double>(nodes[i].src) / P, rect) - p.y;
      const float d = dx * dx + dy * dy;
      if (d <= bestD) {
        bestD = d;
        best = {static_cast<int>(i), cs};
      }
    }
  });
  return best;
}

bool GrooveEditor::beginDrag(const ui::PointerEvent& e, const IRect& rect) {
  const Hit h = hitTest(e.pos, rect);
  return h.valid() && beginDragAt(e, h, axis_.tickAt(e.pos.x) - static_cast<double>(h.cycleStart));
}

bool GrooveEditor::beginDragAt(const ui::PointerEvent& e, Hit h, double at) {
  if (!h.valid() || static_cast<size_t>(h.node) >= nodes_.size()) return false;
  tracker_.begin(e);
  drag_ = true;
  snapped_ = false;
  grab_ = h;
  proposal_ = groove_;
  proposalNodes_ = nodes_;
  reported_ = groove_;
  grabOffset_ = static_cast<double>(nodes_[static_cast<size_t>(h.node)].dst) - at;
  return true;
}

std::optional<doc::Groove> GrooveEditor::updateDrag(Vec2 p, ui::Mods mods) {
  return updateDragAt(p, axis_.tickAt(p.x) - static_cast<double>(grab_.cycleStart), axis_.pxPerTick, mods);
}

std::optional<doc::Groove> GrooveEditor::updateDragAt(Vec2 p, double at, double pxPerTick, ui::Mods mods) {
  if (!drag_) return std::nullopt;
  (void)tracker_.move(p, scale_);
  if (!tracker_.moved) return std::nullopt;
  const size_t k = static_cast<size_t>(grab_.node);
  const Ticks P = groove_.period;
  const Ticks lo = (k == 0 ? 0 : nodes_[k - 1].dst) + 1;
  const Ticks hi = (k + 1 < nodes_.size() ? nodes_[k + 1].dst : P) - 1;
  if (lo > hi) return std::nullopt;
  const double rel = at + grabOffset_;
  Ticks dst = static_cast<Ticks>(std::llround(rel));
  snapped_ = false;
  if (!(mods & ui::mod::kShift) && pxPerTick > 0.0) {
    const double reach = static_cast<double>(kSnapPx * scale_) / pxPerTick;  // ticks
    for (const double f : simpleFractions()) {  // the simplest within reach
      const double t = f * static_cast<double>(P);
      if (std::fabs(t - rel) <= reach) {
        dst = static_cast<Ticks>(std::llround(t));
        snapped_ = true;
        break;
      }
    }
  }
  dst = std::clamp(dst, lo, hi);
  proposal_ = doc::grooveSetNode(groove_, k, dst);  // GM.1: a hand offset from the generated position
  doc::grooveNodes(proposal_, proposalNodes_);
  if (proposal_ == reported_) return std::nullopt;
  reported_ = proposal_;
  return proposal_;
}

doc::Groove GrooveEditor::endDrag() {
  doc::Groove g = drag_ ? proposal_ : groove_;
  drag_ = false;
  tracker_.end();
  grab_ = {};
  return g;
}

void GrooveEditor::cancelDrag() noexcept {
  drag_ = false;
  tracker_.end();
  grab_ = {};
}

double GrooveEditor::draggedFraction() const noexcept {
  if (!drag_ || proposal_.period <= 0) return 0.0;
  return static_cast<double>(proposalNodes_[static_cast<size_t>(grab_.node)].dst) / static_cast<double>(proposal_.period);
}

bool GrooveEditor::setHover(Hit h) noexcept {
  if (h.node == hover_.node && h.cycleStart == hover_.cycleStart) return false;
  hover_ = h;
  return true;
}

}  // namespace pq::views::groove
