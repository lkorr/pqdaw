// GR.1 / GM.1: the document groove — the one derivation (divide → MOS → swing → + offsets → normalise), its setters,
// the figure, the MOS list, validation, the doc → RT compile.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numeric>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "pq/core/time.h"
#include "pq/core/time_warp.h"
#include "pq/document/groove.h"

using namespace pq;
using namespace pq::doc;

namespace {

using Nodes = std::vector<GrooveNode>;

bool strictlyInside(const Groove& g) {
  Ticks ps = 0, pd = 0;
  const Nodes nodes = grooveNodes(g);
  for (const GrooveNode& n : nodes) {
    if (n.src <= ps || n.dst <= pd) return false;
    ps = n.src;
    pd = n.dst;
  }
  return nodes.empty() || (ps < g.period && pd < g.period);
}

std::vector<Ticks> dsts(const Groove& g) {
  std::vector<Ticks> v;
  for (const GrooveNode& n : grooveNodes(g)) v.push_back(n.dst);
  return v;
}

Groove mos(Ticks period, int32_t nL, int32_t nS, double h, int32_t rot = 0) {
  return grooveSetRotation(grooveSetHardness(grooveSetMos(grooveDivide(period, nL + nS), nL, nS), h), rot);
}

// Every stored orientation of every family of n (GC.1: the list holds one per family; aLbs with a > b is still a valid
// stored MOS, so the derivation checks cover both).
std::vector<GrooveMos> everyMos(int32_t n) {
  std::vector<GrooveMos> v;
  for (int32_t a = 1; a < n; ++a) v.push_back({a, n - a, 0});
  return v;
}

}  // namespace

TEST_CASE("groove: divide") {
  const Ticks P = kPpq;
  const Groove g = grooveDivide(P, 4);
  CHECK(g.period == P);
  CHECK(g.divisions == 4);
  CHECK(g.amount == 1.0f);
  CHECK(grooveNodes(g) == Nodes{{P / 4, P / 4}, {P / 2, P / 2}, {3 * P / 4, 3 * P / 4}});
  CHECK(grooveIsStraight(g));
  CHECK(grooveNodes(grooveDivide(P, 1)).empty());
  CHECK(grooveNodes(grooveDivide(P, 0)).empty());
  CHECK(grooveNodes(grooveDivide(7, 3)) == Nodes{{2, 2}, {5, 5}});  // rounded to the nearest tick
  CHECK(grooveNodes(grooveDivide(4, 100)).size() == 3);             // n clamped to the period
  CHECK(grooveDivide(P, 1000).divisions == kMaxGrooveDivisions);
  CHECK(grooveDivide(0, 4) == Groove{});
  // Every straight / tuplet division of a bar up to 11 is exact.
  for (int64_t n = 1; n <= 11; ++n) {
    const Nodes d = grooveNodes(grooveDivide(4 * kPpq, n));
    for (std::size_t k = 0; k < d.size(); ++k) CHECK(d[k].src * n == int64_t(k + 1) * 4 * kPpq);
  }
}

TEST_CASE("groove: swing values (the old grooveSwing's)") {
  const Ticks P = kPpq;
  // Straight 8ths, s = 1/3: the off-beat on the triplet.
  CHECK(grooveNodes(grooveSwing(grooveDivide(P, 2), 1.0 / 3.0)) == Nodes{{P / 2, 2 * P / 3}});
  CHECK(grooveNodes(grooveSwing(grooveDivide(P, 2), 0.5)) == Nodes{{P / 2, 3 * P / 4}});
  CHECK(grooveSwing(grooveDivide(P, 2), 0.0) == grooveDivide(P, 2));
  // 16ths in a beat: the 1st and 3rd interior nodes (the off-16ths) move, the 8th stays.
  CHECK(grooveNodes(grooveSwing(grooveDivide(P, 4), 1.0 / 3.0)) == Nodes{{P / 4, P / 3}, {P / 2, P / 2}, {3 * P / 4, 5 * P / 6}});
  // Negative swing pushes toward the previous node; −1 lands on it and the monotone fix keeps one tick.
  CHECK(grooveNodes(grooveSwing(grooveDivide(P, 2), -0.5)) == Nodes{{P / 2, P / 4}});
  CHECK(grooveNodes(grooveSwing(grooveDivide(P, 2), -1.0)) == Nodes{{P / 2, 1}});
  CHECK(grooveSwing(grooveDivide(P, 2), 7.0) == grooveSwing(grooveDivide(P, 2), 1.0));  // clamped
  CHECK(grooveNodes(grooveSwing(grooveDivide(P, 2), 1.0)) == Nodes{{P / 2, P - 1}});
  CHECK(grooveSwing(grooveDivide(P, 2), std::nan("")) == grooveDivide(P, 2));
  // An odd count: the last off-beat swings toward the period's end.
  CHECK(grooveNodes(grooveSwing(grooveDivide(P, 3), 0.5))[0].dst == P / 2);
  CHECK(grooveNodes(grooveSwing(grooveDivide(P, 3), 0.5))[1].dst == 2 * P / 3);
  CHECK(grooveNodes(grooveSwing(grooveDivide(P, 4), 0.5))[2].dst == 7 * P / 8);
  // Swing is a parameter, not an action: setting it twice is setting it once.
  CHECK(grooveSwing(grooveSwing(grooveDivide(P, 4), 0.4), 0.25) == grooveSwing(grooveDivide(P, 4), 0.25));
  // Swing alone is 1L1s per pair with the same hardness: one formula.
  for (const double s : {-0.6, -0.25, 0.2, 1.0 / 3.0, 0.5, 0.8}) {
    CHECK(dsts(grooveSwing(grooveDivide(4 * P, 8), s)) == dsts(mos(4 * P, 4, 4, s)));
    CHECK(dsts(grooveSwing(grooveDivide(P, 2), s)) == dsts(mos(P, 1, 1, s)));
  }
  // The user-facing number is the arp's: 100 % = the off-beat half a step late; 66.7 % = the triplet.
  CHECK(grooveSwingPercent(0.5) == 100.0);
  CHECK(grooveSwingOfPercent(grooveSwingPercent(1.0 / 3.0)) == doctest::Approx(1.0 / 3.0));
  const Ticks step = P / 2;
  CHECK(grooveNodes(grooveSwing(grooveDivide(P, 2), grooveSwingOfPercent(100.0)))[0].dst == step + step / 2);
}

TEST_CASE("groove: MOS and hardness") {
  const Ticks bar = 4 * kPpq;  // divisible by 8 and 11
  // h = 0 is the division itself, whatever the MOS and rotation.
  for (int32_t n = 2; n <= 13; ++n)
    for (const GrooveMos m : everyMos(n))
      for (int32_t r = 0; r < n; ++r) CHECK(grooveNodes(mos(bar, m.nL, m.nS, 0.0, r)) == grooveNodes(grooveDivide(bar, n)));

  // 3L5s at L : s = 2 : 1 (h = 1/3) sits on the /11 grid: steps of 2 and 1 elevenths, the Euclid E(8, 11) onsets.
  const Groove g = mos(bar, 3, 5, 1.0 / 3.0);
  CHECK(g.hardness == grooveHardnessOfRatio(2, 1));
  const Nodes nodes = grooveNodes(g);
  REQUIRE(nodes.size() == 7);
  const Ticks u = bar / 11;
  std::vector<int> onset(11, 0);
  onset[0] = 1;
  Ticks prev = 0;
  int twos = 0;
  for (std::size_t k = 0; k <= nodes.size(); ++k) {
    const Ticks d = k < nodes.size() ? nodes[k].dst : bar;
    REQUIRE(d % u == 0);
    const Ticks stepLen = (d - prev) / u;
    CHECK((stepLen == 1 || stepLen == 2));
    twos += stepLen == 2 ? 1 : 0;
    if (k < nodes.size()) {
      onset[static_cast<std::size_t>(d / u)] = 1;
      CHECK(nodes[k].src == Ticks(k + 1) * bar / 8);  // written on the 8 grid
    }
    prev = d;
  }
  CHECK(twos == 3);
  bool euclid = false;  // some rotation of E(8, 11)
  for (int r = 0; r < 11 && !euclid; ++r) {
    bool same = true;
    for (int j = 0; j < 11; ++j) same = same && (euclidOnset(j + r, 8, 11) ? 1 : 0) == onset[static_cast<std::size_t>(j)];
    euclid = same;
  }
  CHECK(euclid);
  // The word: maximally even; GL.2: rotation is the MODE, brightest first (LsLssLss), each next one a generator step
  // darker (LssLsLss, LssLssLs, sLsLssLs, sLssLsLs, sLssLssL, ssLsLssL, ssLssLsL).
  CHECK(dsts(g) == std::vector<Ticks>{2 * u, 3 * u, 5 * u, 6 * u, 7 * u, 9 * u, 10 * u});
  CHECK(dsts(mos(bar, 3, 5, 1.0 / 3.0, 1)) == std::vector<Ticks>{2 * u, 3 * u, 4 * u, 6 * u, 7 * u, 9 * u, 10 * u});
  CHECK(grooveSetRotation(g, 8 + 3).mos.rotation == 3);
  CHECK(grooveSetRotation(g, -1).mos.rotation == 7);
  // Another simple ratio on its grid: 3:1 on /14.
  for (const GrooveNode& n : grooveNodes(mos(14 * 1000, 3, 5, grooveHardnessOfRatio(3, 1)))) CHECK(n.dst % 1000 == 0);

  // Monotone all the way to h = ±1: every step keeps ≥ 1 tick.
  for (int32_t n = 2; n <= 16; ++n)
    for (const GrooveMos m : everyMos(n))
      for (int i = -20; i <= 20; ++i) {
        const Groove x = mos(bar, m.nL, m.nS, i / 20.0, i & 3);
        REQUIRE(strictlyInside(x));
        REQUIRE(grooveIsNormal(x));
      }
  // h = +1: the 5 small steps vanish (1 tick each), 3 equal steps remain; h = −1: the L steps vanish, 5 equal remain.
  const std::vector<Ticks> hard = dsts(mos(bar, 3, 5, 1.0));
  CHECK(hard[0] == doctest::Approx(double(bar) / 3).epsilon(1e-4));
  CHECK(hard[1] - hard[0] == 1);  // (GL.2: mode 1 = LsLssLss)
  CHECK(hard[2] == doctest::Approx(2.0 * double(bar) / 3).epsilon(1e-4));
  CHECK(hard[3] - hard[2] == 1);
  const std::vector<Ticks> soft = dsts(mos(bar, 3, 5, -1.0));
  CHECK(soft[0] == 1);
  CHECK(soft[1] == doctest::Approx(double(bar) / 5).epsilon(1e-4));
  CHECK(strictlyInside(mos(8, 3, 5, 1.0)));  // a tiny period: still strictly increasing
  CHECK(strictlyInside(mos(8, 3, 5, -1.0)));

  // aLbs at h is bLas at −h (the same step sizes in the maximally even word): equal up to a rotation.
  for (const auto& [a, b] : {std::pair{3, 5}, std::pair{5, 3}, std::pair{2, 5}, std::pair{4, 4}, std::pair{1, 6}, std::pair{5, 7}}) {
    const double h = 1.0 / 3.0;  // L : s = 2 : 1, on the /(2a + b) grid
    const Ticks P = Ticks(2 * a + b) * 5040;
    const std::vector<Ticks> x = dsts(mos(P, a, b, h));
    bool found = false;
    for (int r = 0; r < a + b && !found; ++r) found = dsts(mos(P, b, a, -h, r)) == x;
    CHECK_MESSAGE(found, a << "L" << b << "s");
  }
  // One control crosses 3L5s → 8 equal → 5L3s: the first step (an L) grows monotonically with h, equal at 0.
  Ticks last = 0;
  for (int i = -20; i <= 20; ++i) {
    const Ticks d = dsts(mos(bar, 3, 5, i / 20.0))[0];
    CHECK(d > last);
    if (i == 0) CHECK(d == bar / 8);
    last = d;
  }
  // Swing acts on the generated nodes (the odd ones, between their even neighbours).
  const std::vector<Ticks> a = dsts(g), sw = dsts(grooveSwing(g, 0.5));
  CHECK(sw[1] == a[1]);
  CHECK(sw[0] == a[0] + (a[1] - a[0]) / 2);
  CHECK(sw[6] == a[6] + (bar - a[6]) / 2);
}

TEST_CASE("groove: hand offsets") {
  const Ticks bar = 4 * kPpq;
  const Groove g = mos(bar, 3, 5, 1.0 / 3.0);
  const std::vector<Ticks> gen = dsts(g);
  // A node drag stores dragged dst − generated dst.
  const Groove d = grooveSetNode(g, 2, gen[2] + 5000);
  CHECK(d.offsets == std::vector<Ticks>{0, 0, 5000, 0, 0, 0, 0});
  CHECK(dsts(d)[2] == gen[2] + 5000);
  CHECK(grooveGeneratedNodes(d) == grooveNodes(g));
  // Clamped between the neighbours, ≥ 1 tick each side.
  CHECK(dsts(grooveSetNode(g, 2, bar))[2] == gen[3] - 1);
  CHECK(dsts(grooveSetNode(g, 2, 0))[2] == gen[1] + 1);
  CHECK(grooveSetNode(g, 99, 5) == g);
  // Offsets survive hardness, swing and rotation changes: the node stays 5000 ticks after wherever it is generated.
  const Groove h2 = grooveSetHardness(d, 0.5);
  CHECK(h2.offsets == d.offsets);
  CHECK(dsts(h2)[2] == dsts(grooveSetHardness(g, 0.5))[2] + 5000);
  CHECK(grooveSwing(d, 0.25).offsets == d.offsets);
  CHECK(grooveSetRotation(d, 3).offsets == d.offsets);
  CHECK(grooveSetHardness(h2, 1.0 / 3.0) == d);
  // A new division count or MOS clears them; the same key keeps them. GU3.1: the new count starts on its half-and-half MOS
  // (it was a plain division), the hardness as it was.
  CHECK(grooveSetDivisions(d, 7).offsets.empty());
  CHECK(grooveSetDivisions(d, 7).mos == GrooveMos{4, 3, 0});
  CHECK(grooveSetDivisions(d, 7).hardness == d.hardness);
  CHECK(grooveSetDivisions(d, 8) == d);
  CHECK(grooveSetMos(d, 5, 3).offsets.empty());
  CHECK(grooveSetMos(d, 5, 3).hardness == d.hardness);  // the hardness carries over to the new MOS
  CHECK(grooveSetMos(d, 3, 5) == d);
  CHECK(grooveSetMos(d, 0, 0).offsets.empty());
  CHECK(grooveSetMos(d, 0, 0).hardness == 0.0f);
  CHECK(grooveSetMos(d, 2, 5).mos == GrooveMos{});  // does not add up: no MOS
  // Picking a MOS on a plain division starts at 2:1.
  CHECK(grooveSetMos(grooveDivide(bar, 8), 3, 5).hardness == grooveHardnessOfRatio(2, 1));
  // Reset clears the hand offsets only; a drag back onto the generated position leaves none.
  CHECK(grooveReset(d) == g);
  CHECK(grooveSetNode(d, 2, gen[2]) == g);
  // A new period keeps every control; the hand offsets scale with it.
  const Groove half = grooveSetPeriod(d, bar / 2);
  CHECK(half.period == bar / 2);
  CHECK(half.mos == d.mos);
  CHECK(half.hardness == d.hardness);
  CHECK(half.offsets == std::vector<Ticks>{0, 0, 2500, 0, 0, 0, 0});
  CHECK(grooveSetPeriod(half, bar) == d);
  CHECK(grooveSetPeriod(d, 4).divisions == 4);  // fewer ticks than divisions: a plain division of what fits
  CHECK(grooveSetPeriod(d, 4).offsets.empty());
  // Offsets on a straight division.
  const Groove s = grooveSetNode(grooveDivide(kPpq, 4), 0, kPpq / 3);
  CHECK(grooveNodes(s) == Nodes{{kPpq / 4, kPpq / 3}, {kPpq / 2, kPpq / 2}, {3 * kPpq / 4, 3 * kPpq / 4}});
  CHECK_FALSE(grooveIsStraight(s));
}

TEST_CASE("groove: figure and MOS list") {
  const Ticks bar = 4 * kPpq;
  // No groove: 16ths of the bar, one class.
  const GrooveFigure def = grooveFigure(Groove{}, bar);
  CHECK(def.n == 16);
  CHECK(def.period == bar);
  for (int k = 0; k < 16; ++k) {
    CHECK(def.src[std::size_t(k)] == k * bar / 16);
    CHECK(def.dst[std::size_t(k)] == k * bar / 16);
    CHECK(def.cls[std::size_t(k)] == 0);
  }
  CHECK(grooveFigure(Groove{}, 5).n == 5);
  CHECK(grooveFigure(Groove{}, 0).n == 0);
  // 3L5s: classes follow the word (GL.2: the brightest mode, LsLssLss); src on the 8 grid, dst as the nodes.
  const Groove g = mos(bar, 3, 5, 1.0 / 3.0);
  const GrooveFigure f = grooveFigure(g, bar);
  CHECK(f.n == 8);
  CHECK(f.period == bar);
  CHECK(std::vector<uint8_t>(f.cls.begin(), f.cls.begin() + 8) == std::vector<uint8_t>{0, 1, 0, 1, 1, 0, 1, 1});
  const Nodes nodes = grooveNodes(g);
  CHECK(f.src[0] == 0);
  CHECK(f.dst[0] == 0);
  for (std::size_t k = 0; k < nodes.size(); ++k) {
    CHECK(f.src[k + 1] == nodes[k].src);
    CHECK(f.dst[k + 1] == nodes[k].dst);
  }
  CHECK(f.src[8] == 0);  // past n: zero
  // The mode rotates the classes (mode 2: LssLsLss); a plain groove has one class; the period is the groove's.
  const GrooveFigure fr = grooveFigure(grooveSetRotation(g, 1), bar);
  CHECK(std::vector<uint8_t>(fr.cls.begin(), fr.cls.begin() + 8) == std::vector<uint8_t>{0, 1, 1, 0, 1, 0, 1, 1});
  auto classes = [](const GrooveFigure& x) { return std::vector<uint8_t>(x.cls.begin(), x.cls.begin() + x.n); };
  const GrooveFigure plain = grooveFigure(grooveDivide(kPpq, 4), bar);
  CHECK(plain.n == 4);
  CHECK(plain.period == kPpq);
  CHECK(classes(plain) == std::vector<uint8_t>{0, 0, 0, 0});
  CHECK(grooveFigure(grooveDivide(bar, 64), bar).n == kMaxFigure);

  // DR.6: the classes are how the steps SOUND (from the generator), not the MOS key.
  // (1) left of centre the word's "L" steps are the short ones: 3L 5s at h < 0 is classed as the 5L 3s it plays
  const GrooveFigure fl = grooveFigure(mos(bar, 3, 5, -1.0 / 3.0), bar);
  CHECK(classes(fl) == std::vector<uint8_t>{1, 0, 1, 0, 0, 1, 0, 0});
  for (int k = 0; k < 8; ++k) {  // class 0 really is the longer step
    const Ticks len = (k + 1 < 8 ? fl.dst[std::size_t(k) + 1] : bar) - fl.dst[std::size_t(k)];
    CHECK((len > bar / 8) == (fl.cls[std::size_t(k)] == 0));
  }
  // (2) also when nL == nS (4L 4s: the counts say nothing, the sign of the hardness does)
  const GrooveFigure even44 = grooveFigure(mos(bar, 4, 4, 0.5), bar), odd44 = grooveFigure(mos(bar, 4, 4, -0.5), bar);
  CHECK(classes(even44) == std::vector<uint8_t>{0, 1, 0, 1, 0, 1, 0, 1});
  CHECK(classes(odd44) == std::vector<uint8_t>{1, 0, 1, 0, 1, 0, 1, 0});
  CHECK(odd44.dst[1] < bar / 8);  // (its first step IS the short one)
  // (3) a MOS at hardness 0 plays equal steps: one class
  CHECK(classes(grooveFigure(mos(bar, 3, 5, 0.0), bar)) == std::vector<uint8_t>(8, 0));
  // (4) swing alone is 1L 1s per pair: swung 8ths are the SAME figure as 4L 4s at that ratio — steps and classes
  for (const double s : {0.5, -0.5, 0.25}) {
    CAPTURE(s);
    const GrooveFigure swung = grooveFigure(grooveSwing(grooveDivide(bar, 8), s), bar);
    const GrooveFigure asMos = grooveFigure(mos(bar, 4, 4, s), bar);
    CHECK(classes(swung) == classes(asMos));
    for (int k = 0; k < 8; ++k) CHECK(swung.dst[std::size_t(k)] == asMos.dst[std::size_t(k)]);
    CHECK(swung.cls[0] == (s > 0 ? 0 : 1));
  }
  //     an odd last step has no partner and keeps its length: class 0
  CHECK(classes(grooveFigure(grooveSwing(grooveDivide(bar, 5), 0.5), bar)) == std::vector<uint8_t>{0, 1, 0, 1, 0});
  CHECK(classes(grooveFigure(grooveSwing(grooveDivide(bar, 5), -0.5), bar)) == std::vector<uint8_t>{1, 0, 1, 0, 0});
  // (5) a MOS with hardness and swing: the MOS word classes it; hand offsets do not re-class
  CHECK(classes(grooveFigure(grooveSwing(g, 0.2), bar)) == classes(f));
  CHECK(classes(grooveFigure(grooveSetNode(g, 0, f.dst[1] - 40), bar)) == classes(f));

  CHECK(grooveMosList(1).empty());
  CHECK(grooveMosList(2) == std::vector<GrooveMos>{{1, 1, 0}});
  const std::vector<GrooveMos> l8 = grooveMosList(8);
  REQUIRE(l8.size() == 4);  // GC.1: one per family
  CHECK(l8[2] == GrooveMos{3, 5, 0});
  CHECK(l8[3] == GrooveMos{4, 4, 0});  // non-coprime ones too: swing
  CHECK(grooveMosLabel(l8[2]) == "3L 5s");
  CHECK(grooveMosLabel(GrooveMos{}) == "\xE2\x80\x94");
  CHECK(grooveHardnessLabel(0.0f) == "1:1");
  CHECK(grooveHardnessLabel(grooveHardnessOfRatio(2, 1)) == "2:1");
  CHECK(grooveHardnessLabel(grooveHardnessOfRatio(3, 2)) == "3:2");
  CHECK(grooveHardnessLabel(grooveHardnessOfRatio(1, 4)) == "1:4");
  CHECK(grooveHardnessLabel(1.0f) == "1:0");
  CHECK(grooveHardnessLabel(-1.0f) == "0:1");
  CHECK(grooveHardnessLabel(0.1565f) == "1.37:1");
}

TEST_CASE("groove: validation and hash") {
  Groove g;
  g.period = 100;
  g.amount = 3.0f;
  g.divisions = 4;
  g.mos = {1, 3, 9};
  g.hardness = 5.0f;
  g.swing = -5.0f;
  g.offsets = {500, 0, -500};
  const Groove n = normalizeGroove(g);
  CHECK(n.amount == 1.0f);
  CHECK(n.mos == GrooveMos{1, 3, 1});
  CHECK(n.hardness == 1.0f);
  CHECK(n.swing == -1.0f);
  CHECK(n.offsets == std::vector<Ticks>{100, 0, -100});
  CHECK(grooveIsNormal(n));
  CHECK_FALSE(grooveIsNormal(g));
  CHECK(strictlyInside(n));
  g.offsets = {0, 0, 0};
  CHECK(normalizeGroove(g).offsets.empty());  // all zero: none
  g.offsets = {1, 2};
  CHECK(normalizeGroove(g).offsets.empty());  // not n − 1
  g.mos = {2, 3, 0};
  CHECK(normalizeGroove(g).mos == GrooveMos{});
  CHECK(normalizeGroove(g).hardness == 0.0f);  // no MOS: no hardness
  g.hardness = std::nanf("");
  g.swing = std::nanf("");
  g.mos = {1, 3, 0};
  CHECK(normalizeGroove(g).hardness == 0.0f);
  CHECK(normalizeGroove(g).swing == 0.0f);
  g.amount = std::nanf("");
  CHECK(normalizeGroove(g).amount == 1.0f);
  g.amount = -1.0f;
  CHECK(normalizeGroove(g).amount == 0.0f);
  g.divisions = 0;
  CHECK(normalizeGroove(g).divisions == 1);
  g.divisions = 4;
  g.period = -5;
  CHECK(normalizeGroove(g).period == 0);
  CHECK(normalizeGroove(g).divisions == 1);
  CHECK(grooveNodes(g).empty());
  g.period = kMaxGroovePeriod * 4;
  CHECK(normalizeGroove(g).period == kMaxGroovePeriod);
  CHECK(grooveIsNormal(Groove{}));

  // Equal grooves hash equal; each field moves the hash.
  const Groove base = grooveSetNode(grooveSwing(mos(4 * kPpq, 3, 5, 0.25, 2), 0.1), 1, kPpq);
  CHECK(grooveHash(base) == grooveHash(Groove(base)));
  Groove v = base;
  v.period += 8;
  CHECK(grooveHash(v) != grooveHash(base));
  CHECK(grooveHash(grooveSetHardness(base, 0.3)) != grooveHash(base));
  CHECK(grooveHash(grooveSwing(base, 0.2)) != grooveHash(base));
  CHECK(grooveHash(grooveSetRotation(base, 3)) != grooveHash(base));
  CHECK(grooveHash(grooveSetMos(base, 5, 3)) != grooveHash(base));
  CHECK(grooveHash(grooveReset(base)) != grooveHash(base));
  CHECK(grooveHash(grooveSetNode(base, 1, kPpq + 1)) != grooveHash(base));
  v = base;
  v.amount = 0.5f;
  CHECK(grooveHash(v) != grooveHash(base));

  std::mt19937_64 rng(11);
  for (int t = 0; t < 2000; ++t) {
    Groove r;
    r.period = Ticks(rng() % 300) - 20;
    r.amount = float(int(rng() % 300) - 100) / 100.0f;
    r.divisions = int32_t(rng() % 80) - 4;
    r.mos = {int32_t(rng() % 12) - 1, int32_t(rng() % 12) - 1, int32_t(rng() % 40) - 20};
    if (rng() % 2) r.mos.nS = r.divisions - r.mos.nL;
    r.hardness = float(int(rng() % 300) - 150) / 100.0f;
    r.swing = float(int(rng() % 300) - 150) / 100.0f;
    const int nn = rng() % 2 ? r.divisions - 1 : int(rng() % 12);
    for (int i = 0; i < nn; ++i) r.offsets.push_back(Ticks(rng() % 700) - 350);
    const Groove v2 = normalizeGroove(r);
    REQUIRE(grooveIsNormal(v2));
    REQUIRE(strictlyInside(v2));
    REQUIRE(grooveNodes(r) == grooveNodes(v2));
    REQUIRE(grooveNodes(v2).size() == std::size_t(v2.divisions - 1));
    REQUIRE(v2.amount >= 0.0f);
    REQUIRE(v2.amount <= 1.0f);
    // The derived nodes are what the core keeps as is.
    std::vector<WarpNode> w;
    for (const GrooveNode& x : grooveNodes(v2)) w.push_back({x.src, x.dst});
    std::vector<WarpNode> wn = w;
    normalizeWarpNodes(v2.period, wn);
    REQUIRE(wn.size() == w.size());
    for (std::size_t i = 0; i < w.size(); ++i) REQUIRE((wn[i].src == w[i].src && wn[i].dst == w[i].dst));
    REQUIRE(grooveIsNormal(grooveSwing(v2, double(int(rng() % 200) - 100) / 100.0)));
    REQUIRE(grooveIsNormal(grooveSetDivisions(v2, int64_t(rng() % 40))));
    REQUIRE(grooveIsNormal(grooveSetNode(v2, rng() % 8, Ticks(rng() % 300))));
    const Groove moved = grooveSetNode(v2, 0, Ticks(rng() % 300));
    REQUIRE(grooveNodes(grooveSetHardness(grooveSetHardness(moved, 0.7), moved.hardness)) == grooveNodes(moved));
  }
}

TEST_CASE("groove: compile through the core") {
  WarpPool pool;
  CHECK(addGrooveCycle(pool, Groove{}) == kIdentityCycle);
  CHECK(addGrooveCycle(pool, grooveDivide(kPpq, 4)) == kIdentityCycle);  // straight: identity
  Groove off = grooveSwing(grooveDivide(kPpq, 2), 0.5);
  off.amount = 0.0f;
  CHECK(addGrooveCycle(pool, off) == kIdentityCycle);

  // 16ths in a bar, swung: every grid tick k·period/16 plays at its node's dst and inverts exactly, cycle after cycle.
  const Ticks bar = 4 * kPpq;
  const Groove g = grooveSwing(grooveDivide(bar, 16), 0.25);
  const Nodes nodes = grooveNodes(g);
  const WarpCycleId c = addGrooveCycle(pool, g);
  REQUIRE(c != kIdentityCycle);
  const TimeWarp w = pool.view(pool.addWarp(std::vector<WarpPiece>{{c, 0, 8 * bar, 0}}));
  WarpCursor cur;
  for (Ticks k = 0; k < 8; ++k)
    for (const GrooveNode& n : nodes) {
      CHECK(w.fwd(k * bar + n.src, cur) == k * bar + n.dst);
      CHECK(w.inv(k * bar + n.dst) == k * bar + n.src);
    }
  // Half amount: d' = round(s + (d − s) / 2).
  Groove h = g;
  h.amount = 0.5f;
  const TimeWarp wh = pool.view(pool.addWarp(std::vector<WarpPiece>{{addGrooveCycle(pool, h), 0, bar, 0}}));
  for (const GrooveNode& n : nodes) CHECK(wh.fwd(n.src) == std::llround(double(n.src) + 0.5 * double(n.dst - n.src)));

  // A MOS with a hand offset compiles to the warp its nodes say.
  const Groove m = grooveSetNode(mos(bar, 3, 5, 1.0 / 3.0), 4, bar / 2 + 1234);
  const WarpCycleId mc = addGrooveCycle(pool, m);
  REQUIRE(mc != kIdentityCycle);
  const TimeWarp wm = pool.view(pool.addWarp(std::vector<WarpPiece>{{mc, 0, 2 * bar, 0}}));
  for (Ticks k = 0; k < 2; ++k)
    for (const GrooveNode& n : grooveNodes(m)) CHECK(wm.fwd(k * bar + n.src) == k * bar + n.dst);
  CHECK(addGrooveCycle(pool, grooveSetHardness(m, 0.0)) != kIdentityCycle);              // the offset still warps
  CHECK(addGrooveCycle(pool, grooveReset(grooveSetHardness(m, 0.0))) == kIdentityCycle);  // 8 equal: identity
}

// ---- GL.1: two layers per section --------------------------------------------------------------------------------------

namespace {

// A warp with its own pool (a view points into its pool's vectors: one pool per warp keeps every view valid).
struct OwnedWarp {
  std::unique_ptr<WarpPool> pool = std::make_unique<WarpPool>();
  TimeWarp w;
};
// `l` (follow `f`) over [0, span): the warp, or identity.
OwnedWarp layersWarp(const GrooveLayers& l, GrooveFollow f, Ticks span) {
  OwnedWarp o;
  const WarpCycleId c = addGrooveCycle(*o.pool, l, f);
  if (c != kIdentityCycle) o.w = o.pool->view(o.pool->addWarp(std::vector<WarpPiece>{{c, 0, span, 0}}));
  return o;
}
OwnedWarp grooveWarp(const Groove& g, Ticks span) {
  OwnedWarp o;
  const WarpCycleId c = addGrooveCycle(*o.pool, g);
  if (c != kIdentityCycle) o.w = o.pool->view(o.pool->addWarp(std::vector<WarpPiece>{{c, 0, span, 0}}));
  return o;
}

}  // namespace

TEST_CASE("GL.6 layers: the bar layer's N beats, the beat layer nested in each; period, meter, figure, label") {
  const Ticks beat = kPpq, bar = 4 * kPpq;
  CHECK(grooveLayersPeriod(GrooveLayers{}) == 0);
  CHECK(grooveLayersPeriod(GrooveLayers{grooveDivide(bar, 8), Groove{}}) == bar);
  CHECK(grooveLayersPeriod(GrooveLayers{Groove{}, grooveDivide(beat, 2)}) == beat);  // a lone beat layer: its own span
  CHECK(grooveLayersPeriod(GrooveLayers{grooveDivide(2 * bar, 8), grooveDivide(beat, 2)}) == 2 * bar);
  CHECK(grooveLayersPeriod(GrooveLayers{grooveDivide(bar, 7), grooveDivide(beat, 2)}) == bar);  // the beat layer nests
  // Normalised, the beat layer's period is the bar's N-th (its hand offsets scaled with it).
  const GrooveLayers seven = normalizeGrooveLayers(GrooveLayers{grooveDivide(bar, 7), grooveDivide(beat, 3)});
  CHECK(seven.beat.period == bar / 7);
  CHECK(seven.beat.divisions == 3);
  CHECK(grooveLayersIsNormal(seven));
  CHECK(grooveBeatPeriod(seven, beat) == bar / 7);
  CHECK(grooveBeatPeriod(GrooveLayers{Groove{}, grooveDivide(beat, 3)}, beat) == beat);
  // The meter: a straight bar layer still defines the grid.
  CHECK(grooveMeter(seven) == GrooveMeter{bar, 7, 3});
  CHECK(grooveMeter(GrooveLayers{grooveDivide(bar, 7), Groove{}}) == GrooveMeter{bar, 7, 1});
  CHECK(grooveMeter(GrooveLayers{Groove{}, grooveDivide(beat, 4)}) == GrooveMeter{beat, 1, 4});
  CHECK(grooveMeter(GrooveLayers{}) == GrooveMeter{});
  // The plan's case: a ÷7 straight bar over ÷3 gives 21 sequencer steps, three in each seventh of the bar.
  const GrooveFigure f = grooveLayersFigure(seven);
  REQUIRE(f.n == 21);
  CHECK(f.beats == 7);
  CHECK(f.sub == 3);
  CHECK(f.period == bar);
  for (int32_t k = 0; k < 7; ++k)
    for (int32_t j = 0; j < 3; ++j) {
      const Ticks c0 = tupletPosition(0, bar, 7, k), c1 = tupletPosition(0, bar, 7, k + 1);
      CHECK(f.src[static_cast<size_t>(3 * k + j)] == tupletPosition(c0, c1 - c0, 3, j));
      CHECK(f.dst[static_cast<size_t>(3 * k + j)] == f.src[static_cast<size_t>(3 * k + j)]);  // straight
      CHECK(f.cls[static_cast<size_t>(3 * k + j)] == 0);
    }
  // Classes: the beat layer's when it has two (swung sub-beats), else the bar layer's beat (all its sub-beats).
  const GrooveFigure swung = grooveLayersFigure(GrooveLayers{grooveDivide(bar, 4), grooveSwing(grooveDivide(beat, 2), 1.0 / 3.0)});
  REQUIRE(swung.n == 8);
  for (int32_t i = 0; i < 8; ++i) CHECK(swung.cls[static_cast<size_t>(i)] == (i % 2 == 0 ? 0 : 1));
  CHECK(swung.dst[1] > swung.src[1]);  // the off-beat plays late
  const GrooveFigure mosBar = grooveLayersFigure(GrooveLayers{grooveSetMos(grooveDivide(bar, 5), 2, 3), grooveDivide(beat, 2)});
  REQUIRE(mosBar.n == 10);
  for (int32_t k = 0; k < 5; ++k) CHECK(mosBar.cls[static_cast<size_t>(2 * k)] == mosBar.cls[static_cast<size_t>(2 * k + 1)]);
  // Too many steps for a figure: none.
  CHECK(grooveLayersFigure(GrooveLayers{grooveDivide(bar, 16), grooveDivide(beat, 5)}).n == 0);
  // The span text.
  CHECK(grooveMeterLabel(grooveMeter(seven)) == "7 \xC3\x97 3 \xC2\xB7 2+2+3");
  CHECK(grooveMeterLabel(GrooveMeter{bar, 4, 4}) == "4 \xC3\x97 4");
  CHECK(grooveMeterLabel(GrooveMeter{bar, 5, 1}) == "5 \xC2\xB7 3+2");
  CHECK(grooveMeterLabel(GrooveMeter{beat, 1, 3}) == "3 per beat");
  CHECK(grooveMeterLabel(GrooveMeter{}).empty());
  const Groove swing = grooveSwing(grooveDivide(beat, 2), 1.0 / 3.0);
  CHECK(grooveLayersIsStraight(GrooveLayers{grooveDivide(bar, 8), grooveDivide(beat, 4)}));
  CHECK_FALSE(grooveLayersIsStraight(GrooveLayers{grooveDivide(bar, 8), swing}));
}

namespace {
// The GL.1 composition as it was before GL.6 (the beat layer's own periodic cycle, composed under the bar layer's): the
// oracle of "÷N in a bar N divides compiles exactly as before".
void oldComposed(const GrooveLayers& l, GrooveFollow follow, Ticks& period, std::vector<WarpNode>& nodes) {
  period = 0;
  nodes.clear();
  WarpPool tmp;
  const WarpCycleId beat = follow != GrooveFollow::Bar && l.beat.period >= 2 ? addGrooveCycle(tmp, l.beat) : kIdentityCycle;
  const WarpCycleId bar = follow != GrooveFollow::Beat && l.bar.period >= 2 ? addGrooveCycle(tmp, l.bar) : kIdentityCycle;
  if (beat == kIdentityCycle && bar == kIdentityCycle) return;
  const Ticks pb = tmp.cyclePeriod(beat), pa = tmp.cyclePeriod(bar);
  const Ticks p = beat == kIdentityCycle ? pa : bar == kIdentityCycle ? pb : std::lcm(pa, pb);
  const WarpPiece pieceB{beat, 0, p, 0}, pieceA{bar, 0, p, 0};
  const WarpRange rb = beat == kIdentityCycle ? WarpRange{} : tmp.addWarp(std::span(&pieceB, 1));
  const WarpRange ra = bar == kIdentityCycle ? WarpRange{} : tmp.addWarp(std::span(&pieceA, 1));
  const TimeWarp B = tmp.view(rb), A = tmp.view(ra);
  std::vector<Ticks> xs;
  WarpCursor cb, ca;
  for (Ticks x = B.nextKnot(0, cb); x < p; x = B.nextKnot(x, cb)) xs.push_back(x);
  for (Ticks a = A.nextKnot(0, ca); a < p; a = A.nextKnot(a, ca)) xs.push_back(B.inv(a));
  std::sort(xs.begin(), xs.end());
  xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
  for (const Ticks x : xs)
    if (x > 0 && x < p) nodes.push_back({x, A.fwd(B.fwd(x))});
  normalizeWarpNodes(p, nodes);
  period = p;
}
}  // namespace

TEST_CASE("GL.6 layers: ÷4 in 4/4 compiles exactly as before; a bar N does not divide nests the beat in each cell") {
  const Ticks beat = kPpq, bar = 4 * kPpq;
  Groove swing = grooveSwing(grooveDivide(beat, 4), 0.3);
  swing.amount = 0.8f;
  const Groove barMos = grooveSetMos(grooveDivide(bar, 4), 1, 3);
  for (const GrooveLayers& l : {GrooveLayers{grooveDivide(bar, 4), swing}, GrooveLayers{barMos, swing},
                                GrooveLayers{barMos, grooveDivide(beat, 4)}, GrooveLayers{Groove{}, swing}}) {
    CHECK(normalizeGrooveLayers(l) == l);  // (a beat of 4/4 is already the bar's quarter)
    for (const GrooveFollow follow : {GrooveFollow::Both, GrooveFollow::Bar, GrooveFollow::Beat}) {
      Ticks pNew = 0, pOld = 0;
      std::vector<WarpNode> nNew, nOld;
      grooveComposed(l, follow, pNew, nNew);
      oldComposed(l, follow, pOld, nOld);
      CHECK(pNew == pOld);
      CHECK(nNew == nOld);
    }
  }
  // 13 beats in a bar of 4/4 (887040 / 13 is not whole): each written cell holds the swung beat scaled to it; the cell
  // edges are fixed points of the beat layer, and Both agrees with Bar alone there.
  const GrooveLayers thirteen =
      normalizeGrooveLayers(GrooveLayers{grooveSetMos(grooveDivide(bar, 13), 5, 8), grooveSwing(grooveDivide(beat, 2), 0.4)});
  REQUIRE(bar % 13 != 0);
  const OwnedWarp botho = layersWarp(thirteen, GrooveFollow::Both, 2 * bar);
  const OwnedWarp baro = layersWarp(thirteen, GrooveFollow::Bar, 2 * bar);
  const OwnedWarp beato = layersWarp(thirteen, GrooveFollow::Beat, 2 * bar);
  REQUIRE_FALSE(beato.w.identity());
  CHECK(beato.w.spans()[0].period == bar);
  for (int32_t k = 0; k <= 26; ++k) {
    const Ticks edge = (k / 13) * bar + tupletPosition(0, bar, 13, k % 13);
    CHECK(beato.w.fwd(edge) == edge);
    CHECK(botho.w.fwd(edge) == baro.w.fwd(edge));
    // the cell's off-beat (its half) plays late
    if (k < 26) {
      const Ticks next = ((k + 1) / 13) * bar + tupletPosition(0, bar, 13, (k + 1) % 13);
      CHECK(beato.w.fwd(edge + (next - edge) / 2) > edge + (next - edge) / 2);
    }
  }
}

TEST_CASE("GL.1 layers: a layer at identity costs nothing; one layer compiles exactly as itself") {
  WarpPool pool;
  const Ticks beat = kPpq, bar = 4 * kPpq;
  const Groove barMos = grooveSetMos(grooveDivide(bar, 8), 3, 5);
  Groove swing = grooveSwing(grooveDivide(bar / 8, 2), 1.0 / 3.0);  // (GL.6: nested in the bar's 8 beats)
  swing.amount = 0.7f;
  CHECK(addGrooveCycle(pool, GrooveLayers{}) == kIdentityCycle);
  CHECK(addGrooveCycle(pool, GrooveLayers{grooveDivide(bar, 8), grooveDivide(beat, 4)}) == kIdentityCycle);
  // The other layer straight (or off): the table is the warped layer's own, value for value.
  for (const GrooveLayers& l : {GrooveLayers{barMos, grooveDivide(beat, 4)}, GrooveLayers{barMos, Groove{}}}) {
    const OwnedWarp botho = layersWarp(l, GrooveFollow::Both, 2 * bar);
  const TimeWarp& both = botho.w;
    const OwnedWarp aloneo = grooveWarp(barMos, 2 * bar);
    const TimeWarp& alone = aloneo.w;
    REQUIRE(both.spans().size() == 1);
    CHECK(both.spans()[0].period == bar);
    CHECK(both.spans()[0].n == alone.spans()[0].n);  // no extra knots: the straight layer added nothing
    for (Ticks x = 0; x < 2 * bar; x += 7) CHECK(both.fwd(x) == alone.fwd(x));
  }
  const OwnedWarp beatOnlyo = layersWarp(GrooveLayers{grooveDivide(bar, 8), swing}, GrooveFollow::Both, bar);
  const TimeWarp& beatOnly = beatOnlyo.w;
  const OwnedWarp swingAloneo = grooveWarp(swing, bar);
    const TimeWarp& swingAlone = swingAloneo.w;
  for (Ticks x = 0; x < bar; x += 5) CHECK(beatOnly.fwd(x) == swingAlone.fwd(x));  // (its amount applied the same way)
}

TEST_CASE("GL.1 layers: played time = bar ∘ beat; Follow names each layer alone; beat lines agree") {
  const Ticks bar = 4 * kPpq;
  const Groove barMos = grooveSetMos(grooveDivide(bar, 8), 3, 5);   // 3L 5s over the bar at 2:1
  const Groove swing = grooveSwing(grooveDivide(bar / 8, 4), 0.3);  // swung sub-beats inside each of the 8 beats (GL.6)
  const GrooveLayers l{barMos, swing};
  const OwnedWarp botho = layersWarp(l, GrooveFollow::Both, 4 * bar);
  const TimeWarp& both = botho.w;
  const OwnedWarp ao = layersWarp(l, GrooveFollow::Bar, 4 * bar);
  const TimeWarp& a = ao.w;
  const OwnedWarp bo = layersWarp(l, GrooveFollow::Beat, 4 * bar);
  const TimeWarp& b = bo.w;
  REQUIRE_FALSE(both.identity());
  REQUIRE_FALSE(a.identity());
  REQUIRE_FALSE(b.identity());
  CHECK(both.spans()[0].period == bar);
  // Bar alone and Beat alone are exactly the layers' own warps.
  const OwnedWarp barAloneo = grooveWarp(barMos, 4 * bar);
    const TimeWarp& barAlone = barAloneo.w;
  const OwnedWarp beatAloneo = grooveWarp(swing, 4 * bar);
    const TimeWarp& beatAlone = beatAloneo.w;
  WarpCursor c0, c1, c2, c3, c4;
  for (Ticks x = 0; x < 4 * bar; ++x) {
    REQUIRE(a.fwd(x, c0) == barAlone.fwd(x, c1));
    REQUIRE(b.fwd(x, c2) == beatAlone.fwd(x, c3));
  }
  // Both = the bar layer applied to the beat layer's output (to the tick: the composition's knots are exact; between
  // them both maps are linear, so only the rounding of the two integer maps differs).
  int64_t worst = 0;
  for (Ticks x = 0; x < 4 * bar; ++x) {
    const Ticks want = barAlone.fwd(beatAlone.fwd(x));
    worst = std::max<int64_t>(worst, std::abs(both.fwd(x, c4) - want));
  }
  CHECK(worst <= 2);
  // Every written beat line (GL.6: the bar layer's divisions) is a fixed point of the beat layer: Both and Bar alone
  // play it at the same tick (a kick following the bar layer and a hat following both land together on the beats).
  for (Ticks k = 0; k < 32; ++k) CHECK(both.fwd(k * bar / 8) == a.fwd(k * bar / 8));
  // The inverse holds on the composed table too.
  for (Ticks x = 0; x < 4 * bar; x += 3) CHECK(both.inv(both.fwd(x)) <= x);
  // The display's composed nodes are the compiled table's.
  Ticks period = 0;
  std::vector<WarpNode> nodes;
  grooveComposed(l, GrooveFollow::Both, period, nodes);
  CHECK(period == bar);
  REQUIRE(both.spans()[0].n <= nodes.size() + 2);  // (addCycle may drop a collinear one)
  for (const WarpNode& n : nodes) CHECK(both.fwd(n.src) == n.dst);
}

TEST_CASE("GL.2 groove modes: rotation is the mode index, brightest to darkest in generator order") {
  const Ticks bar = 4 * kPpq;
  const std::vector<std::string> want = {"LsLssLss", "LssLsLss", "LssLssLs", "sLsLssLs", "sLssLsLs", "sLssLssL", "ssLsLssL", "ssLssLsL"};
  CHECK(grooveModeCount(GrooveMos{3, 5, 0}) == 8);
  for (int32_t k = 0; k < 8; ++k) CHECK(grooveWord(mos(bar, 3, 5, 1.0 / 3.0, k)) == want[static_cast<size_t>(k)]);
  // 5L 2s: the diatonic modes, Lydian first (LLLsLLs) … Locrian last; the ticket's LLLsLLs → LsLLsLL is four modes on
  // (Lydian, Ionian, Mixolydian, Dorian, Aeolian: one generator each).
  CHECK(grooveWord(mos(7 * 840, 5, 2, 1.0 / 3.0, 0)) == "LLLsLLs");
  CHECK(grooveWord(mos(7 * 840, 5, 2, 1.0 / 3.0, 1)) == "LLsLLLs");
  CHECK(grooveWord(mos(7 * 840, 5, 2, 1.0 / 3.0, 6)) == "sLLsLLL");
  CHECK(grooveWord(mos(7 * 840, 5, 2, 1.0 / 3.0, 4)) == "LsLLsLL");
  // Not coprime: 4L 4s has two modes (LsLsLsLs, sLsLsLsL); rotation wraps by the mode count.
  CHECK(grooveModeCount(GrooveMos{4, 4, 0}) == 2);
  CHECK(grooveSetRotation(mos(bar, 4, 4, 0.2), 3).mos.rotation == 1);
  CHECK(grooveWord(mos(bar, 4, 4, 0.2, 1)) == "sLsLsLsL");
  // Left of centre the word is what sounds (the stored L steps are the short ones).
  CHECK(grooveWord(mos(bar, 3, 5, -1.0 / 3.0, 0)) == "sLsLLsLL");
  CHECK(grooveWord(grooveDivide(bar, 8)).empty());
  // Every mode is a distinct rotation of the one maximally even word.
  for (int32_t n = 2; n <= 16; ++n)
    for (const GrooveMos m : everyMos(n)) {
      std::vector<int32_t> offs;
      for (int32_t k = 0; k < grooveModeCount(m); ++k) offs.push_back(grooveModeOffset(m, k));
      std::sort(offs.begin(), offs.end());
      CHECK(std::adjacent_find(offs.begin(), offs.end()) == offs.end());
    }
}

TEST_CASE("GC.1 groove: the MOS list holds one entry per family; a pick keeps the side that sounds") {
  CHECK(grooveMosList(7) == std::vector<GrooveMos>{{1, 6, 0}, {2, 5, 0}, {3, 4, 0}});
  CHECK(grooveMosList(8) == std::vector<GrooveMos>{{1, 7, 0}, {2, 6, 0}, {3, 5, 0}, {4, 4, 0}});
  CHECK(grooveMosList(17).size() == 8);
  CHECK(grooveMosList(64).size() == 32);
  const Ticks bar = 4 * kPpq;
  // Right of centre the list reads as stored; left of centre (the mirrored family sounds) it reads mirrored.
  const Groove g = mos(bar, 3, 5, 1.0 / 3.0);
  CHECK_FALSE(grooveMosMirrored(g));
  CHECK(grooveMosPairShown(g, {1, 7, 0}) == GrooveMos{1, 7, 0});
  const Groove left = grooveSetHardness(g, -1.0 / 3.0);
  CHECK(grooveMosMirrored(left));
  CHECK(grooveMosLabel(grooveMosPairShown(left, {1, 7, 0})) == "7L 1s");
  CHECK(grooveMosLabel(grooveMosPairShown(left, {3, 5, 0})) == "5L 3s");
  CHECK(grooveMosPairShown(left, {4, 4, 0}) == GrooveMos{4, 4, 0});
  CHECK(grooveMosPairShown(left, {3, 5, 0}).nL == grooveSoundingMos(left).nL);
  // A stored nL > nS (a valid document) reads mirrored right of centre.
  const Groove stored53 = mos(bar, 5, 3, 1.0 / 3.0);
  REQUIRE(grooveIsNormal(stored53));
  CHECK(stored53.mos == GrooveMos{5, 3, 0});
  CHECK(grooveMosMirrored(stored53));
  // Picking the family it already is (either orientation) changes nothing.
  CHECK(grooveIsMosFamily(g, {5, 3, 0}));
  CHECK(grooveSetMosPair(g, 5, 3) == g);
  CHECK(grooveSetMosPair(stored53, 3, 5) == stored53);
  CHECK(grooveSetMosPair(left, 3, 5) == left);
  // Another family: stored a ≤ b, sounding on the side the list showed (the hardness's magnitude kept).
  const Groove p = grooveSetMosPair(left, 2, 6);
  CHECK(p.mos == GrooveMos{2, 6, 0});
  CHECK(p.hardness == doctest::Approx(-1.0 / 3.0));
  CHECK(grooveMosLabel(grooveSoundingMos(p)) == "6L 2s");
  const Groove q = grooveSetMosPair(stored53, 1, 7);
  CHECK(q.mos == GrooveMos{1, 7, 0});
  CHECK(q.hardness < 0.0f);
  CHECK(grooveMosLabel(grooveSoundingMos(q)) == "7L 1s");
  // From a plain division: the stored pair at 2:1; 4L 4s keeps a positive hardness (swing, not its mirror).
  const Groove fromEven = grooveSetMosPair(grooveDivide(bar, 8), 5, 3);
  CHECK(fromEven.mos == GrooveMos{3, 5, 0});
  CHECK(fromEven.hardness == grooveHardnessOfRatio(2, 1));
  CHECK(grooveSetMosPair(left, 4, 4).hardness > 0.0f);
  // Not a pair of the divisions: no MOS.
  CHECK_FALSE(grooveSetMosPair(g, 2, 2).mos.on());
}

TEST_CASE("GU3.1 groove: a new one and a new step count start on a half-and-half MOS at 1:1, which is the plain division to the ear") {
  const Ticks bar = 4 * kPpq;
  for (int32_t n = 2; n <= kMaxGrooveDivisions; ++n) {
    CAPTURE(n);
    const Groove g = grooveStart(bar, n), even = grooveDivide(bar, n);
    CHECK(g.mos == GrooveMos{(n + 1) / 2, n / 2, 0});
    CHECK(g.hardness == 0.0f);
    CHECK(grooveIsNormal(g));
    // The picker has that family for every n.
    const std::vector<GrooveMos> list = grooveMosList(n);
    CHECK(std::any_of(list.begin(), list.end(), [&](const GrooveMos& m) { return grooveIsMosFamily(g, m); }));
    // Nothing moves, and nothing is there to run: no cycle table, as for the plain division.
    CHECK(grooveNodes(g) == grooveNodes(even));
    CHECK(grooveIsStraight(g));
    WarpPool pool;
    CHECK(addGrooveCycle(pool, g) == kIdentityCycle);
    CHECK(addGrooveCycle(pool, GrooveLayers{g, grooveStart(bar / n, 3)}) == kIdentityCycle);
    const GrooveFigure a = grooveFigure(g, bar), b = grooveFigure(even, bar);  // (what the Drum Sequencer reads)
    CHECK(a.dst == b.dst);
    CHECK(a.cls == b.cls);
    // A swing on it is the swing of a plain division.
    CHECK(grooveNodes(grooveSwing(g, 0.3)) == grooveNodes(grooveSwing(even, 0.3)));
    // One move of the hardness makes it uneven; with two steps that is swing.
    CHECK_FALSE(grooveIsStraight(grooveSetHardness(g, 1.0 / 3.0)));
  }
  CHECK(dsts(grooveSetHardness(grooveStart(kPpq, 2), 1.0 / 3.0)) == dsts(grooveSwing(grooveDivide(kPpq, 2), 1.0 / 3.0)));
  CHECK(grooveWord(grooveStart(bar, 8)) == "LsLsLsLs");
  CHECK(grooveStart(bar, 1) == grooveDivide(bar, 1));  // one step has no MOS
  CHECK(grooveStart(0, 4) == grooveDivide(0, 4));
  CHECK(grooveStart(5, 12).mos == GrooveMos{3, 2, 0});  // (a period of five ticks holds five steps)
}

TEST_CASE("GU3.1 groove: a new step count keeps the hardness, either side, the swing and the amount; from Even it comes to 1:1") {
  const Ticks bar = 4 * kPpq;
  for (const double h : {1.0 / 3.0, -0.5, 0.0}) {
    CAPTURE(h);
    Groove g = grooveSwing(mos(bar, 3, 5, h, 2), 0.2);
    g.amount = 0.6f;
    for (const int32_t n : {2, 7, 9, 12}) {
      const Groove s = grooveSetDivisions(g, n);
      CHECK(s.divisions == n);
      CHECK(s.mos == grooveStartMos(n));
      CHECK(s.hardness == g.hardness);
      CHECK(s.swing == g.swing);
      CHECK(s.amount == g.amount);
      CHECK(grooveIsNormal(s));
    }
    CHECK(grooveSetDivisions(g, 8) == g);  // the same count: nothing
  }
  const Groove even = grooveDivide(bar, 8);
  CHECK(grooveSetDivisions(even, 7) == grooveStart(bar, 7));
  CHECK(grooveSetDivisions(even, 8) == even);
  CHECK(grooveSetDivisions(grooveDivide(5, 3), 60) == grooveStart(5, 5));
}
