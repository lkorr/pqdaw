// DR.2 — the Drum Sequencer's pattern kernel (pq/engine/drum_pattern.h, docs/plans/DR.md):
//   - the mapping against lattice's own GrooveMapper engine (tests/engine/fixtures/drum_pattern_map.json, written by
//     tools/fixtures/drum_pattern_fixtures.mjs): `gridAt` features and all nine `mapBase` role rows on every fixture
//     (same steps, velocities within 1e-4);
//   - the phrase layer against lattice `realise` with its dice forced (drum_pattern_song.json): whole bars, event by
//     event, wherever the port keeps lattice's order of draws; the bars that differ by design (the first bar of a
//     phrase after an anticipated or moved crash, subdivision velocities, DF.3's fills — the groove before the fill is
//     still lattice's — and its quiet landings after inner fills) are compared by what must still hold;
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

// DF.3: where a fill of `fillBeats` starts on the figure (by step index when the steps divide into the beats, as the
// fill places its notes; else by phase).
double fillStartPhase(const e::DrumFigure& fig, const e::DrumFrame& fr, double fillBeats) {
  const double start = std::max(0.0, fr.beats - fillBeats);
  if (fig.n % fr.beats != 0) return start / fr.beats;
  const double s = start * fig.n / fr.beats;
  const auto i = std::min(static_cast<size_t>(std::floor(s + 1e-9)), static_cast<size_t>(fig.n - 1));
  const double next = i + 1 < static_cast<size_t>(fig.n) ? fig.phase[i + 1] : 1.0;
  return fig.phase[i] + (s - static_cast<double>(i)) * (next - fig.phase[i]);
}

}  // namespace

// OPT K: the Drum Sequencer is shelved (pq/views/shelved.h): in no tier, by hand with --test-suite=shelved.
TEST_SUITE_BEGIN("shelved");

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
  // DR.6: compound metres (6/8, 9/8, 12/8: the caller says so) — Auto is threes; lattice's rule stays the default
  auto compound = [](std::string_view text, int32_t beats) {
    const e::DrumGroups g = e::parseDrumGroups(text, beats, true);
    std::vector<int> v;
    for (int32_t k = 0; k < g.count; ++k) v.push_back(g.size[static_cast<size_t>(k)]);
    return v;
  };
  CHECK(compound("Auto", 6) == std::vector<int>{3, 3});
  CHECK(compound("Auto", 9) == std::vector<int>{3, 3, 3});
  CHECK(compound("Auto", 12) == std::vector<int>{3, 3, 3, 3});
  CHECK(compound("Auto", 3) == std::vector<int>{3});
  CHECK(compound("2+2+2", 6) == std::vector<int>{2, 2, 2});  // a choice that adds up wins
  CHECK(compound("2+2", 6) == std::vector<int>{3, 3});       // one that does not: Auto, in threes
  CHECK(compound("Auto", 8) == std::vector<int>{2, 2, 2, 2});  // (not a multiple of 3: twos)
  CHECK(e::autoDrumGroups(6).count == 3);
  CHECK(e::autoDrumGroups(6, true).count == 2);
  // the groupings a compound bar may want by hand (GL.6: in the grouping table's lists for 9 and 12)
  bool nine = false, twelve = false;
  for (int32_t i = 0; i < pq::groupingCount(9); ++i) nine = nine || pq::grouping(9, i) == pq::grouping(9, pq::groupingDefault(9, false, true));
  for (int32_t i = 0; i < pq::groupingCount(12); ++i) twelve = twelve || pq::grouping(12, i).count == 4;
  CHECK(nine);
  CHECK(twelve);
  CHECK(groups("3+3+3", 9) == std::vector<int>{3, 3, 3});
  CHECK(groups("3+3+3+3", 12) == std::vector<int>{3, 3, 3, 3});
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
    // A figure with a step longer than 1.3 mean steps has subdivisions; an even one only slow keeper notes (whose
    // velocities are lattice's draw for draw).
    bool longSteps = false;
    for (int32_t i = 0; i < fig.n; ++i) {
      const double gap = (i + 1 < fig.n ? fig.phase[static_cast<size_t>(i) + 1] : 1.0) - fig.phase[static_cast<size_t>(i)];
      longSteps = longSteps || gap > 1.3 / fig.n;
    }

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
      if (b > 0 && bars[b - 1].fill && bar.crashStep == -1 && crashAt >= 0) {
        // By design (DF.3): after an inner fill the landing is sometimes quiet — no crash, so the humanise draws after
        // it shift. What must hold: no crash at all.
        ++barsByDesign;
        for (int32_t q = 0; q < bar.count; ++q)
          if (bar.events[static_cast<size_t>(q)].role == e::DrumRole::Crash) fail(where + ": a crash on a quiet landing");
        continue;
      }
      if (bar.crashStep != crashAt) fail(where + ": crash step " + std::to_string(bar.crashStep) + " want " + std::to_string(crashAt));
      if (bar.fill) {
        // By design (DF.3): the fill is ours, not lattice's. What must hold: before the fill (and away from where tempo
        // thinning reaches across its start) the bar is lattice's, event by event.
        ++barsByDesign;
        const double fillBeats = e::drumFillBeats(p, static_cast<int32_t>(b));
        const double cut = std::min(fillStartPhase(fig, fr, fillBeats), 1.0 - fillBeats / fr.beats) - 70.0 / fr.barMs;
        std::vector<std::string> mine, theirs;
        char key[160];
        for (int32_t q = 0; q < bar.count; ++q) {
          const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
          if (ev.phase >= cut) continue;
          std::snprintf(key, sizeof key, "%.5f %d %d %.3f %.2f", ev.phase, static_cast<int>(ev.role), ev.step, ev.velocity, ev.offsetMs);
          mine.emplace_back(key);
        }
        for (const json& w : want["events"]) {
          if (w[0].get<double>() >= cut) continue;
          std::snprintf(key, sizeof key, "%.5f %d %d %.3f %.2f", w[0].get<double>(), w[1].get<int>(), w[3].get<int>(), w[2].get<double>(),
                        w[7].get<double>() + w[8].get<double>());
          theirs.emplace_back(key);
        }
        if (mine != theirs) fail(where + ": the groove before the fill differs from lattice's");
        continue;
      }
      if (subdivided && longSteps && e::drumPhraseVariation(p, static_cast<int32_t>(b)) < 1.0) {
        // By design (DR.6): here Subdivide × (0.5 + 0.5 vf) of the long steps split, chosen per step from the Seed;
        // the fixture's lattice run splits every one (its dice forced to "always"). Fewer subdivisions shift the
        // humanise draws of what is made after them and may let a ghost snare through the thinning. What must
        // hold: the step events that are not ghosts (kicks, snares, keeper, perc, toms, crash) are lattice's, on the
        // same steps; every subdivision here is one lattice has too (same step) unless thinning took lattice's.
        ++barsByDesign;
        auto key = [](int role, int step) { return role * 1000 + step; };
        std::vector<int> mine, theirs, mySubs, theirSubs;
        for (int32_t q = 0; q < bar.count; ++q) {
          const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
          const bool sub = (ev.flags & e::kDrumEventOrnament) != 0 && (ev.flags & e::kDrumEventKeeperGhost) == 0;
          if (sub) mySubs.push_back(ev.parentStep);
          if (ev.step >= 0 && (ev.flags & (e::kDrumEventGhost | e::kDrumEventFill | e::kDrumEventOrnament)) == 0)
            mine.push_back(key(static_cast<int>(ev.role), ev.step));
        }
        for (const json& w : want["events"]) {
          const int kind = w[4].get<int>(), flags = w[5].get<int>();
          if (kind == 0 && (flags & 1) == 0 && w[3].get<int>() >= 0) theirs.push_back(key(w[1].get<int>(), w[3].get<int>()));
          if (kind == 2 && (flags & 4) == 0) theirSubs.push_back(1);
        }
        std::sort(mine.begin(), mine.end());
        std::sort(theirs.begin(), theirs.end());
        if (mine != theirs) fail(where + ": the step events differ from lattice's (subdivided bar, by rule)");
        if (mySubs.size() > theirSubs.size()) fail(where + ": more subdivisions than lattice's \"always\"");
        continue;
      }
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
        const bool ornamentVelocity = subdivided && kind == 2 && longSteps;
        if (!ornamentVelocity && std::abs(ev.velocity - w[2].get<double>()) > 1e-4)
          fail(at + ": velocity " + std::to_string(ev.velocity) + " want " + std::to_string(w[2].get<double>()));
        if (std::abs(ev.offsetMs - (w[7].get<double>() + w[8].get<double>())) > 2e-3)
          fail(at + ": offset " + std::to_string(ev.offsetMs) + " want " + std::to_string(w[7].get<double>() + w[8].get<double>()));
      }
    }
  }
  INFO("first mismatch: " << first);
  MESSAGE("bars equal to lattice event by event: " << barsCompared << "; different by design (checked by rule): " << barsByDesign);
  CHECK(barsCompared > 150);  // (DF.3: the fill bars are compared by rule now — the groove before the fill — 345 of 546)
  CHECK(mismatches == 0);
}

TEST_CASE("drum pattern (DR.2): the deterministic phrase layer") {
  const e::DrumKitShape full = e::drumFullKit(3);
  e::DrumFrame fr;  // 4 beats, 2 + 2, 2 s
  const std::vector<e::DrumFigure> figures = {e::drumStraightFigure(16), e::drumStraightFigure(8), figureFromGaps(mosGaps(3, 5, 2, 1)),
                                              figureFromGaps({2, 1, 2, 1, 2, 1, 2, 1}), e::drumStraightFigure(12)};

  SUBCASE("a fill at every phrase end; inner fills in long phrases grow from nothing above Fill 1 (no cliff); none at Fill 0") {
    e::DrumParams p;
    for (const int32_t phrase : {1, 2, 4, 8, 16}) {
      p.phrase = phrase;
      // DR.6: the inner fill's length is 1.2 × (Fill − 1): 0 up to Fill 1 (the default: ONE fill per phrase), lattice's
      // 0.6 × Fill at 2, continuous between (it was 0.6 × Fill from Fill 1 on: a jump from none to 0.6 beats at 1)
      for (const float fill : {1.0f, 1.01f, 1.25f, 1.5f, 2.0f}) {
        p.fill = fill;
        const double f = std::round(static_cast<double>(fill) * 1e6) / 1e6;
        for (int32_t b = 0; b < phrase; ++b) {
          const double beats = e::drumFillBeats(p, b);
          const bool half = phrase >= 4 && b == phrase / 2 - 1;
          const bool quarter = phrase >= 8 && (b == phrase / 4 - 1 || b == 3 * phrase / 4 - 1);
          if (b == phrase - 1) {
            CHECK(beats == f);
          } else if (half || quarter) {
            CHECK(beats == doctest::Approx(1.2 * (f - 1.0)).epsilon(1e-9));
            CHECK((beats > 0.0) == (fill > 1.0f));
          } else {
            CHECK(beats == 0.0);
          }
          CHECK(e::drumFillBeats(p, b + 3 * phrase) == beats);  // bars count modulo the phrase
        }
      }
      p.fill = 2.0f;
      if (phrase >= 4) CHECK(e::drumFillBeats(p, phrase / 2 - 1) == 1.2);  // lattice's 0.6 × 2, to the bit
      p.fill = 0.5f;  // short fills: only the phrase end
      for (int32_t b = 0; b < phrase; ++b) CHECK(e::drumFillBeats(p, b) == (b == phrase - 1 ? 0.5 : 0.0));
      p.fill = 0.0f;
      for (int32_t b = 0; b < phrase; ++b) CHECK(e::drumFillBeats(p, b) == 0.0);
    }
    // the default (Fill 1, Phrase 4): one fill and one crash per phrase
    {
      int32_t fills = 0, crashes = 0;
      for (const e::DrumBar& bar : runPhrase(figures[0], fr, e::DrumParams{}, full)) {
        fills += bar.fill ? 1 : 0;
        crashes += bar.crashStep >= 0 ? 1 : 0;
      }
      CHECK(fills == 1);
      CHECK(crashes == 1);
    }
    p = e::DrumParams{};
    p.fill = 0.0f;
    for (const e::DrumBar& bar : runPhrase(figures[0], fr, p, full)) {
      CHECK_FALSE(bar.fill);
      for (int32_t q = 0; q < bar.count; ++q) CHECK((bar.events[static_cast<size_t>(q)].flags & e::kDrumEventFill) == 0);
    }
  }

  SUBCASE("a fill clears the hands' drums and cymbals under it; kicks stay only where the hands rest; perc plays on") {
    // DF.3 (it was: everything cleared, toms strictly high → low, a crescendo every time — the old makeFill's shape;
    // tests/engine/test_drum_fill.cpp holds the new fills to Addictive Drums 2's statistics instead)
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
          const double t0 = fillStartPhase(fig, fr, 2.0);
          int32_t hands = 0;
          bool tom = false;
          for (int32_t q = 0; q < bar.count; ++q) {
            const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
            if (q > 0) CHECK(ev.phase >= bar.events[static_cast<size_t>(q - 1)].phase);
            const bool isFill = (ev.flags & e::kDrumEventFill) != 0;
            const bool plays = ev.role == e::DrumRole::Shaker || ev.role == e::DrumRole::Perc || ev.role == e::DrumRole::Perc2 ||
                               ev.role == e::DrumRole::Kick || (ev.flags & e::kDrumEventFoot) != 0;
            if (ev.phase >= t0 - 1e-9 && !isFill && !plays) {
              // only the anticipated crash may sit inside the fill besides what plays on
              CHECK(bar.anticipated);
              CHECK(ev.step == fig.n - 1);
              CHECK(ev.role == e::DrumRole::Crash);
            }
            if (isFill) CHECK(ev.phase >= t0 - 1e-9);
            if (isFill && (ev.role == e::DrumRole::Snare || ev.role == e::DrumRole::Tom) && (ev.flags & e::kDrumEventGrace) == 0) ++hands;
            if (isFill && ev.role == e::DrumRole::Tom) {
              CHECK(ev.tomIndex < 3);
              tom = true;
            }
            if (!isFill && ev.role == e::DrumRole::Kick && ev.phase >= t0 - 1e-9 && !(bar.anticipated && ev.step == bar.crashStep))
              for (int32_t k = 0; k < bar.count; ++k) {  // a kept groove kick: no hand note on it (linear)
                const e::DrumEvent& o = bar.events[static_cast<size_t>(k)];
                const bool hand = (o.flags & e::kDrumEventFill) != 0 && (o.role == e::DrumRole::Snare || o.role == e::DrumRole::Tom);
                CHECK_FALSE((hand && std::abs(o.phase - ev.phase) < 1e-9));
              }
          }
          tomFills += tom ? 1 : 0;
          CHECK(hands >= 1);
        }
    CHECK(fills == 5 * 7 * 4);
    CHECK(tomFills > fills / 2);
  }

  SUBCASE("crash on the phrase start; Push / Tension put it on the last step and tie through the 1; no pad, no crash") {
    for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel) {
      e::DrumParams p;
      p.feel = static_cast<e::DrumFeel>(feel);
      p.phrase = 4;
      p.fill = 2.0f;  // (DR.6: an inner fill — and its crash — needs Fill above 1)
      const bool anticipates = e::drumFeel(p.feel).land == e::DrumLanding::Anticipate;
      const std::vector<e::DrumBar> bars = runPhrase(figures[0], fr, p, full);
      for (size_t b = 0; b < bars.size(); ++b) {
        const e::DrumBar& bar = bars[b];
        int32_t crashes = 0;
        for (int32_t q = 0; q < bar.count; ++q)  // (DF.3: a fill's own cymbal stabs are not the crash)
          crashes += bar.events[static_cast<size_t>(q)].role == e::DrumRole::Crash &&
                             (bar.events[static_cast<size_t>(q)].flags & e::kDrumEventFill) == 0
                         ? 1
                         : 0;
        const bool endsInFill = b == 1 || b == 3;  // Fill 2 in a 4-bar phrase: its half and its end
        const bool afterFill = b == 0 || b == 2;
        CHECK(bar.fill == endsInFill);
        CHECK(bar.anticipated == (endsInFill && anticipates));
        CHECK(bar.tied == (afterFill && anticipates));
        if (anticipates) {
          CHECK(crashes == (endsInFill ? 1 : 0));
          if (endsInFill) CHECK(bar.crashStep == 15);
        } else if (b == 2) {
          // DF.3: the landing of an inner fill may be quiet (no crash); when it crashes, it does on its landing step
          CHECK(crashes <= 1);
          CHECK(crashes == (bar.crashStep >= 0 ? 1 : 0));
          if (bar.crashStep >= 0 && e::drumFeel(p.feel).land == e::DrumLanding::One) CHECK(bar.crashStep == 0);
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
    // DR.6: the switch reads the KNOB. A hard gate (× 1.27, a full-velocity note) at Density 1 plays more kicks and
    // snares but the Hat keeps time; a soft gate at Density 1.2 plays fewer but stays on the Ride.
    auto structural = [&](const e::DrumBar& x) { return count(x, e::DrumRole::Kick, false) + count(x, e::DrumRole::Snare, false); };
    p.density = 1.0f;
    p.gate = 1.0f;
    e::drumBar(figures[0], fr, p, full, 1, carry, bar);
    const int32_t plain = structural(bar);
    p.gate = 1.5f;
    e::drumBar(figures[0], fr, p, full, 1, carry, bar);
    CHECK(count(bar, e::DrumRole::Hat, false) > 4);
    CHECK(count(bar, e::DrumRole::Ride, false) + count(bar, e::DrumRole::Bell, false) == 0);
    CHECK(structural(bar) > plain);  // (the counts do follow the gate: as Density 1.5)
    e::DrumParams busy = p;
    busy.density = 1.5f;
    busy.gate = 1.0f;
    e::DrumBar asKnob;
    e::drumBar(figures[0], fr, busy, noRide, 1, carry, asKnob);
    CHECK(structural(bar) == structural(asKnob));
    p.density = 1.2f;
    p.gate = 0.5f;
    e::drumBar(figures[0], fr, p, full, 1, carry, bar);
    CHECK(count(bar, e::DrumRole::Ride, false) + count(bar, e::DrumRole::Bell, false) > 4);
    CHECK(count(bar, e::DrumRole::Hat, false) == 0);
    CHECK(structural(bar) < plain);
    // out of range: clamped (the counts stay within Density 0 … 2), a NaN gate is 1
    p.density = 2.0f;
    p.gate = 99.0f;
    e::DrumBar a, c;
    e::drumBar(figures[0], fr, p, full, 1, carry, a);
    p.gate = 1.0f;
    e::drumBar(figures[0], fr, p, full, 1, carry, c);
    CHECK(a.count == c.count);
    p.gate = std::nanf("");
    e::drumBar(figures[0], fr, p, full, 1, carry, a);
    CHECK(a.count == c.count);
  }

  SUBCASE("DR.6: a fill needs a drum to play it — no Snare: the Toms; neither: no fill, and nothing is cleared") {
    auto kitOf = [](std::initializer_list<e::DrumRole> roles, uint8_t toms) {
      e::DrumKitShape k;
      for (const e::DrumRole r : roles) k.set(r);
      k.toms = toms;
      if (toms > 0) k.set(e::DrumRole::Tom);
      return k;
    };
    int32_t tomFills = 0;
    for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel)
      for (const int32_t seed : {1, 2, 3}) {
        e::DrumParams p;
        p.feel = static_cast<e::DrumFeel>(feel);
        p.seed = seed;
        p.fill = 2.0f;
        p.phrase = 1;
        e::DrumParams noFill = p;
        noFill.fill = 0.0f;
        auto run = [&](const e::DrumParams& q, e::DrumKitShape kit) {
          auto bar = std::make_unique<e::DrumBar>();
          e::DrumCarry carry;
          e::drumBar(figures[0], fr, q, kit, 0, carry, *bar);
          return bar;
        };
        // kick + hat: no fill voice. The bar is the bar without a fill, note for note (it was: the fill's stretch
        // emptied of kicks and hats for snare notes no pad plays).
        const e::DrumKitShape bare = kitOf({e::DrumRole::Kick, e::DrumRole::Hat}, 0);
        const auto a = run(p, bare), b = run(noFill, bare);
        CHECK_FALSE(a->fill);
        REQUIRE(a->count == b->count);
        bool same = true;
        for (int32_t q = 0; q < a->count; ++q) {
          const e::DrumEvent& x = a->events[static_cast<size_t>(q)];
          const e::DrumEvent& y = b->events[static_cast<size_t>(q)];
          same = same && x.phase == y.phase && x.role == y.role && x.velocity == y.velocity && x.flags == y.flags;
        }
        CHECK(same);
        e::DrumCarry carry;
        e::DrumBar probe;
        e::drumBar(figures[0], fr, p, bare, 0, carry, probe);
        CHECK_FALSE(carry.fill);  // (and the next bar gets no landing crash)
        // kick + hat + two toms: the fill plays on the toms alone (DF.3: in the path's order, not always high → low)
        const e::DrumKitShape tomsOnly = kitOf({e::DrumRole::Kick, e::DrumRole::Hat}, 2);
        const auto t = run(p, tomsOnly);
        CHECK(t->fill);
        int32_t toms = 0;
        for (int32_t q = 0; q < t->count; ++q) {
          const e::DrumEvent& ev = t->events[static_cast<size_t>(q)];
          if ((ev.flags & e::kDrumEventFill) == 0) continue;
          // never a Snare (no pad plays one), no cymbal stab (no Crash / Open Hat pad); the hat only as the foot
          CHECK((ev.role == e::DrumRole::Tom || ev.role == e::DrumRole::Kick ||
                 (ev.role == e::DrumRole::Hat && (ev.flags & e::kDrumEventFoot) != 0)));
          if (ev.role != e::DrumRole::Tom) continue;
          ++toms;
          CHECK(ev.tomIndex < 2);
        }
        CHECK(toms >= 1);
        tomFills += toms;
        // kick + hat + snare (no toms): snare fills, as before; with a Snare and Toms the fill is lattice's
        // (the fixture test), the fallback changes no draw
        const auto s = run(p, kitOf({e::DrumRole::Kick, e::DrumRole::Hat, e::DrumRole::Snare}, 0));
        CHECK(s->fill);
        for (int32_t q = 0; q < s->count; ++q)
          if ((s->events[static_cast<size_t>(q)].flags & e::kDrumEventFill) != 0)
            CHECK(s->events[static_cast<size_t>(q)].role != e::DrumRole::Tom);
      }
    CHECK(tomFills > 0);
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
    // DR.6: the share that splits is Subdivide × (0.5 + 0.5 vf), vf lattice's place-in-the-phrase factor. A phrase
    // of 8 has parts of 2 bars: vf 0 on bar 0, 0.35 on bars 2 / 4 / 6 (a part's first bar), 1 on the odd bars (its
    // last). (Before: Subdivide alone, the same in every bar — this test said so and is rewritten for the rule.)
    {
      e::DrumParams p8;
      p8.phrase = 8;
      const double want8[8] = {0.0, 1.0, 0.35, 1.0, 0.35, 1.0, 0.35, 1.0};
      for (int32_t b = 0; b < 8; ++b) CHECK(e::drumPhraseVariation(p8, b) == want8[b]);
      CHECK(e::drumPhraseVariation(p8, 8 + 3) == 1.0);  // modulo the phrase
      e::DrumParams p16;
      p16.phrase = 16;  // parts of 2 bars again (16 → 8 → 4 → 2; the eighths are the last cut)
      CHECK(e::drumPhraseVariation(p16, 0) == 0.0);
      CHECK(e::drumPhraseVariation(p16, 1) == 1.0);
      CHECK(e::drumPhraseVariation(p16, 2) == 0.35);
      e::DrumParams p3;
      p3.phrase = 3;  // not divided: one part of 3 bars
      CHECK(e::drumPhraseVariation(p3, 0) == 0.0);
      CHECK(e::drumPhraseVariation(p3, 1) == 0.65);
      CHECK(e::drumPhraseVariation(p3, 2) == 1.0);
      e::DrumParams p1;
      p1.phrase = 1;
      CHECK(e::drumPhraseVariation(p1, 0) == 0.0);
      e::DrumParams p6;
      p6.phrase = 6;  // 3 + 3
      const double want6[6] = {0.0, 0.65, 1.0, 0.35, 0.65, 1.0};
      for (int32_t b = 0; b < 6; ++b) CHECK(e::drumPhraseVariation(p6, b) == want6[b]);
    }
    CHECK(split(fig, 0.0f, 1, 3).steps.empty());
    const Split all = split(fig, 1.0f, 1, 3);  // bar 1: vf 1
    CHECK(all.keeperLong >= 4);
    CHECK(static_cast<int32_t>(all.steps.size()) == all.keeperLong);  // Subdivide 1 at vf 1: every long keeper step
    CHECK(all.frac == doctest::Approx(0.5));
    int32_t total = 0, possible = 0, firstBar = 0;
    bool seedsDiffer = false;
    auto within = [](const Split& small, const Split& big) {
      return std::includes(big.steps.begin(), big.steps.end(), small.steps.begin(), small.steps.end());
    };
    for (int32_t seed = 0; seed < 40; ++seed) {
      const Split half = split(fig, 0.5f, 1, seed);  // share 0.5
      total += static_cast<int32_t>(half.steps.size());
      possible += half.keeperLong;
      // the same place in the phrase: the same steps, every time
      for (const int32_t b : {3, 5, 7, 9}) CHECK(split(fig, 0.5f, b, seed).steps == half.steps);
      CHECK(split(fig, 0.5f, 4, seed).steps == split(fig, 0.5f, 2, seed).steps);
      // each step has ONE seeded number: what splits on the phrase's first bar (share 0.25) splits on a part's first
      // bar (0.3375), and that on a part's last bar (0.5) — the subdivisions grow toward the end, none comes and goes
      const Split first = split(fig, 0.5f, 0, seed), partStart = split(fig, 0.5f, 2, seed);
      CHECK(within(first, partStart));
      CHECK(within(partStart, half));
      firstBar += static_cast<int32_t>(first.steps.size());
      CHECK(split(fig, 1.0f, 0, seed).steps == half.steps);  // Subdivide 1 at vf 0 = Subdivide 0.5 at vf 1
      const Split more = split(fig, 0.8f, 1, seed);  // a higher knob keeps what was split and adds
      CHECK(within(half, more));
      seedsDiffer = seedsDiffer || half.steps != split(fig, 0.5f, 1, 0).steps;
    }
    CHECK(seedsDiffer);
    CHECK(total > possible * 0.35);
    CHECK(total < possible * 0.65);
    CHECK(firstBar > possible * 0.12);  // about a quarter on the phrase's first bar
    CHECK(firstBar < possible * 0.38);
    // 2L5s at 3:2: the long steps (1.31 mean steps) split at the golden point of the figure's own ratio, 1 / 1.5
    const Split golden = split(figureFromGaps(mosGaps(2, 5, 3, 2)), 1.0f, 1, 3);
    REQUIRE_FALSE(golden.steps.empty());
    CHECK(golden.frac == doctest::Approx(2.0 / 3.0));
  }

  SUBCASE("slow bars: with Subdivide on, soft keeper notes fill steps longer than the slow target") {
    e::DrumParams p;
    p.fill = 0.0f;
    e::DrumFrame slow = fr;
    slow.barMs = 8000.0;  // 8 steps of 1 s: halves, then quarters (250 ms)
    e::DrumCarry carry;
    e::DrumBar bar;
    // DR.6: they are subdivisions — Subdivide 0 means none of them either (they used to come at any Subdivide)
    p.subdivide = 0.0f;
    e::drumBar(e::drumStraightFigure(8), slow, p, full, 1, carry, bar);
    for (int32_t q = 0; q < bar.count; ++q) CHECK((bar.events[static_cast<size_t>(q)].flags & e::kDrumEventOrnament) == 0);
    p.subdivide = 0.05f;  // any amount turns them on (an even grid has no step to split: only the slow notes)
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
  // (the same bar of the phrase: DF.3's fills also follow the phrase number, 5 / 1 here)
  e::drumBar(e::drumStraightFigure(14), good, tame, kit, 5, cb, *b);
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

// ---- DS.2: the per-drum pages in the kernel (Density mix, Bars, Chance) ----------------------------------------------------
namespace {
size_t countRole(const std::vector<e::DrumBar>& bars, e::DrumRole r, int32_t onlyBar = -1) {
  size_t n = 0;
  for (size_t b = 0; b < bars.size(); ++b) {
    if (onlyBar >= 0 && static_cast<int32_t>(b) != onlyBar) continue;
    for (int32_t i = 0; i < bars[b].count; ++i) n += bars[b].events[static_cast<size_t>(i)].role == r ? 1 : 0;
  }
  return n;
}
bool sameBars(const std::vector<e::DrumBar>& a, const std::vector<e::DrumBar>& b) {
  if (a.size() != b.size()) return false;
  for (size_t k = 0; k < a.size(); ++k) {
    if (a[k].count != b[k].count) return false;
    for (int32_t i = 0; i < a[k].count; ++i) {
      const e::DrumEvent& x = a[k].events[static_cast<size_t>(i)];
      const e::DrumEvent& y = b[k].events[static_cast<size_t>(i)];
      if (x.role != y.role || x.phase != y.phase || x.velocity != y.velocity || x.offsetMs != y.offsetMs) return false;
    }
  }
  return true;
}
}  // namespace

TEST_CASE("drum pattern (DS.2): Density per drum — 0 removes it, more adds to it; neutral pages are today's bars") {
  const e::DrumFigure fig = e::drumStraightFigure(16);
  e::DrumFrame fr;
  const e::DrumKitShape kit = e::drumFullKit(3);
  e::DrumParams base;
  base.density = 1.4f;
  base.phrase = 4;
  const auto ref = runPhrase(fig, fr, base, kit);
  REQUIRE(countRole(ref, e::DrumRole::Kick) > 0);
  // Neutral pages set explicitly: the same bars, event for event.
  e::DrumParams neutral = base;
  for (int32_t r = 0; r < e::kDrumRoleCount; ++r) {
    e::setDrumSeqParam(neutral, e::drumMixParam(static_cast<e::DrumRole>(r)), 1.0f);
    e::setDrumSeqParam(neutral, e::drumChanceParam(static_cast<e::DrumRole>(r)), 1.0f);
    e::setDrumSeqParam(neutral, e::drumRegionParam(static_cast<e::DrumRole>(r)), 65535.0f);
  }
  CHECK(sameBars(runPhrase(fig, fr, neutral, kit), ref));
  for (const e::DrumRole r : {e::DrumRole::Kick, e::DrumRole::Snare, e::DrumRole::Perc, e::DrumRole::Perc2, e::DrumRole::OpenHat,
                              e::DrumRole::Shaker, e::DrumRole::Ride, e::DrumRole::Crash}) {
    CAPTURE(static_cast<int>(r));
    e::DrumParams p = base;
    e::setDrumSeqParam(p, e::drumMixParam(r), 0.0f);
    const auto bars = runPhrase(fig, fr, p, kit);
    CHECK(countRole(bars, r) == 0);
    // the other drums keep their notes (a removed kick only frees steps for the snare, not the other way)
    if (r != e::DrumRole::Kick) CHECK(countRole(bars, e::DrumRole::Kick) == countRole(ref, e::DrumRole::Kick));
  }
  // Ghosts go with the snare; more snare = at least as many snares.
  {
    e::DrumParams p = base;
    e::setDrumSeqParam(p, e::drumMixParam(e::DrumRole::Snare), 2.0f);
    CHECK(countRole(runPhrase(fig, fr, p, kit), e::DrumRole::Snare) >= countRole(ref, e::DrumRole::Snare));
    e::setDrumSeqParam(p, e::drumMixParam(e::DrumRole::Perc), 2.0f);
    CHECK(countRole(runPhrase(fig, fr, p, kit), e::DrumRole::Perc) > countRole(ref, e::DrumRole::Perc));
  }
  // A row every step fills keeps its loudest share: half the hats.
  {
    e::DrumParams p = base;
    p.density = 1.0f;  // (the Hat keeps time below 1.1)
    const size_t hats = countRole(runPhrase(fig, fr, p, kit), e::DrumRole::Hat);
    REQUIRE(hats >= 8);
    e::setDrumSeqParam(p, e::drumMixParam(e::DrumRole::Hat), 0.5f);
    const size_t half = countRole(runPhrase(fig, fr, p, kit), e::DrumRole::Hat);
    CHECK(half < hats);
    CHECK(half + 4 >= hats / 2);
  }
}

TEST_CASE("drum pattern (DS.2): Bars — a drum plays only in its bars of the phrase (the crash on bar 1, the toms on the last)") {
  const e::DrumFigure fig = e::drumStraightFigure(16);
  e::DrumFrame fr;
  const e::DrumKitShape kit = e::drumFullKit(3);
  e::DrumParams p;
  p.feel = e::DrumFeel::Push;  // (an anticipated crash at the end of the phrase's last bar too)
  p.density = 1.5f;
  p.phrase = 4;
  const auto ref = runPhrase(fig, fr, p, kit);
  REQUIRE(countRole(ref, e::DrumRole::Crash) > countRole(ref, e::DrumRole::Crash, 0));  // crashes beyond bar 1
  e::setDrumSeqParam(p, e::drumRegionParam(e::DrumRole::Crash), 1.0f);       // bar 1 only
  e::setDrumSeqParam(p, e::drumRegionParam(e::DrumRole::Tom), 8.0f);         // bar 4 only
  e::setDrumSeqParam(p, e::drumRegionParam(e::DrumRole::Shaker), 0.0f);      // never
  const auto bars = runPhrase(fig, fr, p, kit);
  CHECK(countRole(bars, e::DrumRole::Crash) == countRole(bars, e::DrumRole::Crash, 0));
  CHECK(countRole(bars, e::DrumRole::Crash, 0) == countRole(ref, e::DrumRole::Crash, 0));
  CHECK(countRole(bars, e::DrumRole::Tom) == countRole(bars, e::DrumRole::Tom, 3));
  CHECK(countRole(bars, e::DrumRole::Shaker) == 0);
}

TEST_CASE("drum pattern (DS.2): Chance — 0 silences a drum, 1 changes nothing, in between the same notes every time") {
  const e::DrumFigure fig = e::drumStraightFigure(16);
  e::DrumFrame fr;
  const e::DrumKitShape kit = e::drumFullKit(3);
  e::DrumParams p;
  p.phrase = 2;
  const auto ref = runPhrase(fig, fr, p, kit);
  e::DrumParams none = p;
  e::setDrumSeqParam(none, e::drumChanceParam(e::DrumRole::Hat), 0.0f);
  CHECK(countRole(runPhrase(fig, fr, none, kit), e::DrumRole::Hat) == 0);
  e::DrumParams half = p;
  e::setDrumSeqParam(half, e::drumChanceParam(e::DrumRole::Hat), 0.5f);
  const auto a = runPhrase(fig, fr, half, kit), b = runPhrase(fig, fr, half, kit);
  CHECK(sameBars(a, b));
  const size_t all = countRole(ref, e::DrumRole::Hat), some = countRole(a, e::DrumRole::Hat);
  CHECK(some > 0);
  CHECK(some < all);
  // another Seed: other notes stay
  e::DrumParams other = half;
  other.seed = 9;
  e::DrumParams otherRef = p;
  otherRef.seed = 9;
  CHECK(countRole(runPhrase(fig, fr, other, kit), e::DrumRole::Hat) <= countRole(runPhrase(fig, fr, otherRef, kit), e::DrumRole::Hat));
}

TEST_SUITE_END();
