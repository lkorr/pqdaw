// DF.3 — the Drum Sequencer's fills (pq/engine/drum_pattern.h makeFill, docs/plans/DF.md "DF.3"):
//   - statistics of many generated fills per family against Addictive Drums 2's (tests/engine/fixtures/fill_stats.json,
//     written by tools/fixtures/drum_fill_stats.py), measured the way the script measures the corpus;
//   - properties: the span, the groove before it untouched, toms only from the kit, grace notes ahead of their note,
//     time continuity (the hat foot, the kicks kept where the hands rest), the same inputs give the same fill, phrase
//     pairs share a rhythm, the fill through a warped figure sits on the figure's steps;
//   - RtScope on the fill path.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <tuple>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "pq/core/alloc_trap.h"
#include "pq/engine/drum_pattern.h"

namespace {

namespace e = pq::engine;
using nlohmann::json;

json loadStats() {
  std::ifstream in(std::string(PQ_TEST_DATA_DIR) + "/engine/fixtures/fill_stats.json", std::ios::binary);
  REQUIRE(in.good());
  return json::parse(in);
}

e::DrumFigure swungFigure(int32_t n) {  // long-short pairs at 2 : 1
  e::DrumFigure f;
  f.n = n;
  double at = 0.0;
  const double unit = 1.0 / (1.5 * n);
  for (int32_t i = 0; i < n; ++i) {
    f.phase[static_cast<size_t>(i)] = at;
    f.cls[static_cast<size_t>(i)] = i % 2 == 0 ? 0 : 1;
    f.amp[static_cast<size_t>(i)] = 1.0f;
    at += i % 2 == 0 ? 2.0 * unit : unit;
  }
  return f;
}

// One fill measured as the script measures an AD2 fill.
struct FillMeasure {
  double units = 0;
  int32_t onsets = 0, handOnsets = 0, kicks = 0, kickAlone = 0, accents = 0, kickUnderAccent = 0, handNotes = 0,
          ghosts = 0, voiceChanges = 0, cymbalOnsets = 0;
  bool toms = false, foot = false, flam = false, drag = false;
};

FillMeasure measure(const e::DrumBar& bar, double t0, double units) {
  FillMeasure m;
  m.units = units;
  struct On {
    double t;
    bool kick = false, cymbal = false;
    std::vector<std::pair<int, float>> hands;  // voice (0 snare, 1 + tom), velocity
    int graces = 0;
  };
  std::vector<On> ons;
  auto at = [&](double t) -> On& {
    for (On& o : ons)
      if (std::abs(o.t - t) < 1e-7) return o;
    ons.push_back(On{t});
    return ons.back();
  };
  for (int32_t q = 0; q < bar.count; ++q) {
    const e::DrumEvent& ev = bar.events[static_cast<size_t>(q)];
    if (ev.phase < t0 - 1e-7) continue;
    const bool fill = (ev.flags & e::kDrumEventFill) != 0;
    if (ev.role == e::DrumRole::Hat && (ev.flags & e::kDrumEventFoot) != 0) {
      m.foot = true;
      continue;
    }
    if (ev.role == e::DrumRole::Kick) {
      if (!fill && bar.anticipated && ev.step == bar.crashStep) continue;  // the anticipated crash's kick
      at(ev.phase).kick = true;
      continue;
    }
    if (!fill) continue;
    if ((ev.flags & e::kDrumEventGrace) != 0) {
      ++at(ev.phase).graces;
      continue;
    }
    if (ev.role == e::DrumRole::Crash || ev.role == e::DrumRole::OpenHat) {
      at(ev.phase).cymbal = true;
      continue;
    }
    if (ev.role == e::DrumRole::Snare || ev.role == e::DrumRole::Tom) {
      at(ev.phase).hands.push_back({ev.role == e::DrumRole::Snare ? 0 : 1 + ev.tomIndex, ev.velocity});
      m.toms = m.toms || ev.role == e::DrumRole::Tom;
    }
  }
  std::sort(ons.begin(), ons.end(), [](const On& a, const On& b) { return a.t < b.t; });
  float vmax = 0.0f;
  for (const On& o : ons)
    for (const auto& h : o.hands) vmax = std::max(vmax, h.second);
  int prevVoice = -1;
  for (const On& o : ons) {
    ++m.onsets;
    m.kicks += o.kick ? 1 : 0;
    m.cymbalOnsets += o.cymbal ? 1 : 0;
    if (o.kick && o.hands.empty() && !o.cymbal) ++m.kickAlone;
    if (o.graces == 1) m.flam = true;
    if (o.graces >= 2) m.drag = true;
    if (o.hands.empty()) continue;
    ++m.handOnsets;
    float hv = 0.0f;
    int voice = 0;
    for (const auto& h : o.hands) {
      hv = std::max(hv, h.second);
      voice |= 1 << h.first;
      ++m.handNotes;
      m.ghosts += h.second <= 0.45f * vmax ? 1 : 0;
    }
    if (prevVoice >= 0 && voice != prevVoice) ++m.voiceChanges;
    prevVoice = voice;
    if (hv >= 0.8f * vmax) {
      ++m.accents;
      m.kickUnderAccent += o.kick ? 1 : 0;
    }
  }
  return m;
}

struct Agg {
  int32_t fills = 0;
  double units = 0, onsets = 0, hand = 0, kicks = 0, kickAlone = 0, accents = 0, kua = 0, handNotes = 0, ghosts = 0,
         changes = 0, changeBase = 0, toms = 0, foot = 0, flam = 0, drag = 0, cym = 0;
  void add(const FillMeasure& m) {
    ++fills;
    units += m.units;
    onsets += m.onsets;
    hand += m.handOnsets;
    kicks += m.kicks;
    kickAlone += m.kickAlone;
    accents += m.accents;
    kua += m.kickUnderAccent;
    handNotes += m.handNotes;
    ghosts += m.ghosts;
    changes += m.voiceChanges;
    changeBase += std::max(0, m.handOnsets - 1);
    toms += m.toms ? 1 : 0;
    foot += m.foot ? 1 : 0;
    flam += m.flam ? 1 : 0;
    drag += m.drag ? 1 : 0;
    cym += m.cymbalOnsets > 0 ? 1 : 0;
  }
  std::map<std::string, double> stats() const {
    auto r = [](double a, double b) { return b > 0 ? a / b : 0.0; };
    return {{"onsets_per_unit", r(onsets, units)},
            {"hand_onsets_per_unit", r(hand, units)},
            {"kick_onsets_per_unit", r(kicks, units)},
            {"kick_alone_share", r(kickAlone, onsets)},
            {"voice_changes_per_hand_onset", r(changes, changeBase)},
            {"share_with_toms", r(toms, fills)},
            {"kick_under_accent", r(kua, accents)},
            {"accent_share", r(accents, hand)},
            {"ghost_share", r(ghosts, handNotes)},
            {"share_with_hat_foot", r(foot, fills)},
            {"share_with_flam", r(flam, fills)},
            {"share_with_drag", r(drag, fills)},
            {"share_with_cymbal", r(cym, fills)}};
  }
};

struct Metre {
  const char* name;
  e::DrumFigure fig;
  e::DrumFrame frame;
  std::vector<float> fills;  // Fill values (beats) and the units each makes
  std::vector<double> units;
};

}  // namespace

// OPT K: the Drum Sequencer is shelved (pq/views/shelved.h): in no tier, by hand with --test-suite=shelved.
TEST_SUITE_BEGIN("shelved");

TEST_CASE("drum fill (DF.3): generated fills match Addictive Drums 2's statistics per family") {
  const json stats = loadStats();
  REQUIRE(stats["fills"].get<int>() > 300);
  e::DrumFrame four;  // 4/4, 2 + 2, 2 s
  e::DrumFrame six;   // 6/8: six eighths in threes
  six.beats = 6;
  six.groups = e::autoDrumGroups(6, true);
  six.barMs = 1500.0;
  e::DrumFrame three;  // 3/4
  three.beats = 3;
  three.groups = e::autoDrumGroups(3);
  three.barMs = 1500.0;
  const std::vector<Metre> metres = {
      {"4/4", e::drumStraightFigure(16), four, {1, 2, 3, 4}, {1, 2, 3, 4}},
      {"6/8", e::drumStraightFigure(12), six, {3, 4}, {1, 2}},  // a dotted quarter = one unit; Fill 4 = 1⅓ units (a partial one)
      {"6/8 swung", swungFigure(12), six, {3, 4}, {1, 2}},
      {"3/4", e::drumStraightFigure(12), three, {2, 3, 3}, {2, 3, 3}},  // AD2's 3/4 levels: 2, 3, 4–5, 6 quarters
  };
  const e::DrumKitShape kit = e::drumFullKit(4);
  // per family, per metre kind: what the script's families measured
  std::map<std::string, Agg> agg;
  auto bar = std::make_unique<e::DrumBar>();
  for (const Metre& m : metres)
    for (size_t li = 0; li < m.fills.size(); ++li)
      for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel)
        for (int32_t seed = 0; seed < 80; ++seed) {
          e::DrumParams p;
          p.feel = static_cast<e::DrumFeel>(feel);
          p.fill = m.fills[li];
          p.phrase = 1;
          p.seed = seed;
          p.humanise = 0.0f;
          e::DrumCarry carry;
          e::drumBar(m.fig, m.frame, p, kit, seed % 16, carry, *bar);
          REQUIRE(bar->fill);
          const double startBeat = m.frame.beats - m.fills[li];
          const double s = startBeat * m.fig.n / m.frame.beats;
          const auto i = static_cast<size_t>(std::floor(s + 1e-9));
          const double next = i + 1 < static_cast<size_t>(m.fig.n) ? m.fig.phase[i + 1] : 1.0;
          const double t0 = m.fig.phase[i] + (s - static_cast<double>(i)) * (next - m.fig.phase[i]);
          const char* fam[] = {"rock", "funk", "song", "shuffle"};
          const bool swung = std::string(m.name) == "6/8 swung";
          const std::string key = std::string(fam[static_cast<size_t>(bar->fillFamily)]) +
                                  (std::string(m.name) == "4/4" ? " 4/4" : std::string(m.name) == "3/4" ? " 3/4" : swung ? " 6/8s" : " 6/8");
          agg[key].add(measure(*bar, t0, m.frame.beats == 6 ? (m.frame.beats - startBeat) / 3.0 : m.fills[li]));
        }
  // which corpus families each generated group is held to
  struct Check {
    std::string group;
    std::vector<const char*> families;
  };
  const std::vector<Check> checks = {{"rock 4/4", {"rock"}},          {"funk 4/4", {"funk"}},
                                     {"song 6/8", {"68_straight"}},   {"song 3/4", {"34_straight"}},
                                     {"shuffle 6/8s", {"68_swing"}}};
  // tolerances: rates ± a share of the target (and an absolute floor), shares ± an absolute amount
  struct Tol {
    const char* key;
    double rel, abs;
  };
  const Tol tols[] = {{"onsets_per_unit", 0.25, 0.4},          {"hand_onsets_per_unit", 0.25, 0.4},
                      {"kick_onsets_per_unit", 0.4, 0.2},      {"kick_alone_share", 0.0, 0.1},
                      {"voice_changes_per_hand_onset", 0.0, 0.1}, {"share_with_toms", 0.0, 0.12},
                      {"kick_under_accent", 0.0, 0.08},        {"accent_share", 0.0, 0.12},
                      {"ghost_share", 0.0, 0.1},               {"share_with_hat_foot", 0.0, 0.15},
                      {"share_with_flam", 0.0, 0.1},           {"share_with_drag", 0.0, 0.12}};
  std::string report;
  int32_t misses = 0;
  for (const Check& c : checks) {
    const auto it = agg.find(c.group);
    REQUIRE_MESSAGE(it != agg.end(), "no fills of " << c.group);
    CHECK_MESSAGE(it->second.fills >= 60, c.group << ": " << it->second.fills << " fills");
    const auto got = it->second.stats();
    report += c.group + " (" + std::to_string(it->second.fills) + " fills):\n";
    for (const Tol& t : tols) {
      double want = 0.0, weight = 0.0;
      for (const char* f : c.families) {
        const json& all = stats["families"][f]["all"];
        want += all[t.key].get<double>() * all["count"].get<double>();
        weight += all["count"].get<double>();
      }
      want /= weight;
      const double have = got.at(t.key);
      const double tol = std::max(t.abs, t.rel * want);
      const bool ok = std::abs(have - want) <= tol;
      char line[160];
      std::snprintf(line, sizeof line, "  %-30s corpus %6.3f  generated %6.3f  (± %.3f)%s\n", t.key, want, have, tol, ok ? "" : "  <-- MISS");
      report += line;
      misses += ok ? 0 : 1;
    }
  }
  MESSAGE(report);
  CHECK(misses == 0);
}

TEST_CASE("drum fill (DF.3): properties — the span, the groove before it, toms from the kit, graces, time, determinism") {
  e::DrumFrame fr;
  const e::DrumFigure fig = e::drumStraightFigure(16);
  auto bar = std::make_unique<e::DrumBar>();
  auto ref = std::make_unique<e::DrumBar>();
  int32_t kickKept = 0, footFills = 0, graceFills = 0, families[e::kDrumFillFamilyCount] = {};
  for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel)
    for (int32_t seed = 0; seed < 40; ++seed)
      for (const float fill : {0.5f, 1.0f, 2.0f, 3.0f, 4.0f}) {
        e::DrumParams p;
        p.feel = static_cast<e::DrumFeel>(feel);
        p.fill = fill;
        p.phrase = 1;
        p.seed = seed;
        p.humanise = 0.0f;
        e::DrumParams none = p;
        none.fill = 0.0f;
        const e::DrumKitShape kit = e::drumFullKit(static_cast<uint8_t>(1 + seed % 4));
        e::DrumCarry c1, c2;
        e::drumBar(fig, fr, p, kit, seed, c1, *bar);
        e::drumBar(fig, fr, none, kit, seed, c2, *ref);
        REQUIRE(bar->fill);
        ++families[static_cast<size_t>(bar->fillFamily)];
        const double t0 = 1.0 - fill / 4.0;
        bool foot = false, grace = false;
        for (int32_t q = 0; q < bar->count; ++q) {
          const e::DrumEvent& ev = bar->events[static_cast<size_t>(q)];
          const bool isFill = (ev.flags & e::kDrumEventFill) != 0;
          if (isFill) CHECK(ev.phase >= t0 - 1e-9);  // nothing before the span
          if (ev.role == e::DrumRole::Tom) CHECK(ev.tomIndex < kit.toms);
          if ((ev.flags & e::kDrumEventGrace) != 0) {
            grace = true;
            CHECK(ev.offsetMs < 0.0f);  // ahead of its note
            CHECK(ev.offsetMs > -70.0f);
            CHECK((ev.role == e::DrumRole::Snare || ev.role == e::DrumRole::Tom));
            bool note = false;  // … which is there, on the same drum, louder
            for (int32_t k = 0; k < bar->count; ++k) {
              const e::DrumEvent& o = bar->events[static_cast<size_t>(k)];
              note = note || (o.phase == ev.phase && o.role == ev.role && (o.flags & e::kDrumEventGrace) == 0 && o.velocity > ev.velocity);
            }
            CHECK(note);
          }
          if (isFill && ev.role == e::DrumRole::Hat) {
            CHECK((ev.flags & e::kDrumEventFoot) != 0);  // a fill's only hat is the foot
            foot = true;
          }
          if (!isFill && ev.role == e::DrumRole::Kick && ev.phase >= t0 && !(bar->anticipated && ev.step == bar->crashStep)) ++kickKept;
        }
        footFills += foot ? 1 : 0;
        graceFills += grace ? 1 : 0;
        // before the span (and away from where thinning reaches across it) the groove is the groove without a fill
        const double before = t0 - 0.03;
        std::vector<std::tuple<double, int, float>> a, b;
        for (int32_t q = 0; q < bar->count; ++q)
          if (bar->events[static_cast<size_t>(q)].phase < before)
            a.emplace_back(bar->events[static_cast<size_t>(q)].phase, static_cast<int>(bar->events[static_cast<size_t>(q)].role),
                           bar->events[static_cast<size_t>(q)].velocity);
        for (int32_t q = 0; q < ref->count; ++q)
          if (ref->events[static_cast<size_t>(q)].phase < before)
            b.emplace_back(ref->events[static_cast<size_t>(q)].phase, static_cast<int>(ref->events[static_cast<size_t>(q)].role),
                           ref->events[static_cast<size_t>(q)].velocity);
        CHECK(a == b);
        // the same inputs, the same fill
        e::DrumCarry c3;
        e::drumBar(fig, fr, p, kit, seed, c3, *ref);
        REQUIRE(ref->count == bar->count);
        for (int32_t q = 0; q < bar->count; ++q) {
          CHECK(ref->events[static_cast<size_t>(q)].phase == bar->events[static_cast<size_t>(q)].phase);
          CHECK(ref->events[static_cast<size_t>(q)].velocity == bar->events[static_cast<size_t>(q)].velocity);
        }
      }
  // every family appears, the hat foot keeps time in some fills, graces in some, kicks of the groove where hands rest
  for (int32_t f = 0; f < e::kDrumFillFamilyCount; ++f)  // (Shuffle: from Laid back's small weight — the figure is straight)
    CHECK(families[f] > (f == static_cast<int32_t>(e::DrumFillFamily::Shuffle) ? 5 : 50));
  CHECK(footFills > 50);
  CHECK(graceFills > 100);
  CHECK(kickKept > 100);
}

TEST_CASE("drum fill (DF.3): two phrases share a fill's rhythm and orchestrate it differently; the next pair varies") {
  e::DrumFrame fr;
  const e::DrumFigure fig = e::drumStraightFigure(16);
  const e::DrumKitShape kit = e::drumFullKit(3);
  auto onsets = [&](const e::DrumBar& b) {
    std::vector<double> t;
    for (int32_t q = 0; q < b.count; ++q)
      if ((b.events[static_cast<size_t>(q)].flags & e::kDrumEventFill) != 0 && (b.events[static_cast<size_t>(q)].flags & e::kDrumEventGrace) == 0)
        t.push_back(b.events[static_cast<size_t>(q)].phase);
    std::sort(t.begin(), t.end());
    t.erase(std::unique(t.begin(), t.end()), t.end());
    return t;
  };
  auto voices = [&](const e::DrumBar& b) {
    std::vector<int> v;
    for (int32_t q = 0; q < b.count; ++q)
      if ((b.events[static_cast<size_t>(q)].flags & e::kDrumEventFill) != 0)
        v.push_back(static_cast<int>(b.events[static_cast<size_t>(q)].role) * 8 + b.events[static_cast<size_t>(q)].tomIndex);
    return v;
  };
  int32_t sameRhythm = 0, otherVoices = 0, otherRhythm = 0, trials = 0;
  auto a = std::make_unique<e::DrumBar>(), b = std::make_unique<e::DrumBar>(), c = std::make_unique<e::DrumBar>();
  for (int32_t seed = 0; seed < 60; ++seed) {
    e::DrumParams p;
    p.feel = static_cast<e::DrumFeel>(seed % e::kDrumFeelCount);
    p.fill = 3.0f;
    p.phrase = 4;
    p.seed = seed;
    p.humanise = 0.0f;
    e::DrumCarry ca, cb, cc;
    e::drumBar(fig, fr, p, kit, 3, ca, *a);   // phrase 0's last bar
    e::drumBar(fig, fr, p, kit, 7, cb, *b);   // phrase 1's: the same rhythm
    e::drumBar(fig, fr, p, kit, 11, cc, *c);  // phrase 2's: a new one (mostly)
    ++trials;
    // (the groove kicks kept in the span and the gap kicks follow the orchestration: compare the onsets of the hands)
    sameRhythm += onsets(*a).size() > 0 && a->fillFamily == b->fillFamily ? 1 : 0;
    otherVoices += voices(*a) != voices(*b) ? 1 : 0;
    otherRhythm += onsets(*a) != onsets(*c) ? 1 : 0;
  }
  CHECK(sameRhythm == trials);         // a shared rhythm keeps its family
  CHECK(otherVoices > trials * 3 / 4); // and is played differently
  CHECK(otherRhythm > trials * 3 / 4); // the next pair has its own rhythm
}

TEST_CASE("drum fill (DF.3): a warped figure carries the fill on its steps; additive metres fill by their groups") {
  // a swung 16-step figure: every fill note sits on a step or between two steps at the cell's fraction
  const e::DrumFigure fig = swungFigure(16);
  e::DrumFrame fr;
  auto bar = std::make_unique<e::DrumBar>();
  for (int32_t seed = 0; seed < 40; ++seed) {
    e::DrumParams p;
    p.fill = 2.0f;
    p.phrase = 1;
    p.seed = seed;
    p.feel = static_cast<e::DrumFeel>(seed % e::kDrumFeelCount);
    e::DrumCarry carry;
    e::drumBar(fig, fr, p, e::drumFullKit(3), 0, carry, *bar);
    for (int32_t q = 0; q < bar->count; ++q) {
      const e::DrumEvent& ev = bar->events[static_cast<size_t>(q)];
      if ((ev.flags & e::kDrumEventFill) == 0) continue;
      CHECK(ev.phase >= fig.phase[8] - 1e-9);  // the fill starts on step 8 (beat 3), wherever the warp put it
      if (ev.step >= 0) continue;
      const auto s = static_cast<size_t>(ev.parentStep);
      const double next = s + 1 < 16 ? fig.phase[s + 1] : 1.0;
      CHECK(ev.phase == doctest::Approx(fig.phase[s] + ev.parentFrac * (next - fig.phase[s])).epsilon(1e-6));
    }
  }
  // 7/8 as 2 + 2 + 3 (beats of two 16ths): a fill of the whole bar has units 2, 2, 3 — its notes start the units on
  // the group starts (steps 0, 4, 8) and no unit is cut at a beat that is not a group start
  e::DrumFrame seven;
  seven.beats = 7;
  seven.groups = e::parseDrumGroups("2+2+3", 7);
  seven.accent = e::DrumAccent::Starts;
  int32_t onGroupStarts = 0, total = 0;
  for (int32_t seed = 0; seed < 60; ++seed) {
    e::DrumParams p;
    p.fill = 4.0f;  // the last 4 eighths: the group of 3 and one beat of the group before
    p.phrase = 1;
    p.seed = seed;
    e::DrumCarry carry;
    e::drumBar(e::drumStraightFigure(14), seven, p, e::drumFullKit(3), 0, carry, *bar);
    for (int32_t q = 0; q < bar->count; ++q) {
      const e::DrumEvent& ev = bar->events[static_cast<size_t>(q)];
      if ((ev.flags & e::kDrumEventFill) == 0) continue;
      CHECK(ev.phase >= 6.0 / 14.0 - 1e-9);
      ++total;
      onGroupStarts += ev.step == 8 ? 1 : 0;
    }
  }
  CHECK(total > 0);
  CHECK(onGroupStarts > 30);
}

TEST_CASE("drum fill (DF.3): the fill path allocates nothing (RtScope)") {
  auto bar = std::make_unique<e::DrumBar>();
  e::DrumFrame four;
  e::DrumFrame six;
  six.beats = 6;
  six.groups = e::autoDrumGroups(6, true);
  e::DrumFrame seven;
  seven.beats = 7;
  seven.groups = e::parseDrumGroups("2+2+3", 7);
  seven.accent = e::DrumAccent::Starts;
  e::DrumFrame fives;  // GL.6: 4 beats × 5 sub-beats (3 + 2)
  fives.sub = 5;
  fives.subGroups = e::parseDrumGroups("3+2", 5);
  uint64_t violations = 0;
  int64_t fillEvents = 0;
  for (int32_t feel = 0; feel < e::kDrumFeelCount; ++feel) {
    violations += pq::alloc_trap::countRtViolations([&] {
      for (int32_t seed = 0; seed < 8; ++seed) {
        e::DrumParams p;
        p.feel = static_cast<e::DrumFeel>(feel);
        p.fill = 4.0f;
        p.phrase = 1;
        p.seed = seed;
        p.density = seed % 2 == 0 ? 2.0f : 0.5f;
        p.linear = seed % 3 == 0;
        e::DrumCarry carry;
        const e::DrumKitShape kit = e::drumFullKit(static_cast<uint8_t>(seed % 5));
        e::drumBar(e::drumStraightFigure(16), four, p, kit, seed, carry, *bar);
        for (int32_t q = 0; q < bar->count; ++q) fillEvents += (bar->events[static_cast<size_t>(q)].flags & e::kDrumEventFill) != 0;
        e::drumBar(e::drumStraightFigure(12), six, p, kit, seed, carry, *bar);
        e::drumBar(e::drumStraightFigure(14), seven, p, kit, seed, carry, *bar);
        e::drumBar(e::drumStraightFigure(20), fives, p, kit, seed, carry, *bar);
        e::drumBar(e::drumStraightFigure(64), four, p, kit, seed, carry, *bar);
      }
    });
  }
  CHECK(violations == 0);
  CHECK(fillEvents > 500);
}

TEST_SUITE_END();
