#include "pq/document/groove.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace pq::doc {

namespace {

std::vector<WarpNode> toWarp(const std::vector<GrooveNode>& nodes) {
  std::vector<WarpNode> w;
  w.reserve(nodes.size());
  for (const GrooveNode& n : nodes) w.push_back({n.src, n.dst});
  return w;
}

std::vector<GrooveNode> fromWarp(const std::vector<WarpNode>& nodes) {
  std::vector<GrooveNode> g;
  g.reserve(nodes.size());
  for (const WarpNode& n : nodes) g.push_back({n.src, n.dst});
  return g;
}

// round(num / den) to the nearest integer, ties up; den > 0.
Ticks roundDiv(Ticks num, Ticks den) {
  const Ticks a = 2 * num + den, b = 2 * den;
  const Ticks q = a / b;
  return (a % b != 0 && a < 0) ? q - 1 : q;
}

}  // namespace

Groove normalizeGroove(Groove g) {
  g.period = std::clamp<Ticks>(g.period, 0, kMaxGroovePeriod);
  g.amount = std::isnan(g.amount) ? 1.0f : std::clamp(g.amount, 0.0f, 1.0f);
  std::vector<WarpNode> w = toWarp(g.nodes);
  normalizeWarpNodes(g.period, w);
  g.nodes = fromWarp(w);
  return g;
}

bool grooveIsNormal(const Groove& g) { return normalizeGroove(g) == g; }

Groove grooveDivide(Ticks period, int64_t n) {
  Groove g;
  g.period = std::clamp<Ticks>(period, 0, kMaxGroovePeriod);
  if (g.period < 2) return normalizeGroove(std::move(g));
  n = std::clamp<int64_t>(n, 1, g.period);
  g.nodes.reserve(static_cast<std::size_t>(n - 1));
  for (int64_t k = 1; k < n; ++k) {
    const Ticks t = tupletPosition(0, g.period, n, k);
    g.nodes.push_back({t, t});
  }
  return normalizeGroove(std::move(g));
}

Groove grooveSwing(const Groove& in, double s) {
  Groove g = normalizeGroove(in);
  if (std::isnan(s)) return g;
  s = std::clamp(s, -1.0, 1.0);
  const std::size_t n = g.nodes.size();
  for (std::size_t i = 0; i < n; i += 2) {  // interior node i is position i + 1 (the start node is position 0)
    const GrooveNode prev = i == 0 ? GrooveNode{0, 0} : g.nodes[i - 1];
    const GrooveNode next = i + 1 < n ? g.nodes[i + 1] : GrooveNode{g.period, g.period};
    const double f = static_cast<double>(g.nodes[i].src - prev.src) / static_cast<double>(next.src - prev.src);
    const double f2 = s >= 0.0 ? f + s * (1.0 - f) : f + s * f;
    g.nodes[i].dst = prev.dst + static_cast<Ticks>(std::llround(f2 * static_cast<double>(next.dst - prev.dst)));
  }
  return normalizeGroove(std::move(g));
}

Groove grooveResample(const Groove& in, int64_t n) {
  const Groove g = normalizeGroove(in);
  Groove out = grooveDivide(g.period, n);
  out.amount = g.amount;
  // Walk the old piecewise-linear map (ends included) along the new, ascending positions.
  std::size_t k = 0;  // old segment: between node k − 1 (or the start) and node k (or the end)
  for (GrooveNode& node : out.nodes) {
    while (k < g.nodes.size() && g.nodes[k].src <= node.src) ++k;
    const GrooveNode a = k == 0 ? GrooveNode{0, 0} : g.nodes[k - 1];
    const GrooveNode b = k < g.nodes.size() ? g.nodes[k] : GrooveNode{g.period, g.period};
    node.dst = a.dst + roundDiv((node.src - a.src) * (b.dst - a.dst), b.src - a.src);  // products < period² ≤ 2^62
  }
  return normalizeGroove(std::move(out));
}

Groove grooveReset(const Groove& in) {
  Groove g = normalizeGroove(in);
  for (GrooveNode& n : g.nodes) n.dst = n.src;
  return g;
}

WarpCycleId addGrooveCycle(WarpPool& pool, const Groove& g) {
  const std::vector<WarpNode> w = toWarp(g.nodes);
  return pool.addCycle(g.period, w, std::isnan(g.amount) ? 1.0 : static_cast<double>(g.amount));
}

}  // namespace pq::doc
