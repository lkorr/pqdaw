#include "pq/document/groove.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <utility>

#include "pq/core/meter_grouping.h"

namespace pq::doc {

namespace {

float unitBipolar(float v) noexcept { return std::isnan(v) ? 0.0f : std::clamp(v, -1.0f, 1.0f); }

// Whether step j (0 … n − 1) of the MOS word is a large step (GL.2: `off` = grooveModeOffset of its mode).
bool isLarge(const GrooveMos& m, int32_t n, int32_t j, int32_t off) noexcept {
  return euclidOnset(static_cast<int64_t>(j) + off, m.nL, n);
}

// divide → MOS → swing (no offsets, not yet forced monotone) of a NORMAL groove into out[k].dst.
void generate(const Groove& g, std::vector<GrooveNode>& out) {
  const int32_t n = g.divisions;
  out.resize(static_cast<std::size_t>(n - 1));
  for (int32_t k = 1; k < n; ++k) {
    const Ticks t = tupletPosition(0, g.period, n, k);
    out[static_cast<std::size_t>(k - 1)] = {t, t};
  }
  if (g.mos.on() && g.hardness != 0.0f) {
    const double h = static_cast<double>(g.hardness);
    const double L = 1.0 + h, S = 1.0 - h;
    const double total = static_cast<double>(g.mos.nL) * L + static_cast<double>(g.mos.nS) * S;
    if (total > 0.0) {
      const int32_t off = grooveModeOffset(g.mos, g.mos.rotation);
      double acc = 0.0;
      for (int32_t k = 1; k < n; ++k) {
        acc += isLarge(g.mos, n, k - 1, off) ? L : S;
        out[static_cast<std::size_t>(k - 1)].dst = static_cast<Ticks>(std::llround(static_cast<double>(g.period) * acc / total));
      }
    }
  }
  if (g.swing != 0.0f) {
    const double s = static_cast<double>(g.swing);
    const std::size_t m = out.size();
    for (std::size_t i = 0; i < m; i += 2) {  // node i is division i + 1: the odd ones
      const Ticks prev = i == 0 ? 0 : out[i - 1].dst;
      const Ticks next = i + 1 < m ? out[i + 1].dst : g.period;
      if (next <= prev) continue;
      const double f = static_cast<double>(out[i].dst - prev) / static_cast<double>(next - prev);
      const double f2 = s >= 0.0 ? f + s * (1.0 - f) : f + s * f;
      out[i].dst = prev + static_cast<Ticks>(std::llround(f2 * static_cast<double>(next - prev)));
    }
  }
}

// dst strictly increasing with ≥ 1 tick after 0 and before the period (pq::normalizeWarpNodes's rule).
void forceMonotone(Ticks period, std::vector<GrooveNode>& nodes) {
  Ticks prev = 0;
  for (GrooveNode& n : nodes) prev = n.dst = std::max(n.dst, prev + 1);
  Ticks next = period;
  for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) next = it->dst = std::min(it->dst, next - 1);
}

void derive(const Groove& g, bool withOffsets, std::vector<GrooveNode>& out) {  // g normal
  if (g.period < 2 || g.divisions < 2) {
    out.clear();
    return;
  }
  generate(g, out);
  if (withOffsets && g.offsets.size() == out.size()) {
    forceMonotone(g.period, out);  // an offset is measured from the generated node as it plays
    for (std::size_t i = 0; i < out.size(); ++i) out[i].dst += g.offsets[i];
  }
  forceMonotone(g.period, out);
}

}  // namespace

int32_t grooveModeCount(GrooveMos m) noexcept {
  if (m.nL < 1 || m.nS < 1) return 1;
  const int32_t n = m.nL + m.nS;
  return n / std::gcd(m.nL, n);
}

int32_t grooveModeOffset(GrooveMos m, int32_t mode) noexcept {
  if (m.nL < 1 || m.nS < 1) return 0;
  const int32_t n = std::min(m.nL + m.nS, kMaxGrooveDivisions), count = grooveModeCount(m);
  // Brightness of the rotation by r steps: the sum over its prefixes of their L counts (a brighter mode has its L steps
  // earlier; the modes of a MOS are totally ordered by it). Sorted brightest first; ties (none for distinct rotations of
  // a MOS) by r.
  std::array<std::pair<int32_t, int32_t>, kMaxGrooveDivisions> order{};
  for (int32_t r = 0; r < count; ++r) {
    int32_t ls = 0, score = 0;
    for (int32_t j = 0; j < n; ++j) score += ls += euclidOnset(static_cast<int64_t>(j) + r, m.nL, n) ? 1 : 0;
    order[static_cast<std::size_t>(r)] = {-score, r};
  }
  std::sort(order.begin(), order.begin() + count);
  return order[static_cast<std::size_t>(((mode % count) + count) % count)].second;
}

std::string grooveWord(const Groove& in) {
  const Groove g = normalizeGroove(in);
  if (!g.mos.on()) return {};
  const bool swap = g.hardness < 0.0f;  // left of centre the stored L steps are the short ones
  std::string w;
  const int32_t off = grooveModeOffset(g.mos, g.mos.rotation);
  for (int32_t j = 0; j < g.divisions; ++j) w += isLarge(g.mos, g.divisions, j, off) != swap ? 'L' : 's';
  return w;
}

Groove normalizeGroove(Groove g) {
  g.period = std::clamp<Ticks>(g.period, 0, kMaxGroovePeriod);
  g.amount = std::isnan(g.amount) ? 1.0f : std::clamp(g.amount, 0.0f, 1.0f);
  if (g.period < 2) {
    const Ticks p = g.period;
    const float a = g.amount;
    g = Groove{};
    g.period = p;
    g.amount = a;
    return g;
  }
  g.divisions = static_cast<int32_t>(
      std::clamp<Ticks>(g.divisions, 1, std::min<Ticks>(g.period, kMaxGrooveDivisions)));
  const int32_t n = g.divisions;
  if (g.mos.nL < 1 || g.mos.nS < 1 || g.mos.nL + g.mos.nS != n) g.mos = {};
  else g.mos.rotation = ((g.mos.rotation % grooveModeCount(g.mos)) + grooveModeCount(g.mos)) % grooveModeCount(g.mos);
  g.hardness = g.mos.on() ? unitBipolar(g.hardness) : 0.0f;
  g.swing = unitBipolar(g.swing);
  if (g.offsets.size() != static_cast<std::size_t>(n - 1) ||
      std::all_of(g.offsets.begin(), g.offsets.end(), [](Ticks o) { return o == 0; })) {
    g.offsets.clear();
  } else {
    for (Ticks& o : g.offsets) o = std::clamp<Ticks>(o, -g.period, g.period);
  }
  return g;
}

bool grooveIsNormal(const Groove& g) { return normalizeGroove(g) == g; }

void grooveNodes(const Groove& g, std::vector<GrooveNode>& out) {
  if (grooveIsNormal(g)) derive(g, true, out);
  else derive(normalizeGroove(g), true, out);
}

std::vector<GrooveNode> grooveNodes(const Groove& g) {
  std::vector<GrooveNode> out;
  grooveNodes(g, out);
  return out;
}

std::vector<GrooveNode> grooveGeneratedNodes(const Groove& g) {
  std::vector<GrooveNode> out;
  derive(normalizeGroove(g), false, out);
  return out;
}

bool grooveIsStraight(const Groove& g) {
  const std::vector<GrooveNode> nodes = grooveNodes(g);
  return std::all_of(nodes.begin(), nodes.end(), [](const GrooveNode& n) { return n.src == n.dst; });
}

GrooveFigure grooveFigure(const Groove& in, Ticks bar) {
  GrooveFigure f;
  const Groove g = normalizeGroove(in);
  if (g.period < 2) {
    f.period = std::max<Ticks>(bar, 0);
    f.n = static_cast<int32_t>(std::clamp<Ticks>(f.period, 0, 16));
    for (int32_t k = 0; k < f.n; ++k) f.src[static_cast<std::size_t>(k)] = f.dst[static_cast<std::size_t>(k)] = tupletPosition(0, f.period, f.n, k);
    f.beats = f.n;
    return f;
  }
  f.period = g.period;
  f.n = f.beats = g.divisions;
  const std::vector<GrooveNode> nodes = grooveNodes(g);
  for (std::size_t k = 0; k < nodes.size(); ++k) {
    f.src[k + 1] = nodes[k].src;
    f.dst[k + 1] = nodes[k].dst;
  }
  // The classes as the steps SOUND, from what the generator makes (hand offsets do not re-class a step). The one
  // place that decides (the Drum Sequencer's image copies them: drum_kit.cpp).
  if (g.mos.on() && g.hardness != 0.0f) {
    // the MOS word; left of centre (h < 0) its "L" steps are the short ones
    const bool lIsLong = g.hardness > 0.0f;
    const int32_t off = grooveModeOffset(g.mos, g.mos.rotation);
    for (int32_t k = 0; k < f.n; ++k) f.cls[static_cast<std::size_t>(k)] = isLarge(g.mos, f.n, k, off) == lIsLong ? 0 : 1;
  } else if (g.swing != 0.0f) {
    // pairs: swing > 0 makes each pair's first step the long one (1L 1s per pair), swing < 0 its second; an odd
    // last step has no partner and keeps its length: class 0
    const bool firstIsLong = g.swing > 0.0f;
    for (int32_t k = 0; k < f.n; ++k) {
      const bool paired = (k | 1) < f.n;
      f.cls[static_cast<std::size_t>(k)] = paired && ((k % 2 == 0) != firstIsLong) ? 1 : 0;
    }
  }
  return f;
}

std::vector<GrooveMos> grooveMosList(int32_t n) {
  std::vector<GrooveMos> v;
  for (int32_t a = 1; 2 * a <= n; ++a) v.push_back({a, n - a, 0});
  return v;
}

std::string grooveMosLabel(GrooveMos m) {
  if (!m.on()) return "\xE2\x80\x94";  // —
  return std::to_string(m.nL) + "L " + std::to_string(m.nS) + "s";
}

GrooveMos grooveSoundingMos(const Groove& g) noexcept {
  GrooveMos m = g.mos;
  if (m.on() && g.hardness < 0.0f) std::swap(m.nL, m.nS);
  return m;
}

bool grooveMosMirrored(const Groove& g) noexcept {
  if (!g.mos.on()) return false;
  if (g.mos.nL == g.mos.nS) return g.hardness < 0.0f;
  return (g.mos.nL > g.mos.nS) != (g.hardness < 0.0f);
}

GrooveMos grooveMosPairShown(const Groove& g, GrooveMos pair) noexcept {
  GrooveMos m{std::min(pair.nL, pair.nS), std::max(pair.nL, pair.nS), 0};
  if (m.nL != m.nS && grooveMosMirrored(g)) std::swap(m.nL, m.nS);
  return m;
}

bool grooveIsMosFamily(const Groove& g, GrooveMos pair) noexcept {
  if (!g.mos.on() || !pair.on()) return false;
  return std::min(g.mos.nL, g.mos.nS) == std::min(pair.nL, pair.nS) && std::max(g.mos.nL, g.mos.nS) == std::max(pair.nL, pair.nS);
}

std::string grooveHardnessLabel(float hf) {
  const double h = std::isnan(hf) ? 0.0 : std::clamp(static_cast<double>(hf), -1.0, 1.0);
  if (h >= 1.0) return "1:0";
  if (h <= -1.0) return "0:1";
  // The simplest p:q (smallest p + q) whose hardness is within a hair of h.
  for (int sum = 2; sum <= 12; ++sum)
    for (int p = 1; p < sum; ++p) {
      const int q = sum - p;
      if (std::fabs(static_cast<double>(p - q) / static_cast<double>(p + q) - h) < 1e-4) return std::to_string(p) + ":" + std::to_string(q);
    }
  char buf[32];
  const double r = (1.0 + h) / (1.0 - h);  // L : s
  if (r >= 1.0) std::snprintf(buf, sizeof buf, "%.2f:1", r);
  else std::snprintf(buf, sizeof buf, "1:%.2f", 1.0 / r);
  return buf;
}

Groove grooveDivide(Ticks period, int64_t n) {
  Groove g;
  g.period = period;
  g.divisions = static_cast<int32_t>(std::clamp<int64_t>(n, 1, kMaxGrooveDivisions));
  return normalizeGroove(std::move(g));
}

Groove grooveStart(Ticks period, int64_t n) {
  Groove g = grooveDivide(period, n);
  g.mos = grooveStartMos(g.divisions);
  return g;
}

Groove grooveSetPeriod(const Groove& in, Ticks period) {
  Groove g = normalizeGroove(in);
  period = std::clamp<Ticks>(period, 0, kMaxGroovePeriod);
  if (period == g.period) return g;
  if (g.period >= 2) {
    const double k = static_cast<double>(period) / static_cast<double>(g.period);
    for (Ticks& o : g.offsets) o = static_cast<Ticks>(std::llround(static_cast<double>(o) * k));
  }
  const bool fits = g.divisions <= period;  // fewer ticks than divisions: the MOS and offsets no longer describe it
  g.period = period;
  if (!fits) {
    g.mos = {};
    g.offsets.clear();
  }
  return normalizeGroove(std::move(g));
}

Groove grooveSetDivisions(const Groove& in, int64_t n) {
  Groove g = normalizeGroove(in);
  const int32_t d = static_cast<int32_t>(std::clamp<int64_t>(n, 1, std::clamp<Ticks>(g.period, 1, kMaxGrooveDivisions)));
  if (d == g.divisions) return g;
  g.divisions = d;
  g.mos = grooveStartMos(d);
  g.offsets.clear();
  return normalizeGroove(std::move(g));
}

Groove grooveSetMos(const Groove& in, int32_t nL, int32_t nS) {
  Groove g = normalizeGroove(in);
  const bool valid = nL >= 1 && nS >= 1 && nL + nS == g.divisions;
  if (!valid) nL = nS = 0;
  if (g.mos.nL == nL && g.mos.nS == nS) return g;
  const float h = g.hardness;
  g.mos.nL = nL;
  g.mos.nS = nS;
  if (!valid) g.mos.rotation = 0;
  g.hardness = valid && h == 0.0f ? grooveHardnessOfRatio(2, 1) : h;
  g.offsets.clear();
  return normalizeGroove(std::move(g));
}

Groove grooveSetMosPair(const Groove& in, int32_t a, int32_t b) {
  Groove g = normalizeGroove(in);
  if (a > b) std::swap(a, b);
  if (grooveIsMosFamily(g, GrooveMos{a, b, 0})) return g;
  const bool mirrored = grooveMosMirrored(g);
  Groove r = grooveSetMos(g, a, b);
  if (!r.mos.on()) return r;
  const float mag = std::fabs(r.hardness);
  r.hardness = mirrored && a != b ? -mag : mag;
  return normalizeGroove(std::move(r));
}

Groove grooveSetHardness(const Groove& in, double h) {
  Groove g = normalizeGroove(in);
  g.hardness = static_cast<float>(h);
  return normalizeGroove(std::move(g));
}

Groove grooveSetRotation(const Groove& in, int32_t rotation) {
  Groove g = normalizeGroove(in);
  if (g.mos.on()) g.mos.rotation = rotation;
  return normalizeGroove(std::move(g));
}

Groove grooveSwing(const Groove& in, double s) {
  Groove g = normalizeGroove(in);
  if (std::isnan(s)) return g;
  g.swing = static_cast<float>(std::clamp(s, -1.0, 1.0));
  return normalizeGroove(std::move(g));
}

Groove grooveSetNode(const Groove& in, std::size_t k, Ticks dst) {
  Groove g = normalizeGroove(in);
  const std::vector<GrooveNode> cur = grooveNodes(g);
  if (k >= cur.size()) return g;
  std::vector<GrooveNode> gen;
  derive(g, false, gen);
  const Ticks lo = (k == 0 ? 0 : cur[k - 1].dst) + 1;
  const Ticks hi = (k + 1 < cur.size() ? cur[k + 1].dst : g.period) - 1;
  if (lo > hi) return g;
  dst = std::clamp(dst, lo, hi);
  // Every node keeps where it plays now (an offset the clamp ate is rewritten as what it gives), node k moves.
  g.offsets.resize(cur.size());
  for (std::size_t i = 0; i < cur.size(); ++i) g.offsets[i] = (i == k ? dst : cur[i].dst) - gen[i].dst;
  return normalizeGroove(std::move(g));
}

Groove grooveReset(const Groove& in) {
  Groove g = normalizeGroove(in);
  g.offsets.clear();
  return g;
}

uint64_t grooveHash(const Groove& g) noexcept {
  uint64_t h = 1469598103934665603ull;
  const auto mix = [&h](uint64_t v) {
    for (int i = 0; i < 8; ++i) {
      h ^= (v >> (8 * i)) & 0xFFu;
      h *= 1099511628211ull;
    }
  };
  const auto bits = [](float f) {
    if (f == 0.0f) f = 0.0f;  // −0 == +0
    uint32_t u;
    std::memcpy(&u, &f, sizeof u);
    return static_cast<uint64_t>(u);
  };
  mix(static_cast<uint64_t>(g.period));
  mix(static_cast<uint64_t>(g.divisions));
  mix(static_cast<uint64_t>(g.mos.nL));
  mix(static_cast<uint64_t>(g.mos.nS));
  mix(static_cast<uint64_t>(g.mos.rotation));
  mix(bits(g.hardness));
  mix(bits(g.swing));
  mix(bits(g.amount));
  mix(g.offsets.size());
  for (const Ticks o : g.offsets) mix(static_cast<uint64_t>(o));
  return h;
}

WarpCycleId addGrooveCycle(WarpPool& pool, const Groove& g) {
  const std::vector<GrooveNode> nodes = grooveNodes(g);
  std::vector<WarpNode> w;
  w.reserve(nodes.size());
  for (const GrooveNode& n : nodes) w.push_back({n.src, n.dst});
  return pool.addCycle(g.period, w, std::isnan(g.amount) ? 1.0 : static_cast<double>(g.amount));
}

// ---- Layers (GL.1; nested since GL.6: groove.h "Layers") --------------------------------------------------------------

namespace {

bool layerOn(const Groove& g) noexcept { return g.period >= 2; }

// lcm of two periods ≥ 2, or 0 when it passes kMaxGroovePeriod.
Ticks periodLcm(Ticks a, Ticks b) noexcept {
  const Ticks q = a / std::gcd(a, b);
  return q > kMaxGroovePeriod / b ? 0 : q * b;
}

int32_t barBeats(const Groove& bar) noexcept { return std::max<int32_t>(bar.divisions, 1); }

// The written edge of beat cell k (0 … N) of a bar layer of period P cut in N.
Ticks cellEdge(Ticks P, int32_t N, int32_t k) noexcept { return tupletPosition(0, P, N, k); }

// The beat layer nested in the bar layer (bar on) as one cycle in `pool`. N divides the bar: the beat groove's own
// periodic table over one cell (exactly GL.1's). Else one table over the bar: each written cell holds the beat groove
// scaled to the cell (the cells are ⌊P/N⌋ or ⌈P/N⌉ ticks: each length's compiled map once, its knots placed in every
// cell of that length; the cell edges are fixed points).
WarpCycleId addNestedBeat(WarpPool& pool, const GrooveLayers& l) {
  const Ticks P = l.bar.period;
  const int32_t N = barBeats(l.bar);
  if (P % N == 0) return addGrooveCycle(pool, grooveSetPeriod(l.beat, P / N));
  struct Cell {
    Ticks len = 0;
    std::vector<WarpNode> knots;
  };
  std::array<Cell, 2> cells{Cell{P / N, {}}, Cell{P / N + 1, {}}};
  for (Cell& c : cells) {
    WarpPool tmp;
    const WarpCycleId id = addGrooveCycle(tmp, grooveSetPeriod(l.beat, c.len));
    if (id == kIdentityCycle) continue;
    const WarpPiece piece{id, 0, c.len, 0};
    const TimeWarp w = tmp.view(tmp.addWarp(std::span(&piece, 1)));
    WarpCursor cur;
    for (Ticks x = w.nextKnot(0, cur); x < c.len; x = w.nextKnot(x, cur)) c.knots.push_back({x, w.fwd(x)});
  }
  std::vector<WarpNode> nodes;
  for (int32_t k = 0; k < N; ++k) {
    const Ticks c0 = cellEdge(P, N, k), len = cellEdge(P, N, k + 1) - c0;
    if (k > 0) nodes.push_back({c0, c0});
    for (const Cell& c : cells)
      if (c.len == len)
        for (const WarpNode& n : c.knots) nodes.push_back({c0 + n.src, c0 + n.dst});
  }
  return pool.addCycle(P, nodes, 1.0);
}

}  // namespace

Ticks grooveLayersPeriod(const GrooveLayers& l) noexcept {
  return layerOn(l.bar) ? l.bar.period : layerOn(l.beat) ? l.beat.period : 0;
}

Ticks grooveBeatPeriod(const GrooveLayers& l, Ticks standalone) noexcept {
  if (!layerOn(l.bar)) return standalone;
  const Ticks N = barBeats(l.bar);
  return (l.bar.period + N / 2) / N;
}

GrooveLayers normalizeGrooveLayers(GrooveLayers l) {
  l.bar = normalizeGroove(std::move(l.bar));
  l.beat = normalizeGroove(std::move(l.beat));
  if (layerOn(l.bar) && layerOn(l.beat)) {
    const Ticks cell = grooveBeatPeriod(l, 0);
    l.beat = cell >= 2 ? grooveSetPeriod(l.beat, cell) : Groove{};
  }
  return l;
}

bool grooveLayersIsNormal(const GrooveLayers& l) { return normalizeGrooveLayers(l) == l; }

bool grooveLayersIsStraight(const GrooveLayers& l) { return grooveIsStraight(l.bar) && grooveIsStraight(l.beat); }

uint64_t grooveLayersHash(const GrooveLayers& l) noexcept {
  return grooveHash(l.bar) * 1099511628211ull ^ grooveHash(l.beat);
}

GrooveMeter grooveMeter(const GrooveLayers& l) noexcept {
  if (layerOn(l.bar)) return {l.bar.period, barBeats(l.bar), layerOn(l.beat) ? std::max<int32_t>(l.beat.divisions, 1) : 1};
  if (layerOn(l.beat)) return {l.beat.period, 1, std::max<int32_t>(l.beat.divisions, 1)};
  return {};
}

GrooveFigure grooveLayersFigure(const GrooveLayers& in) {
  GrooveFigure f;
  const GrooveLayers l = normalizeGrooveLayers(in);
  const GrooveMeter m = grooveMeter(l);
  if (m.period < 2 || m.beats < 1) return f;
  f.period = m.period;
  f.beats = m.beats;
  f.sub = m.sub;
  const int64_t n = static_cast<int64_t>(m.beats) * m.sub;
  if (n > kMaxFigure) return f;  // (n = 0: no figure)
  f.n = static_cast<int32_t>(n);
  const bool bar = layerOn(l.bar);
  const GrooveFigure barF = bar ? grooveFigure(l.bar, l.bar.period) : GrooveFigure{};
  const GrooveFigure beatF = layerOn(l.beat) ? grooveFigure(l.beat, l.beat.period) : GrooveFigure{};
  bool beatClasses = false;
  for (int32_t j = 0; j < beatF.n; ++j) beatClasses = beatClasses || beatF.cls[static_cast<size_t>(j)] != 0;
  // Played places through the composed map (amounts applied).
  Ticks period = 0;
  std::vector<WarpNode> nodes;
  grooveComposed(l, GrooveFollow::Both, period, nodes);
  WarpPool pool;
  const WarpCycleId cyc = period >= 2 ? pool.addCycle(period, nodes, 1.0) : kIdentityCycle;
  const WarpPiece piece{cyc, 0, m.period, 0};
  const TimeWarp w = cyc == kIdentityCycle ? TimeWarp{} : pool.view(pool.addWarp(std::span(&piece, 1)));
  WarpCursor cur;
  for (int32_t k = 0; k < m.beats; ++k) {
    const Ticks c0 = cellEdge(m.period, m.beats, k), len = cellEdge(m.period, m.beats, k + 1) - c0;
    for (int32_t j = 0; j < m.sub; ++j) {
      const auto i = static_cast<size_t>(k * m.sub + j);
      f.src[i] = tupletPosition(c0, len, m.sub, j);
      f.dst[i] = w.identity() ? f.src[i] : w.fwd(f.src[i], cur);
      f.cls[i] = beatClasses ? beatF.cls[static_cast<size_t>(j)] : bar ? barF.cls[static_cast<size_t>(k)] : uint8_t{0};
    }
  }
  return f;
}

std::string grooveMeterLabel(const GrooveMeter& m) {
  if (m.period < 2 || m.beats < 1) return {};
  if (m.beats == 1) return std::to_string(m.sub) + " per beat";  // (a lone beat layer: no bar layer counts the beats)
  std::string s = std::to_string(m.beats);
  if (m.sub > 1) s += " \xC3\x97 " + std::to_string(m.sub);  // ×
  const MeterGrouping g = grouping(m.beats, groupingDefault(m.beats, false));
  bool twos = true;
  for (int32_t i = 0; i < g.count; ++i) twos = twos && g.size[static_cast<size_t>(i)] == 2;
  if (g.count >= 2 && !twos) {
    char buf[64];
    const size_t len = formatGrouping(g, buf);
    s += " \xC2\xB7 " + std::string(buf, len);  // ·
  }
  return s;
}

void grooveComposed(const GrooveLayers& l, GrooveFollow follow, Ticks& period, std::vector<WarpNode>& nodes) {
  period = 0;
  nodes.clear();
  // Each layer's compiled cycle (amount applied, monotone): the exact integer maps the composition is made of. The beat
  // layer nests in the bar layer when that is on (addNestedBeat).
  WarpPool tmp;
  const bool beatOn = follow != GrooveFollow::Bar && layerOn(l.beat);
  const WarpCycleId beat = !beatOn ? kIdentityCycle : layerOn(l.bar) ? addNestedBeat(tmp, l) : addGrooveCycle(tmp, l.beat);
  const WarpCycleId bar = follow != GrooveFollow::Beat && layerOn(l.bar) ? addGrooveCycle(tmp, l.bar) : kIdentityCycle;
  if (beat == kIdentityCycle && bar == kIdentityCycle) return;
  const Ticks pb = tmp.cyclePeriod(beat), pa = tmp.cyclePeriod(bar);
  const Ticks p = beat == kIdentityCycle ? pa : bar == kIdentityCycle ? pb : periodLcm(pa, pb);
  if (p < 2) return;
  const WarpPiece pieceB{beat, 0, p, 0}, pieceA{bar, 0, p, 0};
  // (both ranges first: a view points into the pool's vectors, which the second addWarp may move)
  const WarpRange rb = beat == kIdentityCycle ? WarpRange{} : tmp.addWarp(std::span(&pieceB, 1));
  const WarpRange ra = bar == kIdentityCycle ? WarpRange{} : tmp.addWarp(std::span(&pieceA, 1));
  const TimeWarp B = tmp.view(rb), A = tmp.view(ra);
  // The composition's knots: B's own, and where B reaches each of A's (the smallest x with B(x) ≥ the knot).
  std::vector<Ticks> xs;
  WarpCursor cb, ca;
  for (Ticks x = B.nextKnot(0, cb); x < p; x = B.nextKnot(x, cb)) xs.push_back(x);
  for (Ticks a = A.nextKnot(0, ca); a < p; a = A.nextKnot(a, ca)) xs.push_back(B.inv(a));
  std::sort(xs.begin(), xs.end());
  xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
  nodes.reserve(xs.size());
  for (const Ticks x : xs)
    if (x > 0 && x < p) nodes.push_back({x, A.fwd(B.fwd(x))});
  normalizeWarpNodes(p, nodes);
  period = p;
}

WarpCycleId addGrooveCycle(WarpPool& pool, const GrooveLayers& l, GrooveFollow follow) {
  // (One warped layer: grooveComposed returns its compiled nodes, which addCycle at amount 1 keeps as they are, so the
  // table is exactly that layer's.)
  Ticks period = 0;
  std::vector<WarpNode> nodes;
  grooveComposed(l, follow, period, nodes);
  return period < 2 ? kIdentityCycle : pool.addCycle(period, nodes, 1.0);
}

}  // namespace pq::doc
