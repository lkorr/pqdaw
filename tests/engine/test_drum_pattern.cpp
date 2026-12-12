// DR.2 — the Drum Sequencer's pattern kernel (pq/engine/drum_pattern.h, docs/plans/DR.md):
//   - the mapping against lattice's own GrooveMapper engine (tests/engine/fixtures/drum_pattern_map.json, written by
//     tools/fixtures/drum_pattern_fixtures.mjs): `gridAt` features and all nine `mapBase` role rows on every fixture
//     (same steps, velocities within 1e-4);
//   - the phrase layer against lattice `realise` with its dice forced (drum_pattern_song.json): whole bars, event by
//     event, wherever the port keeps lattice's order of draws; the bars that differ by design (the first bar of a
//     phrase after an anticipated or moved crash, subdivision velocities) are compared by what must still hold;
//   - properties of the deterministic phrase layer (fills, crashes, ties, thinning, flams, Linear, lanes, subdivide);
//   - determinism, the event bound, the param table, RtScope on drumBar.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "pq/core/alloc_trap.h"
#include "pq/engine/drum_pattern.h"

namespace {

namespace e = pq::engine;
using nlohmann::json;

json loadFixture(const char* name) {
  std::ifstream in(std::string(PQ_TEST_DATA_DIR) + "/engine/fixtures/" + name, std::ios::binary);
  REQUIRE(in.good());
  return json::parse(in);
}

e::DrumFigure figureOf(const json& j) {
  e::DrumFigure f;
  f.n = static_cast<int32_t>(j["phase"].size());
  for (int32_t i = 0; i < f.n; ++i) {
    f.phase[static_cast<size_t>(i)] = j["phase"][static_cast<size_t>(i)].get<double>();
    f.cls[static_cast<size_t>(i)] = j["cls"][static_cast<size_t>(i)].get<uint8_t>();
    f.amp[static_cast<size_t>(i)] = j["amp"][static_cast<size_t>(i)].get<float>();
  }
  return f;
}
e::DrumFrame frameOf(const json& j) {
  e::DrumFrame fr;
  fr.beats = j["beats"].get<int32_t>();
  fr.groups.count = static_cast<int32_t>(j["groups"].size());
  fr.groups.size.fill(0);
  for (int32_t k = 0; k < fr.groups.count; ++k) fr.groups.size[static_cast<size_t>(k)] = j["groups"][static_cast<size_t>(k)].get<uint8_t>();
  fr.barMs = j["barMs"].get<double>();
  return fr;
}

bool near(double a, double b, double tol) { return std::abs(a - b) <= tol * std::max(1.0, std::abs(b)); }

// A straight or two-class figure for the property tests: gaps (in any unit) → phases; the longer gap is class 0.
e::DrumFigure figureFromGaps(const std::vector<double>& gaps) {
  e::DrumFigure f;
  f.n = static_cast<int32_t>(gaps.size());
  double sum = 0.0, longest = 0.0;
  for (const double g : gaps) {
    sum += g;
    longest = std::max(longest, g);
  }
  double at = 0.0;
  for (int32_t i = 0; i < f.n; ++i) {
    f.phase[static_cast<size_t>(i)] = at / sum;
    f.cls[static_cast<size_t>(i)] = gaps[static_cast<size_t>(i)] < longest - 1e-9 ? 1 : 0;
    f.amp[static_cast<size_t>(i)] = 1.0f;
    at += gaps[static_cast<size_t>(i)];
  }
  return f;
}
std::vector<double> mosGaps(int32_t nL, int32_t nS, double L, double s) {
  const int32_t n = nL + nS;
  std::vector<double> g;
  for (int32_t i = 0; i < n; ++i) g.push_back((i + 1) * nL / n - i * nL / n == 1 ? L : s);
  return g;
}

// Runs a phrase: the last bar first (its carry is what the looping phrase's first bar sees), then bars 0 … n − 1.
std::vector<e::DrumBar> runPhrase(const e::DrumFigure& fig, const e::DrumFrame& fr, const e::DrumParams& p, e::DrumKitShape kit) {
  std::vector<e::DrumBar> bars(static_cast<size_t>(p.phrase));
  e::DrumCarry carry;
  e::drumBar(fig, fr, p, kit, p.phrase - 1, carry, bars[0]);
  for (int32_t b = 0; b < p.phrase; ++b) e::drumBar(fig, fr, p, kit, b, carry, bars[static_cast<size_t>(b)]);
  return bars;
}

double circular(double a, double b) {
  const double d = std::abs(a - b);
  return std::min(d, 1.0 - d);
}
bool isKeeperRole(e::DrumRole r) { return r == e::DrumRole::Hat || r == e::DrumRole::Ride || r == e::DrumRole::Bell; }

}  // namespace

TEST_CASE("drum pattern (DR.2): the seeded generator and the beat groups are lattice's") {
  // mulberry32(7) and hashN(1, 2, 3) as Node prints them
  e::DrumRng r(7);
  CHECK(r.next() == 0.011704753153026104);
  CHECK(r.next() == 0.06195825757458806);
  CHECK(e::drumHash(1, 2, 3) == 3560289845u);
  CHECK(e::drumHash(-5, 0, 11) == 2314312785u);
  e::DrumRng g(123);
  CHECK(g.gauss() == doctest::Approx(-0.5320222885627299).epsilon(1e-14));
  CHECK(e::drumHash(5, 0, 11) == e::drumHash(5, 0, 11));
  CHECK(e::drumHash(5, 0, 11) != e::drumHash(6, 0, 11));

  auto groups = [](std::string_view text, int32_t beats) {
    const e::DrumGroups g = e::parseDrumGroups(text, beats);
    std::vector<int> v;
    for (int32_t k = 0; k < g.count; ++k) v.push_back(g.size[static_cast<size_t>(k)]);
    return v;
  };
  // lattice engine.test.ts "beat groups"
  CHECK(groups("auto", 4) == std::vector<int>{2, 2});
  CHECK(groups("auto", 7) == std::vector<int>{3, 2, 2});
  CHECK(groups("2+3", 5) == std::vector<int>{2, 3});
  CHECK(groups("2+2", 5) == std::vector<int>{3, 2});
  CHECK(groups("Auto", 6) == std::vector<int>{2, 2, 2});
  CHECK(groups("3 + 2, 2", 7) == std::vector<int>{3, 2, 2});
  CHECK(groups("", 3) == std::vector<int>{3});
  CHECK(groups("auto", 1) == std::vector<int>{1});
  CHECK(groups("2.5+1.5", 4) == std::vector<int>{2, 2});  // not whole numbers: Auto
  CHECK(groups("4+4+4+4+4", 20) == std::vector<int>{2, 2, 2, 2, 2, 2, 2, 2});  // beats are capped at 16
}

TEST_CASE("drum pattern (DR.2): step features and the nine role rows equal lattice's gridAt / mapBase on every fixture") {
  const json fx = loadFixture("drum_pattern_map.json");
  REQUIRE(fx["modes"].size() == static_cast<size_t>(e::kDrumFeelCount));
  int32_t cases = 0, featureMismatches = 0, stepMismatches = 0, velocityMismatches = 0;
  std::string first;
  auto note = [&](const std::string& what) {
    if (first.empty()) first = what;
  };
  for (const json& jf : fx["figures"]) {
    const std::string name = jf["name"].get<std::string>();
    const e::DrumFigure fig = figureOf(jf);
    const e::DrumFrame fr = frameOf(jf);
    {  // the text the fixture's groups came from parses to them
      const e::DrumGroups parsed = e::parseDrumGroups(jf["groupsText"].get<std::string>(), fr.beats);
      CHECK(parsed.count == fr.groups.count);
      for (int32_t k = 0; k < parsed.count; ++k) CHECK(parsed.size[static_cast<size_t>(k)] == fr.groups.size[static_cast<size_t>(k)]);
    }
    e::DrumGrid grid;
    e::drumGrid(fig, fr, grid);
    CHECK(grid.n == fig.n);
    CHECK(near(grid.ratio, jf["ratio"].get<double>(), 2e-6));
    CHECK(near(grid.lam, jf["lam"].get<double>(), 2e-6));
    CHECK(near(grid.fields.stepBlend, jf["bElem"].get<double>(), 2e-6));
    for (size_t k = 0; k < 5; ++k) CHECK(near(grid.regime[k], jf["regime"][k].get<double>(), 2e-6));
    const json& F = jf["features"];
    auto feature = [&](const char* key, auto value) {
      for (int32_t i = 0; i < grid.n; ++i) {
        const double want = F[key][static_cast<size_t>(i)].get<double>();
        const double got = static_cast<double>(value(static_cast<size_t>(i)));
        if (!near(got, want, 2e-6)) {
          ++featureMismatches;
          note(name + ": feature " + key + " step " + std::to_string(i) + " got " + std::to_string(got) + " want " + std::to_string(want));
        }
      }
    };
    feature("post", [&](size_t i) { return grid.post[i]; });
    feature("pre", [&](size_t i) { return grid.pre[i]; });
    feature("postN", [&](size_t i) { return grid.postN[i]; });
    feature("shortN", [&](size_t i) { return grid.shortN[i]; });
    feature("isS", [&](size_t i) { return grid.isS[i]; });
    feature("isL", [&](size_t i) { return grid.isL[i]; });
    feature("arrival", [&](size_t i) { return grid.arrival[i]; });
    feature("depth", [&](size_t i) { return grid.depth[i]; });
    feature("dN", [&](size_t i) { return grid.dN[i]; });
    feature("dev", [&](size_t i) { return grid.dev[i]; });
    feature("W", [&](size_t i) { return grid.W[i]; });
    feature("A", [&](size_t i) { return grid.A[i]; });
    feature("C", [&](size_t i) { return grid.C[i]; });
    feature("Lf", [&](size_t i) { return grid.Lf[i]; });
    feature("cons", [&](size_t i) { return grid.cons[i]; });
    feature("amb", [&](size_t i) { return grid.amb[i]; });

    for (const json& c : jf["cases"]) {
      ++cases;
      e::DrumRoles roles;
      e::drumRoles(grid, static_cast<e::DrumFeel>(c["mode"].get<int>()), c["density"].get<double>(), c["ghost"].get<double>(),
                   c["open"].get<double>(), c["seed"].get<uint32_t>(), roles);
      // fixture rows in lattice BASE_KEYS order
      const e::DrumRoles::Row* rows[9] = {&roles.anchor, &roles.anchor2, &roles.counter, &roles.ghost, &roles.flow,
                                          &roles.flow2,  &roles.lift,    &roles.color,   &roles.color2};
      static const char* const kNames[9] = {"anchor", "anchor2", "counter", "ghost", "flow", "flow2", "lift", "color", "color2"};
      for (size_t r = 0; r < 9; ++r)
        for (int32_t i = 0; i < grid.n; ++i) {
          const double want = c["roles"][r][static_cast<size_t>(i)].get<double>();
          const double got = (*rows[r])[static_cast<size_t>(i)];
          const std::string where = name + " mode " + std::to_string(c["mode"].get<int>()) + " density " +
                                    std::to_string(c["density"].get<double>()) + " ghost " + std::to_string(c["ghost"].get<double>()) +
                                    " seed " + std::to_string(c["seed"].get<uint32_t>()) + ": " + kNames[r] + " step " + std::to_string(i);
          if ((want != 0.0) != (got != 0.0)) {
            ++stepMismatches;
            note(where + (got != 0.0 ? " plays, lattice rests" : " rests, lattice plays"));
          } else if (std::abs(want - got) > 1e-4) {
            ++velocityMismatches;
            note(where + " velocity " + std::to_string(got) + " want " + std::to_string(want));
          }
        }
    }
  }
  INFO("first mismatch: " << first);
  CHECK(cases == 14 * 7 * 3 * 2 * 2);
  CHECK(featureMismatches == 0);
  CHECK(stepMismatches == 0);
  CHECK(velocityMismatches == 0);
}

TEST_CASE("drum pattern (DR.2): whole bars equal lattice's realise where the port keeps its draws") {
  const json fx = loadFixture("drum_pattern_song.json");
  int32_t barsCompared = 0, barsByDesign = 0, mismatches = 0;
  std::string first;
  auto fail = [&](const std::string& what) {
    ++mismatches;
    if (first.empty()) first = what;
  };
  for (const json& run : fx["runs"]) {
    const e::DrumFigure fig = figureOf(run);
    const e::DrumFrame fr = frameOf(run);
    const json& k = run["knobs"];
    e::DrumParams p;
    p.feel = static_cast<e::DrumFeel>(k["feel"].get<int>());
    p.density = k["density"].get<float>();
    p.ghosts = k["ghosts"].get<float>();
    p.open = k["open"].get<float>();
    p.subdivide = k["subdivide"].get<float>();
    p.fill = k["fill"].get<float>();
    p.flam = k["flam"].get<float>();
    p.humanise = k["humanise"].get<float>();
    p.phrase = k["phrase"].get<int32_t>();
    p.linear = k["linear"].get<bool>();
    p.seed = k["seed"].get<int32_t>();
    auto lane = [](const std::string& s) {
      if (s == "auto") return e::DrumLane::Auto;
      if (s == "off") return e::DrumLane::Off;
      REQUIRE(s == "perc");
      return e::drumLane(e::DrumRole::Perc);
    };
    p.laneL = lane(k["laneL"].get<std::string>());
    p.laneS = lane(k["laneS"].get<std::string>());
    e::DrumKitShape kit;
    for (const e::DrumRole r : {e::DrumRole::Kick, e::DrumRole::Snare, e::DrumRole::OpenHat, e::DrumRole::Bell, e::DrumRole::Perc,
                                e::DrumRole::Perc2, e::DrumRole::Shaker})
      kit.set(r);
    if (run["kit"]["hat"].get<bool>()) kit.set(e::DrumRole::Hat);
    if (run["kit"]["ride"].get<bool>()) kit.set(e::DrumRole::Ride);
    if (run["kit"]["crash"].get<bool>()) kit.set(e::DrumRole::Crash);
    kit.toms = run["kit"]["toms"].get<uint8_t>();
    if (kit.toms > 0) kit.set(e::DrumRole::Tom);
    const bool subdivided = p.subdivide > 0.0f;  // subdivision velocities are seeded per step here, per bar in lattice

    const std::vector<e::DrumBar> bars = runPhrase(fig, fr, p, kit);
    REQUIRE(bars.size() == run["bars"].size());
    for (size_t b = 0; b < bars.size(); ++b) {
      const e::DrumBar& bar = bars[b];
      const json& want = run["bars"][b];
      const std::string where = run["figure"].get<std::string>() + " / " + run["config"].get<std::string>() + " / feel " +
                                std::to_string(k["feel"].get<int>()) + " / bar " + std::to_string(b);
      if (bar.fill != want["fill"].get<bool>()) fail(where + ": fill");
      if (bar.anticipated != want["anticipated"].get<bool>()) fail(where + ": anticipated");
      if (bar.tied != want["tied"].get<bool>()) fail(where + ": tied");
      const int32_t crashAt = want["crashAt"].get<int32_t>();
      if (bar.tied && b == 0) {
        // By design: lattice places a crash on the phrase's 1 and removes it again (which shifts its humanise draws); here
        // the tied bar never gets one. What must hold: the 1's kick, crash and cymbals rest.
        ++barsByDesign;
        for (int32_t q = 0; q < bar.count; ++q) {
          const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
          const bool held = ev.role == e::DrumRole::Kick || ev.role == e::DrumRole::Crash || isKeeperRole(ev.role) ||
                            ev.role == e::DrumRole::OpenHat;
          if (ev.step == 0 && held && (ev.flags & e::kDrumEventFoot) == 0) fail(where + ": the tied 1 plays");
          if (ev.role == e::DrumRole::Crash && !bar.anticipated) fail(where + ": a crash in a tied bar");
        }
        continue;
      }
      if (bar.crashStep != crashAt) fail(where + ": crash step " + std::to_string(bar.crashStep) + " want " + std::to_string(crashAt));
      if (b == 0 && crashAt > 0 && !bar.anticipated) {
        // By design: lattice crashes on the 1 first and moves the crash to the landing step after humanising; here
        // the crash is placed on the landing step at once. The landing step itself is checked above.
        ++barsByDesign;
        continue;
      }
      ++barsCompared;
      const json& evs = want["events"];
      if (static_cast<size_t>(bar.count) != evs.size()) {
        fail(where + ": " + std::to_string(bar.count) + " events, lattice " + std::to_string(evs.size()));
        continue;
      }
      const int32_t lowestTom = std::max(0, static_cast<int32_t>(kit.toms) - 1);
      for (int32_t q = 0; q < bar.count; ++q) {
        const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
        const json& w = evs[static_cast<size_t>(q)];
        const std::string at = where + " event " + std::to_string(q);
        const int kind = w[4].get<int>();  // 0 step, 1 fill, 2 ornament
        const int flags = w[5].get<int>();
        const uint8_t wantFlags = static_cast<uint8_t>(((flags & 1) != 0 ? e::kDrumEventGhost : 0) | ((flags & 2) != 0 ? e::kDrumEventFoot : 0) |
                                                       ((flags & 4) != 0 ? e::kDrumEventKeeperGhost : 0) |
                                                       (kind == 1 ? e::kDrumEventFill : 0) | (kind == 2 ? e::kDrumEventOrnament : 0));
        if (!near(ev.phase, w[0].get<double>(), 2e-6)) fail(at + ": phase " + std::to_string(ev.phase) + " want " + std::to_string(w[0].get<double>()));
        if (static_cast<int>(ev.role) != w[1].get<int>()) fail(at + ": role " + std::to_string(static_cast<int>(ev.role)) + " want " + std::to_string(w[1].get<int>()));
        if (ev.step != w[3].get<int>()) fail(at + ": step");
        if (ev.flags != wantFlags) fail(at + ": flags");
        if (ev.role == e::DrumRole::Tom && ev.tomIndex != std::min(w[6].get<int32_t>(), lowestTom)) fail(at + ": tom index");
        const bool ornamentVelocity = subdivided && kind == 2;
        if (!ornamentVelocity && std::abs(ev.velocity - w[2].get<double>()) > 1e-4)
          fail(at + ": velocity " + std::to_string(ev.velocity) + " want " + std::to_string(w[2].get<double>()));
        if (std::abs(ev.offsetMs - (w[7].get<double>() + w[8].get<double>())) > 2e-3)
          fail(at + ": offset " + std::to_string(ev.offsetMs) + " want " + std::to_string(w[7].get<double>() + w[8].get<double>()));
      }
    }
  }
  INFO("first mismatch: " << first);
  MESSAGE("bars equal to lattice event by event: " << barsCompared << "; different by design (checked by rule): " << barsByDesign);
  CHECK(barsCompared > 300);
  CHECK(mismatches == 0);
}

TEST_CASE("drum pattern (DR.2): the deterministic phrase layer") {
  const e::DrumKitShape full = e::drumFullKit(3);
  e::DrumFrame fr;  // 4 beats, 2 + 2, 2 s
  const std::vector<e::DrumFigure> figures = {e::drumStraightFigure(16), e::drumStraightFigure(8), figureFromGaps(mosGaps(3, 5, 2, 1)),
                                              figureFromGaps({2, 1, 2, 1, 2, 1, 2, 1}), e::drumStraightFigure(12)};

  SUBCASE("a fill at every phrase end, inner fills only in long phrases with Fill ≥ 1, none at Fill 0") {
    e::DrumParams p;
    for (const int32_t phrase : {1, 2, 4, 8, 16}) {
      p.phrase = phrase;
      p.fill = 1.0f;
      for (int32_t b = 0; b < phrase; ++b) {
        const double beats = e::drumFillBeats(p, b);
        const bool half = phrase >= 4 && b == phrase / 2 - 1;
        const bool quarter = phrase >= 8 && (b == phrase / 4 - 1 || b == 3 * phrase / 4 - 1);
        if (b == phrase - 1) {
          CHECK(beats == 1.0);
        } else if (half || quarter) {
          CHECK(beats == doctest::Approx(0.6));
        } else {
          CHECK(beats == 0.0);
        }
        CHECK(e::drumFillBeats(p, b + 3 * phrase) == beats);  // bars count modulo the phrase
      }
      p.fill = 0.5f;  // short fills: only the phrase end
      for (int32_t b = 0; b < phrase; ++b) CHECK(e::drumFillBeats(p, b) == (b == phrase - 1 ? 0.5 : 0.0));
      p.fill = 0.0f;
      for (int32_t b = 0; b < phrase; ++b) CHECK(e::drumFillBeats(p, b) == 0.0);
    }
    p = e::DrumParams{};
    p.fill = 0.0f;
    for (const e::DrumBar& bar : runPhrase(figures[0], fr, p, full)) {
      CHECK_FALSE(bar.fill);
      for (int32_t q = 0; q < bar.count; ++q) CHECK((bar.events[static_cast<size_t>(q)].flags & e::kDrumEventFill) == 0);
    }
  }

  SUBCASE("a fill clears the drums and cymbals under it, toms run high → low, the velocity rises to the landing") {
    int32_t fills = 0, tomFills = 0;
    for (const e::DrumFigure& fig : figures)
      for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel)
        for (const int32_t seed : {1, 2, 3, 4}) {
          e::DrumParams p;
          p.feel = static_cast<e::DrumFeel>(feel);
          p.seed = seed;
          p.fill = 2.0f;
          p.humanise = 0.0f;
          p.phrase = 2;
          const std::vector<e::DrumBar> bars = runPhrase(fig, fr, p, full);
          const e::DrumBar& bar = bars[1];
          REQUIRE(bar.fill);
          ++fills;
          const double t0 = 1.0 - 2.0 / fr.beats;
          std::vector<const e::DrumEvent*> notes;  // the fill's snare / tom notes, in time order
          int32_t lastTom = -1;
          for (int32_t q = 0; q < bar.count; ++q) {
            const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
            if (q > 0) CHECK(ev.phase >= bar.events[static_cast<size_t>(q - 1)].phase);
            const bool isFill = (ev.flags & e::kDrumEventFill) != 0;
            const bool plays = ev.role == e::DrumRole::Shaker || ev.role == e::DrumRole::Perc || ev.role == e::DrumRole::Perc2;
            if (ev.phase >= t0 && !isFill && !plays) {
              // only the anticipated crash and its kick may sit inside the fill
              CHECK(bar.anticipated);
              CHECK(ev.step == fig.n - 1);
              CHECK((ev.role == e::DrumRole::Crash || ev.role == e::DrumRole::Kick));
            }
            if (isFill) CHECK(ev.phase >= t0 - 1e-9);
            if (isFill && (ev.role == e::DrumRole::Snare || ev.role == e::DrumRole::Tom)) notes.push_back(&ev);
            if (isFill && ev.role == e::DrumRole::Tom) {
              CHECK(ev.tomIndex >= lastTom);  // 0 = the highest tom
              CHECK(ev.tomIndex < 3);
              lastTom = ev.tomIndex;
            }
          }
          tomFills += lastTom >= 0 ? 1 : 0;
          REQUIRE(notes.size() >= 2);
          // crescendo: the line under the accents rises (velocity minus the hand-group accent pattern is monotone in
          // time), so the last note is louder than the first and the second half louder than the first half
          CHECK(notes.back()->velocity > notes.front()->velocity - 0.13f);
          double firstHalf = 0.0, secondHalf = 0.0;
          const size_t h = notes.size() / 2;
          for (size_t q = 0; q < h; ++q) firstHalf += notes[q]->velocity;
          for (size_t q = notes.size() - h; q < notes.size(); ++q) secondHalf += notes[q]->velocity;
          CHECK(secondHalf > firstHalf);
        }
    CHECK(fills == 5 * 7 * 4);
    CHECK(tomFills > fills / 2);
  }

  SUBCASE("crash on the phrase start; Push / Tension put it on the last step and tie through the 1; no pad, no crash") {
    for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel) {
      e::DrumParams p;
      p.feel = static_cast<e::DrumFeel>(feel);
      p.phrase = 4;
      const bool anticipates = e::drumFeel(p.feel).land == e::DrumLanding::Anticipate;
      const std::vector<e::DrumBar> bars = runPhrase(figures[0], fr, p, full);
      for (size_t b = 0; b < bars.size(); ++b) {
        const e::DrumBar& bar = bars[b];
        int32_t crashes = 0;
        for (int32_t q = 0; q < bar.count; ++q) crashes += bar.events[static_cast<size_t>(q)].role == e::DrumRole::Crash ? 1 : 0;
        const bool endsInFill = b == 1 || b == 3;  // Fill 1 in a 4-bar phrase: its half and its end
        const bool afterFill = b == 0 || b == 2;
        CHECK(bar.fill == endsInFill);
        CHECK(bar.anticipated == (endsInFill && anticipates));
        CHECK(bar.tied == (afterFill && anticipates));
        if (anticipates) {
          CHECK(crashes == (endsInFill ? 1 : 0));
          if (endsInFill) CHECK(bar.crashStep == 15);
        } else {
          CHECK(crashes == (afterFill ? 1 : 0));
          if (afterFill) CHECK(bar.crashStep >= 0);
          if (afterFill && e::drumFeel(p.feel).land == e::DrumLanding::One) CHECK(bar.crashStep == 0);
          if (afterFill && e::drumFeel(p.feel).land == e::DrumLanding::Late) CHECK(bar.crashStep == 1);
        }
        if (bar.crashStep >= 0) {  // a kick under the crash, no hat / ride on its step
          bool kick = false;
          for (int32_t q = 0; q < bar.count; ++q) {
            const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
            if (ev.step != bar.crashStep) continue;
            kick = kick || ev.role == e::DrumRole::Kick;
            CHECK_FALSE(((isKeeperRole(ev.role) || ev.role == e::DrumRole::OpenHat) && (ev.flags & e::kDrumEventFoot) == 0));
          }
          CHECK(kick);
        }
      }
      // the first bar of a gate (nothing before it): a crash on the 1 whatever the feel
      e::DrumCarry fresh;
      e::DrumBar firstBar;
      e::drumBar(figures[0], fr, p, full, 0, fresh, firstBar);
      CHECK(firstBar.crashStep == 0);
      CHECK_FALSE(firstBar.tied);
      // a kit without a Crash pad: no crash, no anticipation, no tie
      e::DrumKitShape noCrash = full;
      noCrash.roles = static_cast<uint16_t>(noCrash.roles & ~(1u << static_cast<uint32_t>(e::DrumRole::Crash)));
      for (const e::DrumBar& bar : runPhrase(figures[0], fr, p, noCrash)) {
        CHECK(bar.crashStep == -1);
        CHECK_FALSE(bar.anticipated);
        CHECK_FALSE(bar.tied);
        for (int32_t q = 0; q < bar.count; ++q) CHECK(bar.events[static_cast<size_t>(q)].role != e::DrumRole::Crash);
      }
    }
  }

  SUBCASE("after thinning no two keeper notes are closer than 95 ms, at any tempo") {
    for (const double barMs : {600.0, 1000.0, 2000.0, 4000.0, 9000.0})
      for (const e::DrumFigure& fig : figures)
        for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel)
          for (const float density : {1.0f, 2.0f}) {
            e::DrumParams p;
            p.feel = static_cast<e::DrumFeel>(feel);
            p.density = density;
            p.subdivide = 1.0f;
            p.phrase = 2;
            e::DrumFrame f2 = fr;
            f2.barMs = barMs;
            for (const e::DrumBar& bar : runPhrase(fig, f2, p, full)) {
              std::vector<double> keeper;
              for (int32_t q = 0; q < bar.count; ++q) {
                const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
                if (isKeeperRole(ev.role) && (ev.flags & e::kDrumEventFoot) == 0) keeper.push_back(ev.phase);
              }
              bool ok = true;
              for (size_t a = 0; a < keeper.size(); ++a)
                for (size_t c = a + 1; c < keeper.size(); ++c) ok = ok && circular(keeper[a], keeper[c]) * barMs >= 95.0 - 1e-6;
              CHECK(ok);
            }
          }
  }

  SUBCASE("flam offsets follow the feel's sign table; a drum alone on its step is not moved") {
    for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel)
      for (const e::DrumFigure& fig : figures) {
        e::DrumParams p;
        p.feel = static_cast<e::DrumFeel>(feel);
        p.humanise = 0.0f;  // the offset is the flam alone
        p.fill = 0.0f;
        p.flam = 1.5f;
        const e::DrumCouple& c = e::drumFeel(p.feel).couple;
        auto dir = [&](e::DrumRole r) {
          switch (r) {
            case e::DrumRole::Kick: return c.kick;
            case e::DrumRole::Snare: return c.snare;
            case e::DrumRole::OpenHat: return c.open;
            case e::DrumRole::Tom: return c.tom;
            case e::DrumRole::Perc: return c.perc;
            case e::DrumRole::Perc2: return c.perc2;
            case e::DrumRole::Shaker: return c.shaker;
            case e::DrumRole::Crash: return c.crash;
            default: return c.keeper;
          }
        };
        e::DrumCarry carry;
        e::DrumBar bar;
        e::drumBar(fig, fr, p, full, 1, carry, bar);
        int32_t moved = 0;
        for (int32_t q = 0; q < bar.count; ++q) {
          const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
          if (ev.step < 0) {
            CHECK(ev.offsetMs == 0.0f);
            continue;
          }
          uint32_t rows = 0;
          for (int32_t o = 0; o < bar.count; ++o)
            if (bar.events[static_cast<size_t>(o)].step == ev.step) rows |= 1u << static_cast<uint32_t>(bar.events[static_cast<size_t>(o)].role);
          const double d = dir(ev.role);
          if ((rows & (rows - 1)) == 0 || d == 0.0) {
            CHECK(ev.offsetMs == 0.0f);
          } else {
            CHECK((ev.offsetMs > 0.0f) == (d > 0.0));
            CHECK(std::abs(ev.offsetMs) <= 60.0 * 1.5 * std::abs(d) * (1.0 + 0.25) + 1e-3);
            ++moved;
          }
        }
        CHECK(moved > 0);
        p.flam = 0.0f;
        e::drumBar(fig, fr, p, full, 1, carry, bar);
        for (int32_t q = 0; q < bar.count; ++q) CHECK(bar.events[static_cast<size_t>(q)].offsetMs == 0.0f);
      }
  }

  SUBCASE("Linear leaves at most one event per 12 ms, and keeps the kicks") {
    for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel)
      for (const e::DrumFigure& fig : figures) {
        e::DrumParams p;
        p.feel = static_cast<e::DrumFeel>(feel);
        p.fill = 0.0f;
        e::DrumCarry carry;
        e::DrumBar stacked, linear;
        e::drumBar(fig, fr, p, full, 1, carry, stacked);
        p.linear = true;
        e::drumBar(fig, fr, p, full, 1, carry, linear);
        CHECK(linear.count < stacked.count);
        bool ok = true;
        for (int32_t a = 0; a < linear.count; ++a)
          for (int32_t c = a + 1; c < linear.count; ++c)
            ok = ok && circular(linear.events[static_cast<size_t>(a)].phase, linear.events[static_cast<size_t>(c)].phase) * fr.barMs >= 12.0;
        CHECK(ok);
        auto kicks = [](const e::DrumBar& bar) {
          int32_t n = 0;
          for (int32_t q = 0; q < bar.count; ++q) n += bar.events[static_cast<size_t>(q)].role == e::DrumRole::Kick ? 1 : 0;
          return n;
        };
        CHECK(kicks(linear) == kicks(stacked));
      }
  }

  SUBCASE("Density moves the keeper to the Ride (if there is one), with a foot hat under the snares") {
    e::DrumParams p;
    p.fill = 0.0f;
    auto count = [](const e::DrumBar& bar, e::DrumRole role, bool foot) {
      int32_t n = 0;
      for (int32_t q = 0; q < bar.count; ++q) {
        const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
        n += ev.role == role && ((ev.flags & e::kDrumEventFoot) != 0) == foot ? 1 : 0;
      }
      return n;
    };
    e::DrumCarry carry;
    e::DrumBar bar;
    p.density = 1.0f;
    e::drumBar(figures[0], fr, p, full, 1, carry, bar);
    CHECK(count(bar, e::DrumRole::Hat, false) > 4);
    CHECK(count(bar, e::DrumRole::Ride, false) == 0);
    CHECK(count(bar, e::DrumRole::Hat, true) == 0);
    p.density = 1.1f;
    e::drumBar(figures[0], fr, p, full, 1, carry, bar);
    CHECK(count(bar, e::DrumRole::Ride, false) + count(bar, e::DrumRole::Bell, false) > 4);
    CHECK(count(bar, e::DrumRole::Hat, false) == 0);
    CHECK(count(bar, e::DrumRole::Hat, true) >= 1);
    CHECK(count(bar, e::DrumRole::OpenHat, false) == 0);
    e::DrumKitShape noRide = full;
    noRide.roles = static_cast<uint16_t>(noRide.roles & ~(1u << static_cast<uint32_t>(e::DrumRole::Ride)));
    e::drumBar(figures[0], fr, p, noRide, 1, carry, bar);
    CHECK(count(bar, e::DrumRole::Hat, false) > 4);
    CHECK(count(bar, e::DrumRole::Ride, false) == 0);
  }

  SUBCASE("L steps / s steps: a class plays one role alone, or nothing") {
    const e::DrumFigure fig = figureFromGaps(mosGaps(3, 5, 2, 1));
    e::DrumParams p;
    p.fill = 0.0f;
    p.subdivide = 0.0f;
    p.laneL = e::drumLane(e::DrumRole::Tom);
    p.laneS = e::DrumLane::Off;
    e::DrumCarry carry;
    e::DrumBar bar;
    e::drumBar(fig, fr, p, full, 1, carry, bar);
    int32_t toms = 0;
    for (int32_t q = 0; q < bar.count; ++q) {
      const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
      if (ev.step < 0) continue;
      CHECK(fig.cls[static_cast<size_t>(ev.step)] == 0);  // short steps are silent
      CHECK(ev.role == e::DrumRole::Tom);
      CHECK(ev.tomIndex == 2);  // the lowest tom
      ++toms;
    }
    CHECK(toms == 3);
  }

  SUBCASE("Subdivide: the share of long steps the keeper splits; the choice is per step, the same in every bar") {
    e::DrumFrame slow = fr;
    slow.barMs = 3000.0;  // nothing is thinned
    struct Split {
      std::vector<int32_t> steps;  // the steps that got a subdivision
      int32_t keeperLong = 0;      // long steps the keeper plays (an open-hat step has no keeper note to split)
      float frac = 0.0f;           // where in its step the last subdivision sits
    };
    auto split = [&](const e::DrumFigure& fig, float amount, int32_t barInPhrase, int32_t seed) {
      e::DrumParams p;
      p.fill = 0.0f;
      p.subdivide = amount;
      p.seed = seed;
      p.phrase = 8;
      e::DrumCarry carry;
      e::DrumBar bar;
      e::drumBar(fig, slow, p, full, barInPhrase, carry, bar);
      Split out;
      for (int32_t q = 0; q < bar.count; ++q) {
        const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
        if (ev.step >= 0 && ev.role == e::DrumRole::Hat && fig.cls[static_cast<size_t>(ev.step)] == 0) ++out.keeperLong;
        if ((ev.flags & e::kDrumEventOrnament) == 0 || (ev.flags & e::kDrumEventKeeperGhost) != 0) continue;
        CHECK(ev.step == -1);
        CHECK(ev.role == e::DrumRole::Hat);
        CHECK(fig.cls[static_cast<size_t>(ev.parentStep)] == 0);  // only long steps split
        const size_t s = static_cast<size_t>(ev.parentStep);
        const double length = (ev.parentStep + 1 < fig.n ? fig.phase[s + 1] : 1.0) - fig.phase[s];
        CHECK(ev.phase == doctest::Approx(fig.phase[s] + ev.parentFrac * length).epsilon(1e-6));
        out.steps.push_back(ev.parentStep);
        out.frac = ev.parentFrac;
      }
      return out;
    };
    // six long steps of 1.5 mean steps (L:s = 3:1, so the growth clamps to 2 and the split is the middle)
    const e::DrumFigure fig = figureFromGaps({3, 1, 3, 1, 3, 1, 3, 1, 3, 1, 3, 1});
    CHECK(split(fig, 0.0f, 1, 3).steps.empty());
    const Split all = split(fig, 1.0f, 1, 3);
    CHECK(all.keeperLong >= 4);
    CHECK(static_cast<int32_t>(all.steps.size()) == all.keeperLong);  // Subdivide 1: every long keeper step
    CHECK(all.frac == doctest::Approx(0.5));
    int32_t total = 0, possible = 0;
    bool seedsDiffer = false;
    for (int32_t seed = 0; seed < 40; ++seed) {
      const Split half = split(fig, 0.5f, 1, seed);
      total += static_cast<int32_t>(half.steps.size());
      possible += half.keeperLong;
      for (int32_t b = 2; b < 8; ++b) CHECK(split(fig, 0.5f, b, seed).steps == half.steps);  // every bar the same
      const Split more = split(fig, 0.8f, 1, seed);  // a higher knob keeps what was split and adds
      CHECK(std::includes(more.steps.begin(), more.steps.end(), half.steps.begin(), half.steps.end()));
      seedsDiffer = seedsDiffer || half.steps != split(fig, 0.5f, 1, 0).steps;
    }
    CHECK(seedsDiffer);
    CHECK(total > possible * 0.35);
    CHECK(total < possible * 0.65);
    // 2L5s at 3:2: the long steps (1.31 mean steps) split at the golden point of the figure's own ratio, 1 / 1.5
    const Split golden = split(figureFromGaps(mosGaps(2, 5, 3, 2)), 1.0f, 1, 3);
    REQUIRE_FALSE(golden.steps.empty());
    CHECK(golden.frac == doctest::Approx(2.0 / 3.0));
  }

  SUBCASE("slow bars: soft keeper notes fill steps longer than the slow target") {
    e::DrumParams p;
    p.fill = 0.0f;
    p.subdivide = 0.0f;
    e::DrumFrame slow = fr;
    slow.barMs = 8000.0;  // 8 steps of 1 s: halves, then quarters (250 ms)
    e::DrumCarry carry;
    e::DrumBar bar;
    e::drumBar(e::drumStraightFigure(8), slow, p, full, 1, carry, bar);
    int32_t soft = 0;
    for (int32_t q = 0; q < bar.count; ++q) {
      const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
      if ((ev.flags & e::kDrumEventKeeperGhost) == 0) continue;
      ++soft;
      CHECK(ev.velocity < 0.3f);
      CHECK(std::fmod(ev.parentFrac * 4.0f + 1e-4f, 1.0f) < 1e-3f);  // on a quarter of its step
    }
    CHECK(soft >= 8);
    slow.barMs = 2000.0;  // 250 ms steps: none
    e::drumBar(e::drumStraightFigure(8), slow, p, full, 1, carry, bar);
    for (int32_t q = 0; q < bar.count; ++q) CHECK((bar.events[static_cast<size_t>(q)].flags & e::kDrumEventKeeperGhost) == 0);
  }
}

TEST_CASE("drum pattern (DR.2): the same inputs give the same bar; the Seed and the bar change it; events stay in bounds") {
  auto same = [](const e::DrumBar& a, const e::DrumBar& b) {
    if (a.count != b.count || a.fill != b.fill || a.crashStep != b.crashStep || a.tied != b.tied) return false;
    for (int32_t q = 0; q < a.count; ++q) {
      const e::DrumEvent& x = a.events[static_cast<size_t>(q)];
      const e::DrumEvent& y = b.events[static_cast<size_t>(q)];
      if (x.phase != y.phase || x.velocity != y.velocity || x.offsetMs != y.offsetMs || x.step != y.step || x.role != y.role ||
          x.flags != y.flags || x.tomIndex != y.tomIndex || x.parentStep != y.parentStep || x.parentFrac != y.parentFrac)
        return false;
    }
    return true;
  };
  const e::DrumKitShape kit = e::drumFullKit(3);
  e::DrumFrame fr;
  for (const int32_t n : {1, 2, 5, 16, 37, 64})
    for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel)
      for (const float density : {0.0f, 1.0f, 2.0f}) {
        const e::DrumFigure fig = e::drumStraightFigure(n);
        e::DrumParams p;
        p.feel = static_cast<e::DrumFeel>(feel);
        p.density = density;
        p.ghosts = 2.0f;
        p.open = 2.0f;
        p.subdivide = 1.0f;
        p.fill = 2.0f;
        p.seed = 11;
        auto a = std::make_unique<e::DrumBar>();
        auto b = std::make_unique<e::DrumBar>();
        for (int32_t bar = 0; bar < 4; ++bar) {
          e::DrumCarry ca, cb;
          e::drumBar(fig, fr, p, kit, bar, ca, *a);
          e::drumBar(fig, fr, p, kit, bar, cb, *b);
          CHECK(same(*a, *b));
          CHECK(ca.fill == cb.fill);
          CHECK(ca.anticipated == cb.anticipated);
          CHECK_FALSE(a->truncated);
          CHECK(a->count <= e::kDrumMaxEvents);
          bool ok = a->count > 0 || density == 0.0f || n == 1;
          for (int32_t q = 0; q < a->count; ++q) {
            const e::DrumEvent& ev = a->events[static_cast<size_t>(q)];
            ok = ok && ev.phase >= 0.0 && ev.phase < 1.0 && ev.velocity >= 0.05f && ev.velocity <= 1.0f && ev.step >= -1 && ev.step < n &&
                 ev.parentStep >= 0 && ev.parentStep < n && ev.parentFrac >= 0.0f && ev.parentFrac <= 1.0f &&
                 static_cast<int32_t>(ev.role) < e::kDrumRoleCount && std::isfinite(ev.offsetMs) &&
                 (q == 0 || ev.phase >= a->events[static_cast<size_t>(q - 1)].phase);
          }
          CHECK(ok);
        }
        if (n >= 16 && density > 0.0f) {
          e::DrumCarry ca, cb;
          e::drumBar(fig, fr, p, kit, 1, ca, *a);
          e::DrumParams other = p;
          other.seed = 12;
          e::drumBar(fig, fr, other, kit, 1, cb, *b);
          CHECK_FALSE(same(*a, *b));
          // humanise is seeded per bar of the phrase: bar 1 and bar 2 differ, bar 1 and bar 1 + phrase do not
          e::DrumCarry c1, c2, c3;
          p.fill = 0.0f;
          e::drumBar(fig, fr, p, kit, 1, c1, *a);
          e::drumBar(fig, fr, p, kit, 2, c2, *b);
          CHECK_FALSE(same(*a, *b));
          e::drumBar(fig, fr, p, kit, 1 + p.phrase, c3, *b);
          CHECK(same(*a, *b));
        }
      }
  // a frame whose groups do not add up falls back to Auto; out-of-range params are clamped, not trusted
  e::DrumFrame bad;
  bad.beats = 7;
  bad.groups.count = 2;
  bad.groups.size = {2, 2};
  e::DrumFrame good;
  good.beats = 7;
  good.groups = e::autoDrumGroups(7);
  e::DrumParams wild;
  wild.density = 99.0f;
  wild.feel = static_cast<e::DrumFeel>(200);
  wild.phrase = -3;
  wild.laneL = static_cast<e::DrumLane>(250);
  wild.humanise = std::nanf("");
  e::DrumParams tame;
  tame.density = 2.0f;
  tame.phrase = 1;
  auto a = std::make_unique<e::DrumBar>();
  auto b = std::make_unique<e::DrumBar>();
  e::DrumCarry ca, cb;
  e::drumBar(e::drumStraightFigure(14), bad, wild, kit, 5, ca, *a);
  e::drumBar(e::drumStraightFigure(14), good, tame, kit, 0, cb, *b);
  CHECK(same(*a, *b));
}

TEST_CASE("drum pattern (DR.2): the param table round-trips the defaults and clamps") {
  e::DrumParams p;
  p.feel = e::DrumFeel::Tension;
  p.density = 0.1f;
  p.phrase = 16;
  p.linear = true;
  p.seed = 77;
  p.laneL = e::DrumLane::Off;
  for (const e::DrumSeqParamInfo& info : e::kDrumSeqParamInfo) {
    CHECK(info.min <= info.def);
    CHECK(info.def <= info.max);
    CHECK_FALSE(info.name.empty());
    CHECK_FALSE(info.help.empty());
    e::setDrumSeqParam(p, info.id, info.def);
  }
  CHECK(p == e::DrumParams{});
  e::setDrumSeqParam(p, e::DrumSeqParamId::Phrase, 4.0f);
  CHECK(p.phrase == 16);
  e::setDrumSeqParam(p, e::DrumSeqParamId::Phrase, 0.0f);
  CHECK(p.phrase == 1);
  e::setDrumSeqParam(p, e::DrumSeqParamId::LaneS, 2.0f + static_cast<float>(e::DrumRole::Shaker));
  CHECK(p.laneS == e::drumLane(e::DrumRole::Shaker));
  e::setDrumSeqParam(p, e::DrumSeqParamId::Feel, 99.0f);
  CHECK(p.feel == e::DrumFeel::Timeline);
  e::setDrumSeqParam(p, e::DrumSeqParamId::Density, 7.0f);
  CHECK(e::sanitized(p).density == 2.0f);
  CHECK(std::string(e::drumFeel(e::DrumFeel::LaidBack).name) == "Laid back");
}

TEST_CASE("drum pattern (DR.2): drumBar allocates nothing (RtScope), typical and worst case") {
  const e::DrumKitShape kit = e::drumFullKit(3);
  auto bar = std::make_unique<e::DrumBar>();
  e::DrumFrame fr;
  uint64_t violations = 0;
  int64_t events = 0;
  for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel) {
    e::DrumParams typical;
    typical.feel = static_cast<e::DrumFeel>(feel);
    e::DrumParams worst = typical;
    worst.density = 2.0f;
    worst.ghosts = 2.0f;
    worst.open = 2.0f;
    worst.subdivide = 1.0f;
    worst.fill = 2.0f;
    worst.linear = feel % 2 == 1;
    const e::DrumFigure f16 = e::drumStraightFigure(16);
    const e::DrumFigure f64 = e::drumStraightFigure(64);
    e::DrumFrame seven;
    seven.beats = 7;
    seven.groups = e::parseDrumGroups("3+2+2", 7);
    seven.barMs = 30000.0;  // slow: keeper notes in every step
    e::DrumCarry carry;
    violations += pq::alloc_trap::countRtViolations([&] {
      for (int32_t b = 0; b < 4; ++b) {
        e::drumBar(f16, fr, typical, kit, b, carry, *bar);
        events += bar->count;
        e::drumBar(f64, fr, worst, kit, b, carry, *bar);
        events += bar->count;
        e::drumBar(f64, seven, worst, kit, b, carry, *bar);
        events += bar->count;
      }
    });
  }
  CHECK(violations == 0);
  CHECK(events > 1000);
}
