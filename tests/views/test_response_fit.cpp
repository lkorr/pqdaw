// VS.45 (eqface_grid): a band's response drawn from a few evaluations of its circuit (GroupResponses "fit", pq/graph/response_fit.h): the
// same curve as the circuit evaluated at every frequency gives, for every band type at random values and for chains of two bells that only
// nearly are one section; what is no single section is evaluated in full; and how many frequencies a frame of the EQ's display solves
// circuits at while many bands move, or one. And the chain's product, of which the part of the bands at rest is kept (GroupResponses::series).

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/curve.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/group_responses.h"
#include "pq/views/panel/response_display.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using Cx = std::complex<double>;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

struct Song {
  FakeTransport port;
  ViewContext ctx{port};
  doc::DeviceId eq;
  uint32_t seed = 1;

  Song() {
    ctx.setDeviceLibrary(&devLib());
    const doc::TrackId t = run(doc::ops::createTrack(p(), st().ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
    eq = test_blocks::addModule(st(), t, "eq");
  }
  doc::DocumentStore& st() { return ctx.store(); }
  const doc::Project& p() { return *ctx.store().current(); }
  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st().dispatch(e->command).ok());
    return *e;
  }
  doc::EqInfo info() { return *doc::eqInfo(p(), eq); }
  void set(doc::DeviceId block, double units) {
    const dsp::Curve* c = doc::findDevice(p(), block).device->curve(doc::kValueParam);
    REQUIRE(c != nullptr);
    run(doc::ops::setDeviceParam(p(), block, std::string(doc::kValueParam), dsp::curvePosition(*c, dsp::curveOutput(*c, units), 0.5)));
  }
  double random(double lo, double hi) {
    seed = seed * 1664525u + 1013904223u;
    return lo + (hi - lo) * static_cast<double>(seed >> 8) / static_cast<double>(1u << 24);
  }
  double randomHz() { return 20.0 * std::pow(900.0, random(0.0, 1.0)); }
};

std::vector<double> displayGrid() {
  std::vector<double> hz(panel::test::responsePoints());
  for (uint32_t k = 0; k < hz.size(); ++k) hz[k] = panel::test::responseHz(k);
  hz[0] = 0.25 * hz[1];
  return hz;
}

// How far the curve GroupResponses gives is from the circuit's own at every frequency: dB and degrees, wherever a display draws them
// (|H| over −60 dB).
struct Off {
  double db = 0.0, degrees = 0.0;
  bool same = true;  // … to the bit
};
Off against(GroupResponses& gr, const GroupResponses::Curve* c, doc::DeviceId group, const std::vector<double>& hz, double rate) {
  REQUIRE(c != nullptr);
  std::vector<Cx> want(c->h.size());
  REQUIRE(gr.get(group)->evaluate(hz, rate, want) == c->kind);
  Off e;
  for (size_t i = 0; i < want.size(); ++i) {
    e.same = e.same && c->h[i] == want[i];
    if (std::abs(want[i]) < 1e-3) {
      CHECK(std::abs(c->h[i] - want[i]) < 1e-6);
      continue;
    }
    const Cx q = c->h[i] / want[i];
    e.db = std::max(e.db, std::fabs(20.0 * std::log10(std::abs(q))));
    e.degrees = std::max(e.degrees, std::fabs(std::arg(q)) * 180.0 / std::numbers::pi);
  }
  return e;
}

Off against(GroupResponses& gr, doc::DeviceId group, const std::vector<double>& hz, uint64_t key, double rate) {
  return against(gr, gr.curve(group, hz, key), group, hz, rate);
}

}  // namespace

TEST_CASE("VS.45: a band's curve from a few evaluations is the one its circuit gives at every frequency, for every type at any values") {
  Song s;
  GroupResponses& gr = s.ctx.groupResponses();
  const std::vector<double> grid = displayGrid();
  const doc::BandInfo b = s.info().bands[0].at(1);
  double worstDb = 0.0, worstDegrees = 0.0;
  uint64_t key = 100;
  // The corners first: the filter's coefficients are floats, and a narrow band far down at a high rate is where they are coarsest and the
  // equations nearest to one another; at 0 dB the section is 1, whatever its poles.
  struct Corner {
    double hz, q, db;
  };
  const Corner corners[] = {{20.0, 60.0, 24.0}, {20.0, 60.0, -24.0}, {20.0, 60.0, 0.0}, {20.0, 60.0, 0.001}, {20.0, 0.3, 12.0}, {18000.0, 60.0, 24.0}, {1000.0, 1.0, 0.0}};
  constexpr int kCorners = 7;
  for (uint32_t run = 0; run < 16; ++run) {
    const uint32_t type = run % 8;
    const double rate = run < 8 ? 48000.0 : 192000.0;
    s.ctx.setAnalysisSource({}, rate);
    CAPTURE(rate);
    CAPTURE(type);
    s.run(doc::ops::setBandType(s.p(), b.group, type));
    uint32_t full = 0;
    for (int k = 0; k < 40; ++k) {
      double hz = s.randomHz(), q = 0.3 * std::pow(200.0, s.random(0.0, 1.0)), db = k % 4 == 0 ? s.random(-0.01, 0.01) : s.random(-24.0, 24.0);
      if (k < kCorners) hz = corners[k].hz, q = corners[k].q, db = corners[k].db;
      CAPTURE(hz);
      CAPTURE(q);
      CAPTURE(db);
      s.set(b.frequency, hz);
      s.set(b.q, q);
      if (b.gain.valid()) s.set(b.gain, db);
      const uint64_t before = gr.solvedPoints();
      const Off e = against(gr, b.group, grid, 1, rate);
      if (gr.solvedPoints() - before > 14) ++full;
      // … and right around it, finer than any display.
      std::vector<double> close(400);
      for (size_t i = 0; i < close.size(); ++i) close[i] = hz * std::pow(2.0, (static_cast<double>(i) - 200.0) / 1000.0);
      const Off f = against(gr, b.group, close, key++, rate);
      worstDb = std::max({worstDb, e.db, f.db});
      worstDegrees = std::max({worstDegrees, e.degrees, f.degrees});
      CHECK(std::max(e.db, f.db) < 1e-4);  // (0.01 dB would be far under a pixel)
      CHECK(std::max(e.degrees, f.degrees) < 1e-3);
    }
    CHECK(full == 0);  // each from its few evaluations
  }
  MESSAGE("worst " << worstDb << " dB, " << worstDegrees << " degrees");
}

TEST_CASE("VS.45: what is not one section is drawn from its circuit at every frequency; two bells that nearly are one are told apart") {
  Song s;
  GroupResponses& gr = s.ctx.groupResponses();
  const double rate = s.ctx.sampleRate();
  const std::vector<double> grid = displayGrid();
  // A cut of several stages.
  const doc::BandInfo b = s.info().bands[0].at(1);
  s.run(doc::ops::setBandType(s.p(), b.group, 1));
  s.run(doc::ops::setBandStages(s.p(), b.group, 8));
  uint64_t before = gr.solvedPoints();
  const Off cut = against(gr, b.group, grid, 1, rate);
  CHECK(gr.solvedPoints() - before >= grid.size());
  CHECK(cut.same);
  // Two stages of every type, anywhere.
  for (uint32_t type = 0; type < 8; ++type) {
    if (!doc::bandTypeHasStages(type)) continue;
    CAPTURE(type);
    s.run(doc::ops::setBandType(s.p(), b.group, type));
    s.run(doc::ops::setBandStages(s.p(), b.group, 2));
    for (int k = 0; k < 20; ++k) {
      s.set(b.frequency, s.randomHz());
      s.set(b.q, 0.3 * std::pow(200.0, s.random(0.0, 1.0)));
      const Off x = against(gr, b.group, grid, 1, rate);
      CHECK(x.db < 1e-4);
      CHECK(x.degrees < 1e-3);
    }
  }
  // The whole chain: a wide bell and a narrow, weak one, anywhere.
  s.run(doc::ops::setBandStages(s.p(), b.group, 1));
  s.run(doc::ops::setBandType(s.p(), b.group, 4));
  const doc::EqInfo e = s.info();
  const doc::BandInfo weak = e.bands[0].at(2);
  s.set(b.gain, 6.0);
  s.set(b.q, 0.7);
  for (int k = 0; k < 60; ++k) {
    const double hz = s.randomHz(), db = std::pow(10.0, s.random(-2.0, 1.0));
    CAPTURE(hz);
    CAPTURE(db);
    s.set(b.frequency, s.randomHz());
    s.set(weak.frequency, hz);
    s.set(weak.q, 40.0);
    s.set(weak.gain, db);
    const Off x = against(gr, e.chain[0], grid, 1, rate);
    CHECK(x.db < 1e-4);
    CHECK(x.degrees < 1e-3);
  }
}

// The values themselves, without a circuit: a section beside something that is not one.
TEST_CASE("VS.45: a delay or a second section leaves its mark on the values a section is checked at") {
  Song s;
  const double rate = 48000.0;
  const std::vector<double> grid = displayGrid();
  std::vector<graph::FitPoint> p;
  std::vector<double> hz;
  for (const size_t i : {1, 5, 7, 11, 15, 3, 9, 13}) {
    hz.push_back(grid[i * grid.size() / 16]);
    p.push_back(graph::fitPoint(hz.back(), rate));
  }
  const auto bell = [&](double f, double q, double db) {
    const double w = std::tan(std::numbers::pi * f / rate), a = std::pow(10.0, db / 20.0);
    return graph::SecondOrder{1.0, a / (q * w), 1.0 / (w * w), 1.0 / (q * w), 1.0 / (w * w)};
  };
  const auto taken = [&](const std::vector<Cx>& h) {
    const auto f = graph::fitSecondOrder(std::span(p).first(5), std::span(h).first(5));
    return f && graph::matches(*f, std::span(p).subspan(5), std::span(h).subspan(5));
  };
  for (int k = 0; k < 400; ++k) {
    const graph::SecondOrder a = bell(s.randomHz(), 0.3 * std::pow(200.0, s.random(0.0, 1.0)), s.random(1.0, 24.0));
    const graph::SecondOrder b = bell(s.randomHz(), 0.3 * std::pow(200.0, s.random(0.0, 1.0)), s.random(-24.0, -0.1));
    const double samples = std::floor(std::pow(10.0, s.random(0.0, 4.0)));
    std::vector<Cx> one, delayed, two;
    for (size_t i = 0; i < p.size(); ++i) {
      one.push_back(a.at(p[i]));
      delayed.push_back(one.back() * std::polar(1.0, -2.0 * std::numbers::pi * hz[i] * samples / rate));
      two.push_back(one.back() * b.at(p[i]));
    }
    CAPTURE(samples);
    CHECK(taken(one));
    CHECK_FALSE(taken(delayed));
    CHECK_FALSE(taken(two));
  }
}

TEST_CASE("VS.45: the chain's curve is its circuit's, whichever bands move from one frame to the next and whichever rest") {
  Song s;
  for (int i = 0; i < 12; ++i) s.run(doc::ops::addBand(s.p(), s.st().ids(), s.eq, 0, 4, 60.0 * std::pow(1.6, i), 0.0));
  const doc::EqInfo e = s.info();
  const std::vector<doc::BandInfo>& bands = e.bands[0];
  REQUIRE(bands.size() == 16);
  const double rate = s.ctx.sampleRate();
  const std::vector<double> grid = displayGrid();
  GroupResponses& gr = s.ctx.groupResponses();
  std::vector<doc::DeviceId> members;
  for (const doc::BandInfo& b : bands) members.push_back(b.group);
  const std::vector<uint8_t> passes(members.size(), 0);
  double worst = 0.0;
  size_t from = 0, count = 0;
  for (int frame = 0; frame < 120; ++frame) {
    if (frame % 7 == 0) {  // other bands move from here on: none, a few, all
      from = static_cast<size_t>(s.random(0.0, 16.0));
      count = frame % 21 == 0 ? 16 : static_cast<size_t>(s.random(0.0, 6.0));
    }
    CAPTURE(frame);
    CAPTURE(from);
    CAPTURE(count);
    for (size_t i = 0; i < count; ++i) {
      const doc::BandInfo& b = bands[(from + i) % bands.size()];
      s.set(b.gain, s.random(-12.0, 12.0));
      s.set(b.frequency, s.randomHz());
    }
    const Off x = against(gr, gr.series(e.chain[0], members, passes, grid, 7), e.chain[0], grid, rate);
    worst = std::max(worst, x.db);
    CHECK(x.db < 1e-4);
    CHECK(x.degrees < 1e-3);
  }
  MESSAGE("worst " << worst << " dB");
}

// L/R and M/S: chain A and chain B are circuits of their own, and the display draws both (the one that is not edited behind).
TEST_CASE("VS.45: in L/R and M/S the display draws each lane's circuit, with other bands on each and some of them moving") {
  for (const doc::EqMode mode : {doc::EqMode::LeftRight, doc::EqMode::MidSide}) {
    CAPTURE(static_cast<int>(mode));
    Song s;
    s.seed = 7 + static_cast<uint32_t>(mode);
    s.run(doc::ops::setEqMode(s.p(), s.st().ids(), s.eq, mode));
    // Five more bands on A and eight on B, of every type; the last of each is a cut of two stages.
    for (uint32_t c = 0; c < 2; ++c) {
      const uint32_t more = c == 0 ? 5 : 8;
      for (uint32_t i = 0; i < more; ++i) s.run(doc::ops::addBand(s.p(), s.st().ids(), s.eq, c, (2 + 3 * i + c) % 8, s.randomHz(), s.random(-9.0, 9.0)));
      s.run(doc::ops::addBand(s.p(), s.st().ids(), s.eq, c, 1, 30.0 + 20.0 * c, 0.0));
      s.run(doc::ops::setBandStages(s.p(), s.info().bands[c].back().group, 2));
    }
    const doc::EqInfo e = s.info();
    REQUIRE(e.bands[0].size() == 10);
    REQUIRE(e.bands[1].size() == 13);
    const auto move = [&](const doc::BandInfo& b) {
      s.set(b.frequency, s.randomHz());
      s.set(b.q, 0.3 * std::pow(200.0, s.random(0.0, 1.0)));
      if (b.gain.valid()) s.set(b.gain, s.random(-12.0, 12.0));
    };
    for (const auto& lane : e.bands)
      for (size_t i = 0; i + 1 < lane.size(); ++i) move(lane[i]);

    TestDriver d(1400, 520);
    panel::PanelHost* host = nullptr;
    host = &d.setRoot<panel::PanelHost>("panel", std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(s.ctx, s.eq, false),
                                                                                         panel::makeDocPanelTarget(s.ctx, s.eq, [&]() -> Widget* { return host; })));
    d.tree().layoutNow();
    REQUIRE(d.enableGpu().ok());
    d.step();
    GroupResponses& gr = s.ctx.groupResponses();
    const double rate = s.ctx.sampleRate();
    const std::vector<double> grid = displayGrid();
    double worstDb = 0.0, worstDegrees = 0.0;
    for (uint32_t frame = 0; frame < 40; ++frame) {
      const uint32_t edited = frame / 20;
      if (frame % 20 == 0) s.set(e.editChain, static_cast<double>(edited));
      CAPTURE(frame);
      // Bands of A, of B, of both, of neither; now and then a cut of two stages.
      uint64_t sections = 0, stages = 0;
      for (uint32_t c = 0; c < 2; ++c) {
        if ((frame >> c & 1u) == 0) continue;
        const size_t n = e.bands[c].size(), from = static_cast<size_t>(s.random(0.0, static_cast<double>(n))), count = 1 + static_cast<size_t>(s.random(0.0, 3.0));
        for (size_t i = 0; i < count; ++i) {
          const size_t at = (from + i) % n;
          move(e.bands[c][at]);
          ++(at + 1 == n ? stages : sections);
        }
      }
      const uint64_t before = gr.solvedPoints();
      host->notifyChanged();
      d.step();
      const uint64_t solved = gr.solvedPoints() - before;
      // (the lane that is edited from here on gets its phase: its cut of two stages on the second grid, once)
      CHECK(solved <= sections * 14 + stages * (8 + 3 + 2 * grid.size()) + (frame == 20 ? grid.size() : 0));
      const panel::Element* shown = nullptr;
      for (size_t i = 0; i < host->panelFace()->elementCount(); ++i)
        if (host->panelFace()->element(i).desc().kind == "response") shown = &host->panelFace()->element(i);
      REQUIRE(shown != nullptr);
      REQUIRE(panel::test::drawsSeries(*shown));
      REQUIRE(panel::test::nodeOf(*shown, e.bands[edited][0].group).has_value());
      for (uint32_t c = 0; c < 2; ++c) {
        CAPTURE(c);
        std::vector<doc::DeviceId> members;
        for (const doc::BandInfo& b : e.bands[c]) members.push_back(b.group);
        // The display's own curve of this lane (nothing is evaluated for it here) against the lane's whole circuit.
        const uint64_t had = gr.evaluations();
        const GroupResponses::Curve* drawn = gr.series(e.chain[c], members, std::vector<uint8_t>(members.size(), 0), grid, grid.size());
        CHECK(gr.evaluations() == had);
        const Off x = against(gr, drawn, e.chain[c], grid, rate);
        worstDb = std::max(worstDb, x.db);
        worstDegrees = std::max(worstDegrees, x.degrees);
        CHECK(x.db < 1e-4);
        CHECK(x.degrees < 1e-3);
        if (c != edited) continue;
        // … and what is on the screen: the edited lane's dB and wrapped phase.
        const size_t per = static_cast<size_t>(drawn->in) * drawn->out;
        std::vector<Cx> want(grid.size() * per);
        REQUIRE(gr.get(e.chain[c])->evaluate(grid, rate, want) == drawn->kind);
        double db = 0.0, degrees = 0.0;
        for (uint32_t k = 0; k < grid.size(); ++k) {
          const Cx h = want[k * per];
          if (std::abs(h) < 1e-3) continue;
          const float at = panel::test::responseX(*shown, k);
          db = std::max(db, std::fabs(static_cast<double>(*panel::test::drawnDb(*shown, at)) - 20.0 * std::log10(std::abs(h))));
          degrees = std::max(degrees, std::fabs(std::remainder(static_cast<double>(panel::test::phaseAt(*shown, at)) - std::arg(h) * 180.0 / std::numbers::pi, 360.0)));
        }
        CHECK(db < 0.01);
        CHECK(degrees < 0.01);
      }
    }
    MESSAGE("worst " << worstDb << " dB, " << worstDegrees << " degrees");
    d.tree().setRoot(std::make_unique<Widget>());
  }
}

// The EQ itself in M/S: L and R cross, each way (mid ± side) / 2. One section when the lanes are alike or one of them is flat; no section
// when each has a band of its own.
TEST_CASE("VS.45: the whole EQ in L/R and M/S, whose channels cross, has its circuit's curve") {
  for (const doc::EqMode mode : {doc::EqMode::LeftRight, doc::EqMode::MidSide}) {
    CAPTURE(static_cast<int>(mode));
    Song s;
    s.run(doc::ops::setEqMode(s.p(), s.st().ids(), s.eq, mode));
    const doc::EqInfo e = s.info();
    GroupResponses& gr = s.ctx.groupResponses();
    const double rate = s.ctx.sampleRate();
    const std::vector<double> grid = displayGrid();
    for (const auto& lane : e.bands)
      for (const doc::BandInfo& b : lane) s.set(b.gain, 0.0);
    const doc::BandInfo &a = e.bands[0].at(1), &b = e.bands[1].at(1);
    for (int k = 0; k < 60; ++k) {
      CAPTURE(k);
      const double hz = s.randomHz(), q = 0.3 * std::pow(200.0, s.random(0.0, 1.0)), db = s.random(-24.0, 24.0);
      s.set(a.frequency, hz);
      s.set(a.q, q);
      s.set(a.gain, db);
      // 0: B is flat, 1: B is like A, 2: B is another.
      s.set(b.frequency, k % 3 == 2 ? s.randomHz() : hz);
      s.set(b.q, k % 3 == 2 ? 0.3 * std::pow(200.0, s.random(0.0, 1.0)) : q);
      s.set(b.gain, k % 3 == 0 ? 0.0 : k % 3 == 1 ? db : s.random(-24.0, 24.0));
      const GroupResponses::Curve* c = gr.curve(e.group, grid, 1);
      REQUIRE(c != nullptr);
      CHECK(c->in == 2);
      CHECK(c->out == 2);
      const Off x = against(gr, c, e.group, grid, rate);
      CHECK(x.db < 1e-4);
      CHECK(x.degrees < 1e-3);
    }
  }
}

TEST_CASE("VS.45: a frame of the EQ's display solves a moving band's circuit at a few frequencies, and a resting band's at none") {
  Song s;
  for (int i = 0; i < 26; ++i) s.run(doc::ops::addBand(s.p(), s.st().ids(), s.eq, 0, 4, 60.0 * std::pow(1.24, i), i % 2 == 0 ? 9.0 : -9.0));
  const std::vector<doc::BandInfo> bands = s.info().bands[0];
  REQUIRE(bands.size() == 30);
  for (const doc::BandInfo& b : bands) s.set(b.q, 12.0);
  TestDriver d(1400, 520);
  panel::PanelHost* host = nullptr;
  host = &d.setRoot<panel::PanelHost>("panel", std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(s.ctx, s.eq, false),
                                                                                       panel::makeDocPanelTarget(s.ctx, s.eq, [&]() -> Widget* { return host; })));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.step();
  GroupResponses& gr = s.ctx.groupResponses();
  const auto frame = [&](size_t moving, double by) {
    for (size_t i = 0; i < moving; ++i) s.set(bands[i].frequency, 50.0 * std::pow(1.2, static_cast<double>(i)) * by);
    const uint64_t before = gr.solvedPoints();
    host->notifyChanged();
    d.step();
    return gr.solvedPoints() - before;
  };
  CHECK(frame(26, 1.01) <= 26 * 14);  // (at every point of the display's two grids: 26 x 1536)
  CHECK(frame(26, 1.02) <= 26 * 14);
  const uint64_t one = frame(1, 1.03);
  CHECK(one > 0);
  CHECK(one <= 14);
  CHECK(frame(0, 1.0) == 0);
  d.tree().setRoot(std::make_unique<Widget>());
}
