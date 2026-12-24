// VS.17c: the sound that is pointed at, cut on its own track (cut_here.h): the right click in the spectrogram with nothing in hand, and the
// EQ button of the highlight's card.
//   the functions   a new line, more of the same line, where it ends; a stroke over a moment, more of it, another moment; a dynamic line; what is
//                   another place, another kind or switched off is left alone; how long a sound lasts
//   a section       VS.50: several stretches of the song as one step, each at what is highlighted there, always or when it gets loud; nothing outside;
//                   more of it, also where they are not alike; with other edges it is another one
//   the menu        by real clicks in Flat, in 3D and at the front edge: whose EQ, one undo step, nothing else changes; a group; nothing there; what
//                   refuses; Track Delay; the card (over the end of a loop: test_visualizer_ahead.cpp)
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/cut_here.h"
#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/highlight_readout.h"
#include "../../src/views/src/visualizer/print_pane.h"
#include "../../src/views/src/visualizer/tool_strip.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/overlay.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::kBar;
using pq::views::vtest::Turned;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);

// What is pointed at: from beat a to b.
CutPlace moment(double hz, double a, double b) { return {hz, kCutOctaves, {{a * kBeat, b * kBeat, hz, kCutOctaves}}}; }

// A tone of `db` at `hz`, from beat a to b; silence between tones has to be printed too.
void tone(PrintStore& s, uint32_t source, double a, double b, double hz, double db, uint32_t revision = 1) {
  dsp::SourceColumn c;
  c.silent = db < -150.0;
  if (!c.silent) {
    const auto row = static_cast<size_t>(dsp::sourceRowOf(static_cast<float>(hz)));
    const auto power = static_cast<float>(std::pow(10.0, db / 10.0));
    for (size_t r = row - 2; r <= row + 2; ++r) c.power[r] = power * (r == row ? 1.0f : 0.3f);
  }
  s.write(source, a * kBeat, b * kBeat, revision, c);
  s.flush(source);
}

// Vocals and Pad, audio tracks, 64 beats. The Vocals sing 1 kHz on beats 33 to 34.5 and 36 to 37, the Pad holds 300 Hz all the time.
struct Cutting : Turned {
  doc::TrackId vocals, pad;
  explicit Cutting(uint32_t wide = 1100, uint32_t high = 560) : Turned(wide, high) {
    vocals = add("Vocals", 0xE86CC4), pad = add("Pad", 0x8499F0);
    ctx.setStartMarker(static_cast<Ticks>(34.0 * kBeat));
    tone(port.store, 0, 0.0, 33.0, 1000.0, -200.0), tone(port.store, 0, 33.0, 34.5, 1000.0, -20.0), tone(port.store, 0, 34.5, 36.0, 1000.0, -200.0);
    tone(port.store, 0, 36.0, 37.0, 1000.0, -20.0), tone(port.store, 0, 37.0, 64.0, 1000.0, -200.0);
    tone(port.store, 1, 0.0, 64.0, 300.0, -30.0);
  }
  doc::TrackId add(const char* name, uint32_t rgb, doc::TrackKind kind = doc::TrackKind::Audio, doc::TrackId parent = {}) {
    const doc::TrackId t = track(name, rgb, kind, parent);
    port.list.back().paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});
    return t;
  }
  Menu* open(Vec2 at) {
    d.click(at, mod::kNone, PointerButton::Right);
    return dynamic_cast<Menu*>(layer->top());
  }
  const MenuItem& item(const std::string& starts) {
    auto* m = dynamic_cast<Menu*>(layer->top());
    REQUIRE(m != nullptr);
    for (const MenuItem& i : m->items())
      if (i.label.starts_with(starts)) return i;
    FAIL("no item " << starts);
    return m->items().front();
  }
  bool has(const std::string& starts) {
    auto* m = dynamic_cast<Menu*>(layer->top());
    return m != nullptr && std::any_of(m->items().begin(), m->items().end(), [&](const MenuItem& i) { return i.label.starts_with(starts); });
  }
  void choose(const std::string& starts) {
    auto* m = dynamic_cast<Menu*>(layer->top());
    REQUIRE(m != nullptr);
    for (int32_t i = 0; i < static_cast<int32_t>(m->items().size()); ++i)
      if (m->items()[static_cast<size_t>(i)].label.starts_with(starts)) {
        REQUIRE(m->items()[static_cast<size_t>(i)].enabled);
        d.click(vtest::centre(m->itemRect(i)));
        d.advance(0.1);
        CHECK(layer->top() != m);
        return;
      }
    FAIL("no item " << starts);
  }
  // The bands that do something.
  std::vector<doc::PaintBand> cutsOn(doc::TrackId t) {
    std::vector<doc::PaintBand> out;
    for (const doc::PaintEq& e : doc::paintEqs(*ctx.doc(), t))
      for (const doc::PaintBand& b : e.bands)
        if (b.gain.lane || std::fabs(b.gain.at(0.0)) >= PaintSettings::kMinDb) out.push_back(b);
    return out;
  }
  std::vector<doc::PaintedStroke> strokesOn(doc::TrackId t) {
    const auto e = doc::paintEq(*ctx.doc(), t);
    return e ? doc::paintedStrokes(*e) : std::vector<doc::PaintedStroke>{};
  }
  // What the EQ does to a sound of `hz` at that beat: its lines and strokes, with those that act when it gets loud, or only them.
  double doesAt(doc::TrackId t, double beat, double hz, std::optional<bool> dynamic = {}) {
    double db = 0.0;
    for (const doc::PaintEq& e : doc::paintEqs(*ctx.doc(), t))
      for (const doc::PaintBand& b : e.bands)
        if (e.active && b.active && (!dynamic || *dynamic == b.dynamic)) db += doc::bellDb(b.frequency.at(beat * kBeat), b.q.at(beat * kBeat), b.gain.at(beat * kBeat), hz);
    return db;
  }
  bool run(const doc::ops::EditResult& r) {
    REQUIRE(r.ok());
    return !r->empty() && ctx.store().dispatch(r->command).ok();
  }
  bool cut(const CutPlace& at, Cut how, const CutLoudness& loud = {}) { return run(cutHere(*ctx.doc(), ctx.store().ids(), vocals, at, how, loud)); }
};

}  // namespace

// ---- the functions -----------------------------------------------------------------------------------------------------------------

TEST_CASE("cut here: a new line; again there it is the same line that takes more, up to what an EQ can; undo is one step each") {
  Cutting s;
  const CutPlace at{1000.0};
  for (const double db : {-3.0, -6.0, -9.0, -12.0, -15.0, -18.0, -21.0, -24.0}) {
    const auto before = doc::paintEq(*s.ctx.doc(), s.vocals);
    CHECK(cutSize(before, at, Cut::Song).db == doctest::Approx(db));
    CHECK(cutSize(before, at, Cut::Song).more == CutSize::More::Yes);
    const size_t steps = s.steps();
    REQUIRE(s.cut(at, Cut::Song));
    CHECK(s.steps() == steps + 1);
    REQUIRE(s.cutsOn(s.vocals).size() == 1);
    const doc::PaintBand b = s.cutsOn(s.vocals)[0];
    CHECK(b.still());
    CHECK_FALSE(b.dynamic);
    CHECK(b.gain.at(0.0) == doctest::Approx(db).epsilon(0.01));
    CHECK(b.frequency.at(0.0) == doctest::Approx(1000.0).epsilon(0.01));
    CHECK(widthOfQ(b.q.at(0.0)) == doctest::Approx(kCutOctaves).epsilon(0.05));
  }
  CHECK(cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), at, Cut::Song).more == CutSize::More::End);
  REQUIRE(s.ctx.store().undo());
  CHECK(s.cutsOn(s.vocals)[0].gain.at(0.0) == doctest::Approx(-21.0).epsilon(0.01));
  // A little beside it is the same sound; an octave away is another.
  REQUIRE(s.cut({1100.0}, Cut::Song));
  CHECK(s.cutsOn(s.vocals).size() == 1);
  CHECK(s.cutsOn(s.vocals)[0].frequency.at(0.0) == doctest::Approx(1000.0).epsilon(0.01));
  REQUIRE(s.cut({2000.0}, Cut::Song));
  CHECK(s.cutsOn(s.vocals).size() == 2);
  // Much wider is another too.
  REQUIRE(s.cut({1000.0, 3.0}, Cut::Song));
  CHECK(s.cutsOn(s.vocals).size() == 3);
  CHECK(s.cutsOn(s.pad).empty());
}

TEST_CASE("cut here: a band that boosts there comes down in the same steps, and goes where nothing is left of it; one that does nothing is no line") {
  Cutting s;
  const doc::DeviceId up = s.bell("Vocals", 1000.0, 4.0, qOfWidth(0.5));
  REQUIRE(s.cut({1000.0}, Cut::Song));
  REQUIRE(s.cutsOn(s.vocals).size() == 1);
  CHECK(s.cutsOn(s.vocals)[0].id == up);
  CHECK(s.cutsOn(s.vocals)[0].gain.at(0.0) == doctest::Approx(1.0).epsilon(0.02));
  REQUIRE(s.cut({1000.0}, Cut::Song));
  CHECK(s.cutsOn(s.vocals)[0].gain.at(0.0) == doctest::Approx(-2.0).epsilon(0.02));
  (void)s.bell("Vocals", 4000.0, 3.0, qOfWidth(0.5));
  CHECK(cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), {4000.0}, Cut::Song).db == doctest::Approx(0.0));
  REQUIRE(s.cut({4000.0}, Cut::Song));
  REQUIRE(s.cutsOn(s.vocals).size() == 1);
  CHECK(s.cutsOn(s.vocals)[0].id == up);
  const doc::DeviceId idle = s.bell("Pad", 1000.0, 0.1, qOfWidth(0.5));
  CHECK(lineThere(doc::paintEq(*s.ctx.doc(), s.pad), {1000.0}, false) == nullptr);
  CHECK(cutSize(doc::paintEq(*s.ctx.doc(), s.pad), {1000.0}, Cut::Song).db == doctest::Approx(-3.0));
  (void)idle;
}

TEST_CASE("cut here: a moment is a stroke with short ends; again it is that stroke that takes more; another moment is another stroke in the same band") {
  Cutting s;
  const CutPlace at = moment(1000.0, 33.0, 34.5);
  REQUIRE(s.cut(at, Cut::Section));
  std::vector<doc::PaintedStroke> strokes = s.strokesOn(s.vocals);
  REQUIRE(strokes.size() == 1);
  CHECK(strokes[0].db() == doctest::Approx(-3.0).epsilon(0.01));
  CHECK(strokes[0].from == static_cast<Ticks>(33.0 * kBeat) - kCutFade);
  CHECK(strokes[0].to == static_cast<Ticks>(34.5 * kBeat) + kCutFade);
  // All of it from the first tick of the sound to its last, nothing outside.
  const auto eq = *doc::paintEq(*s.ctx.doc(), s.vocals);
  for (const double beat : {33.0, 33.7, 34.5}) CHECK(doc::strokeDb(eq, strokes[0], beat * kBeat, 1000.0) == doctest::Approx(-3.0).epsilon(0.02));
  for (const double beat : {32.8, 34.7}) CHECK(std::fabs(doc::strokeDb(eq, strokes[0], beat * kBeat, 1000.0)) < 0.01);
  CHECK(cutSize(eq, at, Cut::Section).db == doctest::Approx(-6.0).epsilon(0.01));
  REQUIRE(s.cut(at, Cut::Section));
  strokes = s.strokesOn(s.vocals);
  REQUIRE(strokes.size() == 1);
  CHECK(strokes[0].db() == doctest::Approx(-6.0).epsilon(0.01));
  const size_t bands = doc::paintEq(*s.ctx.doc(), s.vocals)->bands.size();
  REQUIRE(s.cut(moment(1000.0, 36.0, 37.0), Cut::Section));
  strokes = s.strokesOn(s.vocals);
  REQUIRE(strokes.size() == 2);
  CHECK(strokes[0].db() == doctest::Approx(-6.0).epsilon(0.01));
  CHECK(strokes[1].db() == doctest::Approx(-3.0).epsilon(0.01));
  CHECK(doc::paintEq(*s.ctx.doc(), s.vocals)->bands.size() == bands);
  // The whole song is another thing: a line beside the strokes.
  REQUIRE(s.cut(at, Cut::Song));
  CHECK(s.strokesOn(s.vocals).size() == 2);
  CHECK(lineThere(doc::paintEq(*s.ctx.doc(), s.vocals), at, false) != nullptr);
  // At the very beginning of the song.
  REQUIRE(s.cut(moment(4000.0, 0.0, 1.0), Cut::Section));
  CHECK(s.strokesOn(s.vocals).front().from >= 0);
}

TEST_CASE("cut here: when it gets loud is a dynamic line beside a static one; again there it takes more of the loud moments, not only may") {
  Cutting s;
  const CutPlace at{1000.0};
  REQUIRE(s.cut(at, Cut::Song));
  const auto dynamic = [&] {
    for (const doc::PaintBand& b : s.cutsOn(s.vocals))
      if (b.dynamic) return b;
    return doc::PaintBand{};
  };
  // What it takes of a sound of so many dB (pq/dsp/band_dynamics.h).
  const auto takes = [&](double db) {
    const doc::PaintBand b = dynamic();
    return std::min(-b.gain.at(0.0), std::max(0.0, db - b.threshold.at(0.0)) * (1.0 - 1.0 / b.ratio.at(0.0)));
  };
  const auto size = [&](const CutLoudness& loud) { return cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), at, Cut::SongLoud, loud); };
  const CutLoudness hits{Loudness{-20.0, -40.0}};
  double was = 0.0;
  for (const double db : {-3.0, -6.0, -9.0, -12.0}) {
    CHECK(size(hits).db == doctest::Approx(db).epsilon(0.01));
    CHECK(size(hits).more == CutSize::More::Yes);
    REQUIRE(s.cut(at, Cut::SongLoud, hits));
    CHECK(s.cutsOn(s.vocals).size() == 2);
    CHECK(dynamic().gain.at(0.0) == doctest::Approx(db).epsilon(0.01));
    CHECK(takes(-20.0) == doctest::Approx(-0.5 * db).epsilon(0.02));  // half of it at the loud moments, as a line that is drawn
    CHECK(takes(-20.0) > was + 1.0);
    CHECK(takes(-40.0) == 0.0);  // and nothing of the others
    was = takes(-20.0);
  }
  // Set lower by hand: it stays as much lower.
  const double by = dynamic().threshold.at(0.0) - 5.0;
  doc::ops::PaintBandEdit e;
  e.band = dynamic().id, e.thresholdDb = by;
  REQUIRE(s.run(doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), {s.vocals}, std::span(&e, 1), "Threshold")));
  REQUIRE(s.cut(at, Cut::SongLoud, hits));
  CHECK(dynamic().threshold.at(0.0) == doctest::Approx(by - 2.0).epsilon(0.01));
}

TEST_CASE("cut here: what is as loud all the time has no loud moments: the dynamic line is offered once, and more of it is not") {
  Cutting s;
  const CutLoudness held{Loudness{-20.0, -20.5}};
  const CutPlace at{1000.0};
  REQUIRE(s.cut(at, Cut::SongLoud, held));
  const CutSize size = cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), at, Cut::SongLoud, held);
  CHECK(size.more == CutSize::More::Steady);
  CHECK(size.db == doctest::Approx(-3.0).epsilon(0.01));
  CHECK(cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), at, Cut::Song, held).more == CutSize::More::Yes);
  // In the menu: the Pad holds its tone all the time.
  const doc::TrackId hits = s.add("Hits", 0xEF7B7B);
  for (int k = 0; k < 16; ++k) tone(s.port.store, 2, 4.0 * k, 4.0 * k + 1.0, 4000.0, -20.0), tone(s.port.store, 2, 4.0 * k + 1.0, 4.0 * k + 4.0, 4000.0, -40.0);
  s.show(4, 12);
  REQUIRE(s.open(s.flatAt(40.0 * kBeat, 300.0)) != nullptr);
  CHECK(s.item("Cut in the whole song when it gets loud").shortcut == "up to \xE2\x88\x92" "3 dB");
  s.choose("Cut in the whole song when it gets loud");
  s.settle(0.1);
  REQUIRE(s.open(s.flatAt(40.0 * kBeat, 300.0)) != nullptr);
  CHECK_FALSE(s.item("Cut in the whole song when it gets loud").enabled);
  CHECK(s.item("Cut in the whole song when it gets loud").shortcut == "up to \xE2\x88\x92" "3 dB");
  CHECK(s.item("Cut in the whole song when it gets loud").info.find("all the time") != std::string::npos);
  CHECK(s.item("Cut in the whole song").enabled);
  s.d.press("Escape");
  // Hits over a quiet tail have some: more of it each time, and the line starts lower.
  double threshold = 0.0;
  for (const char* said : {"up to \xE2\x88\x92" "3 dB", "up to \xE2\x88\x92" "6 dB", "up to \xE2\x88\x92" "9 dB"}) {
    REQUIRE(s.open(s.flatAt(40.5 * kBeat, 4000.0)) != nullptr);
    CHECK(s.item("Cut in the whole song when it gets loud").shortcut == said);
    s.choose("Cut in the whole song when it gets loud");
    s.settle(0.1);
    REQUIRE(s.cutsOn(hits).size() == 1);
    CHECK(s.cutsOn(hits)[0].threshold.at(0.0) < threshold - 1.5);
    threshold = s.cutsOn(hits)[0].threshold.at(0.0);
  }
}

TEST_CASE("cut here: how long the sound lasts that is pointed at") {
  PrintStore store;
  tone(store, 0, 0.0, 8.0, 1000.0, -200.0), tone(store, 0, 8.0, 10.0, 1000.0, -20.0), tone(store, 0, 10.0, 12.0, 1000.0, -26.0);
  tone(store, 0, 12.0, 14.0, 1000.0, -40.0), tone(store, 0, 14.0, 16.0, 1000.0, -20.0), tone(store, 0, 16.0, 24.0, 1000.0, -200.0);
  const auto of = [&](double beat, double hz, double least = 0.0, double most = 24.0) {
    const auto m = momentOf(store, 0, beat * kBeat, static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz))), least * kBeat, most * kBeat);
    return m ? std::optional(std::pair{m->first / kBeat, m->second / kBeat}) : std::nullopt;
  };
  constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks) / kBeat;
  const auto from = [&](double beat, double a, double b) {
    CAPTURE(beat);
    const auto m = of(beat, 1000.0);
    REQUIRE(m.has_value());
    CHECK(std::fabs(m->first - a) <= 1.5 * kColumn);
    CHECK(std::fabs(m->second - b) <= 1.5 * kColumn);
  };
  from(9.0, 8.0, 12.0);    // 6 dB less is still the same sound, 20 dB less is not
  from(8.01, 8.0, 12.0);
  from(13.0, 8.0, 16.0);   // the faint part pointed at: all of it, down to 12 dB under that
  from(15.0, 14.0, 16.0);
  CHECK_FALSE(of(4.0, 1000.0).has_value());
  CHECK_FALSE(of(9.0, 3000.0).has_value());
  CHECK_FALSE(of(40.0, 1000.0, 0.0, 48.0).has_value());  // (never printed)
  const auto held = of(9.0, 1000.0, 8.5, 9.5);  // no more than that
  REQUIRE(held.has_value());
  CHECK(held->first == doctest::Approx(8.5));
  CHECK(held->second == doctest::Approx(9.5));
}

// ---- a section (VS.50) ---------------------------------------------------------------------------------------------------------------

TEST_CASE("cut here: a section is all of its stretches, each at what is highlighted there, in one step; the rest of the song is as it was") {
  for (const Cut how : {Cut::Section, Cut::SectionLoud}) {
    CAPTURE(whenLoud(how));
    Cutting s;
    CutPlace at{1000.0, 4.0, {{8.0 * kBeat, 10.0 * kBeat, 400.0, 1.0}, {20.0 * kBeat, 21.0 * kBeat, 2500.0, 0.5}}, true};
    const CutLoudness loud{Loudness{-20.0, -50.0}, Loudness{-32.0, -60.0}};
    REQUIRE(doc::paintEqs(*s.ctx.doc(), s.vocals).empty());
    CHECK(cutSize(std::nullopt, at, how, loud).db == doctest::Approx(-3.0));
    const size_t steps = s.steps();
    REQUIRE(s.cut(at, how, loud));
    CHECK(s.steps() == steps + 1);
    REQUIRE(doc::paintEqs(*s.ctx.doc(), s.vocals).size() == 1);  // (the first stroke made it, the second went into it)
    std::vector<doc::PaintedStroke> strokes = s.strokesOn(s.vocals);
    REQUIRE(strokes.size() == 2);
    for (size_t i = 0; i < 2; ++i) {
      CAPTURE(i);
      REQUIRE(strokes[i].parts.size() == 1);
      CHECK(strokes[i].parts[0].hz == doctest::Approx(at.parts[i].hz).epsilon(0.01));
      CHECK(widthOfQ(strokes[i].parts[0].q) == doctest::Approx(at.parts[i].octaves).epsilon(0.05));
      CHECK(strokes[i].from == static_cast<Ticks>(at.parts[i].from) - kCutFade);
      CHECK(strokes[i].to == static_cast<Ticks>(at.parts[i].to) + kCutFade);
      CHECK(strokes[i].db() == doctest::Approx(-3.0).epsilon(0.01));
      REQUIRE(strokes[i].threshold().has_value() == whenLoud(how));
      if (whenLoud(how)) CHECK(*strokes[i].threshold() == doctest::Approx(thresholdFor(*loud[i], 3.0, doc::kBandRatio)).epsilon(0.01));  // each its own
    }
    for (const double beat : {8.0, 9.0, 10.0}) CHECK(s.doesAt(s.vocals, beat, 400.0) == doctest::Approx(-3.0).epsilon(0.02));
    for (const double beat : {20.0, 20.5, 21.0}) CHECK(s.doesAt(s.vocals, beat, 2500.0) == doctest::Approx(-3.0).epsilon(0.02));
    double most = 0.0;
    for (double beat = 0.0; beat < 64.0; beat += 0.05)
      if (std::fabs(beat - 9.0) > 1.13 && std::fabs(beat - 20.5) > 0.63)
        for (const double hz : {100.0, 400.0, 1000.0, 2500.0, 8000.0}) most = std::max(most, std::fabs(s.doesAt(s.vocals, beat, hz)));
    CHECK(most < 1e-4);
    // Once more: both of them, in one step.
    CHECK(cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), at, how, loud).db == doctest::Approx(-6.0).epsilon(0.01));
    const std::vector<doc::PaintedStroke> was = strokes;
    REQUIRE(s.cut(at, how, loud));
    CHECK(s.steps() == steps + 2);
    strokes = s.strokesOn(s.vocals);
    REQUIRE(strokes.size() == 2);
    for (size_t i = 0; i < 2; ++i) {
      CHECK(strokes[i].db() == doctest::Approx(-6.0).epsilon(0.01));
      if (whenLoud(how)) CHECK(*strokes[i].threshold() == doctest::Approx(thresholdFor(*loud[i], 6.0, doc::kBandRatio)).epsilon(0.01));  // (it takes more, not only may)
    }
    REQUIRE(s.ctx.store().undo());
    strokes = s.strokesOn(s.vocals);
    REQUIRE(strokes.size() == 2);
    for (size_t i = 0; i < 2; ++i) CHECK(strokes[i].parts == was[i].parts);
    REQUIRE(s.ctx.store().undo());
    CHECK(s.strokesOn(s.vocals).empty());
    CHECK(doc::paintEqs(*s.ctx.doc(), s.vocals).empty());
  }
}

TEST_CASE("cut here: static and dynamic, section and whole song are four things: none is taken for another, and they add up") {
  Cutting s;
  const CutPlace at{1000.0, 1.0, {{8.0 * kBeat, 10.0 * kBeat, 1000.0, 1.0}}, true};
  const CutLoudness loud{Loudness{-20.0, -50.0}};
  for (const Cut how : {Cut::Section, Cut::SectionLoud, Cut::Song, Cut::SongLoud}) {
    CHECK(cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), at, how, loud).db == doctest::Approx(-3.0));
    REQUIRE(s.cut(at, how, loud));
  }
  CHECK(s.strokesOn(s.vocals).size() == 2);
  CHECK(s.cutsOn(s.vocals).size() == 4);
  for (const Cut how : {Cut::Section, Cut::SectionLoud, Cut::Song, Cut::SongLoud}) CHECK(cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), at, how, loud).db == doctest::Approx(-6.0).epsilon(0.01));
  CHECK(s.doesAt(s.vocals, 9.0, 1000.0, false) == doctest::Approx(-6.0).epsilon(0.02));
  CHECK(s.doesAt(s.vocals, 9.0, 1000.0, true) == doctest::Approx(-6.0).epsilon(0.02));
  CHECK(s.doesAt(s.vocals, 30.0, 1000.0, false) == doctest::Approx(-3.0).epsilon(0.02));
  CHECK(s.doesAt(s.vocals, 30.0, 1000.0, true) == doctest::Approx(-3.0).epsilon(0.02));
}

TEST_CASE("cut here: a section with other edges is another one, all of it is cut; a sound that is pointed at a little beside is the same") {
  const auto place = [](double a, double b, double hz, double octaves, bool drawn) { return CutPlace{hz, octaves, {{a * kBeat, b * kBeat, hz, octaves}}, drawn}; };
  for (const bool drawn : {false, true}) {
    CAPTURE(drawn);
    Cutting s;
    REQUIRE(s.cut(place(8.0, 16.0, 1000.0, 1.0, drawn), Cut::Section));
    REQUIRE(s.cut(place(8.0, 19.0, 1000.0, 1.0, drawn), Cut::Section));
    CHECK(s.strokesOn(s.vocals).size() == (drawn ? 2 : 1));
    CHECK(s.doesAt(s.vocals, 10.0, 1000.0) == doctest::Approx(-6.0).epsilon(0.02));
    CHECK(s.doesAt(s.vocals, 18.0, 1000.0) == doctest::Approx(drawn ? -3.0 : 0.0).epsilon(0.02));
    // Wider, over the whole song.
    REQUIRE(s.cut(place(0.0, 0.0, 300.0, 1.0, drawn), Cut::Song));
    REQUIRE(s.cut(place(0.0, 0.0, 380.0, 1.7, drawn), Cut::Song));
    CHECK(s.cutsOn(s.vocals).size() == (drawn ? 4 : 2));
  }
}

TEST_CASE("cut here: stretches that are not cut alike get 3 dB more each, up to what an EQ can; one that is done stays") {
  Cutting s;
  const CutPart a{8.0 * kBeat, 10.0 * kBeat, 1000.0, 1.0}, b{20.0 * kBeat, 21.0 * kBeat, 1000.0, 1.0};
  const CutPlace first{1000.0, 1.0, {a}, true}, both{1000.0, 1.0, {a, b}, true};
  const auto size = [&](const CutPlace& at) { return cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), at, Cut::Section); };
  for (int i = 0; i < 7; ++i) REQUIRE(s.cut(first, Cut::Section));
  CHECK(size(both).apart);
  CHECK(size(both).more == CutSize::More::Yes);
  REQUIRE(s.cut(both, Cut::Section));
  CHECK(s.doesAt(s.vocals, 9.0, 1000.0) == doctest::Approx(-24.0).epsilon(0.01));
  CHECK(s.doesAt(s.vocals, 20.5, 1000.0) == doctest::Approx(-3.0).epsilon(0.01));
  CHECK(size(first).more == CutSize::More::End);
  CHECK(size(both).more == CutSize::More::Yes);
  const size_t steps = s.steps();
  REQUIRE(s.cut(both, Cut::Section));
  CHECK(s.steps() == steps + 1);
  CHECK(s.doesAt(s.vocals, 9.0, 1000.0) == doctest::Approx(-24.0).epsilon(0.01));
  CHECK(s.doesAt(s.vocals, 20.5, 1000.0) == doctest::Approx(-6.0).epsilon(0.01));
  for (int i = 0; i < 6; ++i) REQUIRE(s.cut(both, Cut::Section));
  CHECK(size(both).more == CutSize::More::End);
  CHECK_FALSE(size(both).apart);
  const doc::ops::EditResult none = cutHere(*s.ctx.doc(), s.ctx.store().ids(), s.vocals, both, Cut::Section);
  REQUIRE(none.ok());
  CHECK(none->empty());
}

TEST_CASE("cut here: a dynamic section: a stretch nothing is known of goes by another one; what is as loud all the time has no more to give") {
  Cutting s;
  const CutPlace at{1000.0, 1.0, {{8.0 * kBeat, 10.0 * kBeat, 1000.0, 1.0}, {20.0 * kBeat, 21.0 * kBeat, 1000.0, 1.0}}, true};
  const CutLoudness one{std::nullopt, Loudness{-26.0, -26.2}};
  REQUIRE(s.cut(at, Cut::SectionLoud, one));
  std::vector<doc::PaintedStroke> strokes = s.strokesOn(s.vocals);
  REQUIRE(strokes.size() == 2);
  CHECK(*strokes[0].threshold() == doctest::Approx(-28.0).epsilon(0.01));
  CHECK(*strokes[1].threshold() == doctest::Approx(-28.0).epsilon(0.01));
  CHECK(cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), at, Cut::SectionLoud, one).more == CutSize::More::Steady);
  // One of the two has loud moments: that one takes more.
  const CutLoudness hits{Loudness{-26.0, -26.2}, Loudness{-20.0, -60.0}};
  CHECK(cutSize(doc::paintEq(*s.ctx.doc(), s.vocals), at, Cut::SectionLoud, hits).more == CutSize::More::Yes);
  REQUIRE(s.cut(at, Cut::SectionLoud, hits));
  strokes = s.strokesOn(s.vocals);
  REQUIRE(strokes.size() == 2);
  CHECK(strokes[0].db() == doctest::Approx(-3.0).epsilon(0.01));
  CHECK(strokes[1].db() == doctest::Approx(-6.0).epsilon(0.01));
}

TEST_CASE("cut here: the stretches of a section are in order and apart; between two that are close there is still a way back to the sound") {
  const auto t = [](double x) { return x * kBeat; };
  const std::vector<CutPart> made = sectionOf({{t(20.0), t(21.0), 1000.0, 1.0}, {t(4.0), t(5.0), 500.0, 1.0}, {t(5.01), t(6.0), 1000.0, 1.0}, {t(6.1), t(7.0), 2000.0, 1.0}, {t(3.0), t(3.0), 90.0, 1.0}});
  REQUIRE(made.size() == 3);
  CHECK(made[0].from == t(4.0));
  CHECK(made[0].to == t(6.0));
  CHECK(std::log2(made[0].hz) == doctest::Approx(std::log2(1000.0) - 0.5));  // from half an octave under 500 Hz to half of one over 1 kHz
  CHECK(made[0].octaves == doctest::Approx(2.0));
  CHECK(made[1].from == t(6.1));
  CHECK(made[2].from == t(20.0));
  Cutting s;
  REQUIRE(s.cut({1000.0, 1.0, made, true}, Cut::Section));
  CHECK(s.strokesOn(s.vocals).size() == 3);
  for (const double hz : {300.0, 1000.0, 2000.0}) CHECK(std::fabs(s.doesAt(s.vocals, 6.05, hz)) < 0.1);
  CHECK(s.doesAt(s.vocals, 6.0, made[0].hz) == doctest::Approx(-3.0).epsilon(0.03));
  CHECK(s.doesAt(s.vocals, 6.1, 2000.0) == doctest::Approx(-3.0).epsilon(0.03));
  REQUIRE(s.cut({1000.0, 1.0, made, true}, Cut::Section));  // (it finds them again)
  CHECK(s.strokesOn(s.vocals).size() == 3);
}

// ---- the menu --------------------------------------------------------------------------------------------------------------------------

TEST_CASE("cut here: a right click with nothing in hand cuts the sound there on its own track, in Flat and in 3D") {
  for (const char* view : {"flat", "turned"})
    for (const char* what : {"Cut in the whole song", "Cut only this moment", "Cut in the whole song when it gets loud"}) {
      CAPTURE(std::string(view));
      CAPTURE(std::string(what));
      Cutting s;
      s.show(4, 12);
      if (std::string(view) != "flat") s.to(view);
      const bool flat = std::string(view) == "flat";
      const Vec2 at = flat ? s.flatAt(33.8 * kBeat, 1000.0) : s.turn().onLand(33.8 * kBeat, 1000.0);
      const std::vector<uint32_t> drawn = s.w->drawn();
      const doc::PaintTarget target = s.w->target();
      const size_t steps = s.steps();
      REQUIRE(s.open(at) != nullptr);
      CHECK(s.item("Vocals at ").enabled == false);
      CHECK(s.item("Cut in the whole song").shortcut == "\xE2\x88\x92" "3 dB");
      CHECK(s.steps() == steps);
      s.choose(what);
      CHECK(s.steps() == steps + 1);
      const std::vector<doc::PaintBand> cuts = s.cutsOn(s.vocals);
      REQUIRE(cuts.size() == 1);
      CHECK(cuts[0].dynamic == (std::string(what) == "Cut in the whole song when it gets loud"));
      CHECK(s.cutsOn(s.pad).empty());
      CHECK(s.cutsOn(s.ctx.doc()->master->id).empty());
      if (std::string(what) == "Cut only this moment") {
        const std::vector<doc::PaintedStroke> strokes = s.strokesOn(s.vocals);
        REQUIRE(strokes.size() == 1);
        CHECK(std::fabs(static_cast<double>(strokes[0].from + kCutFade) - 33.0 * kBeat) <= 1.5 * static_cast<double>(PrintStore::kColumnTicks));
        CHECK(std::fabs(static_cast<double>(strokes[0].to - kCutFade) - 34.5 * kBeat) <= 1.5 * static_cast<double>(PrintStore::kColumnTicks));
        CHECK(strokes[0].parts[0].hz == doctest::Approx(1000.0).epsilon(0.05));
      } else {
        CHECK(cuts[0].frequency.at(0.0) == doctest::Approx(1000.0).epsilon(0.05));
        CHECK(cuts[0].gain.at(0.0) == doctest::Approx(-3.0).epsilon(0.01));
      }
      // Nothing else is another: what is shown, whose EQ is drawn on, the tool.
      CHECK(s.w->drawn() == drawn);
      CHECK(s.w->target().track == target.track);
      CHECK(s.w->tools().mode() == PlotMode::Find);
      CHECK(s.ctx.status().find("Vocals") != std::string::npos);
      REQUIRE(s.ctx.store().undo());
      CHECK(s.cutsOn(s.vocals).empty());
      REQUIRE(s.ctx.store().redo());
      // Again: the same one, and the menu says what it will be.
      s.settle(0.1);
      REQUIRE(s.open(at) != nullptr);
      if (std::string(what) == "Cut in the whole song when it gets loud") {  // (all that they sing is as loud: there is no more of that)
        CHECK_FALSE(s.item(what).enabled);
        continue;
      }
      CHECK(s.item(what).shortcut == "\xE2\x88\x92" "6 dB");
      s.choose(what);
      CHECK(s.cutsOn(s.vocals).size() == 1);
    }
}

TEST_CASE("cut here: the front edge has the sound of now; a right drag turns and opens nothing; a tool in hand has its own right click") {
  Cutting s;
  s.show(4, 12);
  s.to("front");
  const Vec2 at = s.turn().place(300.0, -36.0);
  REQUIRE(s.open(at) != nullptr);
  CHECK(s.has("Pad at "));
  s.choose("Cut in the whole song");
  CHECK(s.cutsOn(s.pad).size() == 1);
  s.to("turned");
  const cam3d::Pose was = s.turn().pose();
  s.turnBy(30.0, 0.0);
  CHECK(std::fabs(s.turn().pose().yaw - was.yaw) > 5.0f);
  CHECK(dynamic_cast<Menu*>(s.layer->top()) == nullptr);
  s.to("flat");
  s.hold(PlotMode::EqLine);
  const size_t steps = s.steps();
  s.d.click(s.flatAt(33.8 * kBeat, 5000.0), mod::kNone, PointerButton::Right);
  CHECK(dynamic_cast<Menu*>(s.layer->top()) == nullptr);
  CHECK(s.steps() == steps);
}

TEST_CASE("cut here: a group is cut on the group's track, and can be opened from there; one track can be shown alone or selected") {
  Cutting s;
  const doc::TrackId drums = s.add("Drums", 0xEF7B7B, doc::TrackKind::Group), kick = s.add("Kick", 0xEF7B7B, doc::TrackKind::Audio, drums);
  tone(s.port.store, 2, 0.0, 64.0, 5000.0, -20.0), tone(s.port.store, 3, 0.0, 64.0, 5000.0, -20.0);
  s.show(4, 12);
  const Vec2 at = s.flatAt(40.0 * kBeat, 5000.0);
  REQUIRE(s.open(at) != nullptr);
  CHECK(s.has("Drums at "));
  s.choose("Cut in the whole song");
  CHECK(s.cutsOn(drums).size() == 1);
  CHECK(s.cutsOn(kick).empty());
  REQUIRE(s.open(at) != nullptr);
  s.choose("Show its tracks");
  REQUIRE(s.open(at) != nullptr);
  CHECK(s.has("Kick at "));
  CHECK_FALSE(s.has("Show its tracks"));
  s.choose("Show only Kick");
  CHECK(s.w->drawn().size() == 1);
  REQUIRE(s.open(at) != nullptr);
  CHECK_FALSE(s.has("Show only"));
  s.choose("Select the track");
  CHECK(s.ctx.selectedTrack() == kick);
}

TEST_CASE("cut here: what cannot be done is there, greyed, and says why") {
  Cutting s;
  const doc::TrackId keys = s.add("Keys", 0x18ADC4, doc::TrackKind::Midi);
  tone(s.port.store, 2, 0.0, 64.0, 5000.0, -20.0);
  s.show(4, 12);
  REQUIRE(s.open(s.flatAt(40.0 * kBeat, 12000.0)) != nullptr);
  CHECK(s.item("Nothing sounds here").enabled == false);
  s.d.press("Escape");
  // A MIDI track without an instrument, a frozen track: as the tools say it.
  REQUIRE(s.open(s.flatAt(40.0 * kBeat, 5000.0)) != nullptr);
  for (const char* what : {"Cut in the whole song", "Cut only this moment", "Cut in the whole song when it gets loud"}) {
    CHECK_FALSE(s.item(what).enabled);
    CHECK(s.item(what).info == doc::paintRefusal(*s.ctx.doc(), {keys}));
  }
  CHECK(s.item("Show only Keys").enabled);
  s.d.press("Escape");
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackFrozen{s.vocals, true}).ok());
  s.settle(0.1);
  REQUIRE(s.open(s.flatAt(33.8 * kBeat, 1000.0)) != nullptr);
  CHECK_FALSE(s.item("Cut in the whole song").enabled);
  CHECK(s.item("Cut in the whole song").info == doc::paintRefusal(*s.ctx.doc(), {s.vocals}));
  s.d.press("Escape");
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackFrozen{s.vocals, false}).ok());
  // All that an EQ can: said, not done.
  for (int i = 0; i < 8; ++i) REQUIRE(s.cut({1000.0}, Cut::Song));
  s.settle(0.1);
  REQUIRE(s.open(s.flatAt(33.8 * kBeat, 1000.0)) != nullptr);
  CHECK_FALSE(s.item("Cut in the whole song").enabled);
  CHECK(s.item("Cut in the whole song").info.find("24 dB") != std::string::npos);
  CHECK(s.item("Cut only this moment").enabled);
}

TEST_CASE("cut here: an EQ that is switched off is not cut on: a new one is made, so that it is heard") {
  Cutting s;
  (void)s.bell("Vocals", 3000.0, -3.0);
  const doc::DeviceId off = doc::paintEq(*s.ctx.doc(), s.vocals)->id;
  REQUIRE(s.ctx.store().dispatch(doc::SetDeviceActive{off, false}).ok());
  s.show(4, 12);
  REQUIRE(s.open(s.flatAt(33.8 * kBeat, 1000.0)) != nullptr);
  s.choose("Cut in the whole song");
  const std::vector<doc::PaintEq> eqs = doc::paintEqs(*s.ctx.doc(), s.vocals);
  REQUIRE(eqs.size() == 2);
  for (const doc::PaintEq& e : eqs) {
    const bool cut = std::any_of(e.bands.begin(), e.bands.end(), [](const doc::PaintBand& b) { return b.gain.at(0.0) < -2.0 && std::fabs(std::log2(b.frequency.at(0.0) / 1000.0)) < 0.1; });
    CHECK(cut == (e.id != off));
    CHECK(e.active == (e.id != off));
  }
}

TEST_CASE("cut here: on a track with a delay the stroke lies where its sound is in the lanes") {
  for (const float ms : {250.0f, -250.0f}) {  // half a beat
    CAPTURE(ms);
    Cutting s;
    REQUIRE(s.ctx.store().dispatch(doc::SetTrackDelay{s.vocals, ms}).ok());
    s.port.list[0].late = static_cast<double>(ms) / 1000.0;
    s.show(4, 12);
    REQUIRE(s.open(s.flatAt(33.8 * kBeat, 1000.0)) != nullptr);
    s.choose("Cut only this moment");
    const std::vector<doc::PaintedStroke> strokes = s.strokesOn(s.vocals);
    REQUIRE(strokes.size() == 1);
    const double by = static_cast<double>(ms) / 500.0;
    CHECK(std::fabs(static_cast<double>(strokes[0].from + kCutFade) / kBeat - (33.0 - by)) < 0.06);
    CHECK(std::fabs(static_cast<double>(strokes[0].to - kCutFade) / kBeat - (34.5 - by)) < 0.06);
  }
}

TEST_CASE("cut here: a sound that lasts longer than the bar is cut in the bar that is pointed at") {
  Cutting s;
  s.show(4, 12);
  REQUIRE(s.open(s.flatAt(41.0 * kBeat, 300.0)) != nullptr);
  CHECK(s.item("Cut only this moment").info.find("the bar you point at") != std::string::npos);
  s.choose("Cut only this moment");
  const std::vector<doc::PaintedStroke> strokes = s.strokesOn(s.pad);
  REQUIRE(strokes.size() == 1);
  CHECK(strokes[0].from == static_cast<Ticks>(40.0 * kBeat) - kCutFade);
  CHECK(strokes[0].to == static_cast<Ticks>(44.0 * kBeat) + kCutFade);
}

TEST_CASE("cut here: the picture is darker there and nowhere else") {
  Cutting s;
  s.show(4, 12);
  REQUIRE(s.w->tools().mode() == PlotMode::Find);
  s.d.leave();
  s.d.click(vtest::centre(s.w->find("marks")->rect()));  // (the sound alone: a mark's cloud has a skirt)
  s.d.leave();
  s.settle(0.2);
  const auto light = [&](const Image& img, double beat, double hz) {
    const Vec2 p = s.flatAt(beat * kBeat, hz);
    int most = 0;
    for (int dy = -3; dy <= 3; ++dy) {
      const uint8_t* q = img.pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(p.y + static_cast<float>(dy)));
      most = std::max(most, int{q[0]} + q[1] + q[2]);
    }
    return most;
  };
  auto before = s.d.render();
  REQUIRE(before.ok());
  Menu* menu = s.open(s.flatAt(33.8 * kBeat, 1000.0));
  REQUIRE(menu != nullptr);
  {  // Whose it is, by the colour too, though the heading is nothing to choose: as bright as a colour, not greyed.
    auto open = s.d.render();
    REQUIRE(open.ok());
    const IRect head = menu->itemRect(0);
    int pink = 0;  // (the Vocals' pink)
    for (int y = head.y; y < head.bottom(); ++y)
      for (int x = head.x; x < head.x + 24; ++x)
        if (const uint8_t* q = open->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)); q[0] > 170 && q[0] > q[1] + 60 && q[2] > q[1] + 40) ++pink;
    CHECK(pink > 12);
  }
  s.choose("Cut only this moment");
  s.d.leave();
  s.settle(0.3);
  auto after = s.d.render();
  REQUIRE(after.ok());
  CHECK(light(*after, 33.6, 1000.0) < light(*before, 33.6, 1000.0) - 15);
  CHECK(std::abs(light(*after, 36.5, 1000.0) - light(*before, 36.5, 1000.0)) <= 3);  // the other one that is sung
  CHECK(std::abs(light(*after, 33.6, 300.0) - light(*before, 33.6, 300.0)) <= 3);    // the Pad
}

TEST_CASE("cut here: the card's EQ button has the same menu for the highlighted sound, over its bars, and the way to the tool") {
  Cutting s;
  s.show(4, 12);
  s.d.drag(s.flatAt(32.0 * kBeat, 500.0), s.flatAt(40.0 * kBeat, 2000.0), 6, mod::kShift);
  s.d.advance(0.4);
  HighlightReadout& card = s.w->readout();
  const auto eq = [&](const char* name) {
    for (size_t i = 0; i < card.rows().size(); ++i)
      if (card.rows()[i].name == name) return vtest::centre(card.eqRect(i));
    FAIL("no row " << name);
    return Vec2{};
  };
  const std::vector<uint32_t> drawn = s.w->drawn();
  s.d.click(eq("Vocals"));
  CHECK(s.w->drawn() == drawn);
  CHECK(s.item("Vocals, ").enabled == false);
  CHECK_FALSE(s.has("Show only"));
  s.choose("Cut in this section");
  std::vector<doc::PaintedStroke> strokes = s.strokesOn(s.vocals);
  REQUIRE(strokes.size() == 1);
  CHECK(std::fabs(static_cast<double>(strokes[0].from + kCutFade) - 32.0 * kBeat) < 0.1 * kBeat);
  CHECK(std::fabs(static_cast<double>(strokes[0].to - kCutFade) - 40.0 * kBeat) < 0.1 * kBeat);
  CHECK(strokes[0].parts[0].hz == doctest::Approx(1000.0).epsilon(0.05));  // the middle of 500 … 2000
  CHECK(s.w->drawn() == drawn);
  CHECK_FALSE(card.card().empty());  // the highlight stays
  s.d.click(eq("Vocals"));
  s.choose("Cut in the whole song");
  const doc::PaintBand* line = nullptr;
  const auto now = doc::paintEq(*s.ctx.doc(), s.vocals);
  line = lineThere(now, {1000.0, 2.0}, false);
  REQUIRE(line != nullptr);
  CHECK(widthOfQ(line->q.at(0.0)) == doctest::Approx(2.0).epsilon(0.1));
  s.d.click(eq("Vocals"));
  s.choose("EQ Line on Vocals");
  CHECK(s.w->drawn() == std::vector<uint32_t>{0});
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  CHECK(s.w->target().track == s.vocals);
}

TEST_CASE("cut here: from a highlight in the stereo image: only the whole song, until there is one in the spectrogram: then its stretches too and not what is between them, also while it plays") {
  Turned s(1280, 760);
  s.stereo = true;
  (void)s.track("Vocals", 0xE86CC4, doc::TrackKind::Audio);
  s.port.list.back().paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});
  tone(s.port.store, 0, 0.0, 64.0, 1000.0, -20.0);
  s.show(4, 12);
  s.ctx.setStartMarker(static_cast<Ticks>(34.0 * kBeat));
  s.d.advance(1.0);
  const HighlightReadout& card = s.w->readout();
  const auto menu = [&] {
    REQUIRE(card.rows().size() == 1);
    s.d.click(vtest::centre(card.eqRect(0)));
    auto* m = dynamic_cast<Menu*>(s.layer->top());
    REQUIRE(m != nullptr);
    return m;
  };
  const auto item = [](const Menu& m, const char* label) {
    for (const MenuItem& i : m.items())
      if (i.label == label) return i;
    FAIL("no item " << label);
    return MenuItem{};
  };
  const auto image = [&] {
    const auto at = [&](float pos, float hz) { return Vec2{s.w->stereo().plot().xOf(pos), s.w->stereo().plot().yOf(hz)}; };
    s.d.drag(at(-0.8f, 600.0f), at(0.8f, 1700.0f), 6, mod::kShift);
    s.d.advance(0.3);
    REQUIRE(card.on() == HighlightReadout::On::Stereo);
  };
  image();
  Menu* m = menu();
  CHECK_FALSE(item(*m, "Cut in this section").enabled);
  CHECK(item(*m, "Cut in this section").info.find("highlight the sound in the spectrogram") != std::string::npos);
  CHECK(item(*m, "Cut in the whole song").enabled);
  CHECK(item(*m, "Cut in the whole song").info.find("At every pan position") != std::string::npos);
  s.d.press("Escape");
  // Two stretches of the song: the image shows all from the first to the last, and the card says so; cut are the two.
  s.d.drag(s.flatAt(20.0 * kBeat, 500.0), s.flatAt(24.0 * kBeat, 2000.0), 6, mod::kShift);
  FindSettings brush = s.w->tools().finding();
  brush.region = false;
  s.w->readout().setFind(brush);  // (a stroke is added, a box is a new one)
  s.d.drag(s.flatAt(30.0 * kBeat, 1000.0), s.flatAt(32.0 * kBeat, 1000.0), 6, mod::kShift);
  brush.region = true;
  s.w->readout().setFind(brush);
  s.d.advance(0.3);
  image();
  const std::vector<HighlightShape::Time> times(card.tool(HighlightReadout::On::Song).shape().times().begin(), card.tool(HighlightReadout::On::Song).shape().times().end());
  REQUIRE(times.size() == 2);
  const TimeSigMap& sigs = s.ctx.doc()->timeline->sigMap;
  const HighlightShape::Time all{times[0].x0, times[1].x1};
  CHECK(card.when().starts_with("Bars " + barsOf(sigs, std::span(&all, 1)) + ","));
  for (const bool playing : {false, true}) {
    CAPTURE(playing);
    if (playing) {
      s.ctx.play();
      for (double beat = 40.0; beat < 44.0; beat += 0.04) {  // (two seconds, printed as they pass)
        tone(s.port.store, 0, beat, beat + 0.04, 1000.0, -20.0);
        s.transport.setPlayheadTick(static_cast<Ticks>((beat + 0.04) * kBeat));
        s.d.advance(0.02);
      }
      CHECK(card.when().starts_with("The last second"));
    }
    m = menu();
    CHECK(m->items()[1].label == "Bars " + barsOf(sigs, times));
    CHECK(item(*m, "Cut in this section").enabled);
    if (!playing) s.d.press("Escape");
  }
  for (int32_t i = 0; i < static_cast<int32_t>(m->items().size()); ++i)
    if (m->items()[static_cast<size_t>(i)].label == "Cut in this section") {
      s.d.click(vtest::centre(m->itemRect(i)));
      break;
    }
  s.d.advance(0.1);
  const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), s.port.list[0].track);
  REQUIRE(eq);
  const std::vector<doc::PaintedStroke> made = doc::paintedStrokes(*eq);
  REQUIRE(made.size() == 2);
  for (size_t i = 0; i < 2; ++i) {
    CHECK(std::fabs(static_cast<double>(made[i].from + kCutFade) - times[i].x0) < 2.0);
    CHECK(std::fabs(static_cast<double>(made[i].to - kCutFade) - times[i].x1) < 2.0);
  }
}

// VS.50: whatever the pictures show and however: the card's menu is about its row's track and its own bars.
TEST_CASE("cut here: random steps with the card's menu, in every view, with every sound, a group, the return, a solo, playing: only that track, only there, one step") {
  const auto env = [](const char* n, int d) { const char* v = std::getenv(n); return v != nullptr ? std::atoi(v) : d; };
  const int rounds = env("PQ_CUT_ROUNDS", 2), from = env("PQ_CUT_SEED", 1);
  for (int round = from; round < from + rounds; ++round) {
    CAPTURE(round);
    std::mt19937 rng(static_cast<uint32_t>(round));
    const auto of = [&](size_t n) { return static_cast<size_t>(rng() % n); };
    Turned s(1280, 760);
    s.stereo = round % 2 != 0;
    const auto add = [&](const char* name, uint32_t rgb, doc::TrackKind kind, doc::TrackId parent, double hz, double db) {
      const doc::TrackId t = s.track(name, rgb, kind, parent);
      s.port.list.back().paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});
      for (int k = 0; k < 16; ++k) tone(s.port.store, s.port.list.back().source, 4.0 * k, 4.0 * k + 1.0, hz, db), tone(s.port.store, s.port.list.back().source, 4.0 * k + 1.0, 4.0 * k + 4.0, hz, db - 25.0);
      return t;
    };
    const doc::TrackId drums = add("Drums", 0xEF7B7B, doc::TrackKind::Group, {}, 500.0, -20.0);
    (void)add("Kick", 0xF0A35E, doc::TrackKind::Audio, drums, 500.0, -22.0), (void)add("Snare", 0xE0B32A, doc::TrackKind::Audio, drums, 600.0, -24.0);
    const doc::TrackId bass = add("Bass", 0x4BB416, doc::TrackKind::Audio, {}, 450.0, -18.0);
    (void)add("Pad", 0x8499F0, doc::TrackKind::Audio, {}, 700.0, -21.0), (void)add("Echo", 0x9A8F7A, doc::TrackKind::Return, {}, 650.0, -26.0);
    if (round % 3 == 1) {
      REQUIRE(s.ctx.store().dispatch(doc::SetTrackDelay{bass, 250.0f}).ok());
      s.port.byName("Bass")->late = 0.25;
    }
    for (const auto& [track, first] : {std::pair{s.ctx.doc()->master->id, 20u}, std::pair{drums, 30u}}) {
      VisualizerChain& c = s.port.chains[track.value];
      c.track = track, c.before = first, c.after = first + 1, c.gain = first + 2, c.added = first + 3;
      for (const VisualizerSource& v : s.port.list)
        if (v.parent == (track == drums ? drums : doc::TrackId{})) c.members.push_back(v.source);
      for (const uint32_t n : {c.before, c.after, c.added}) tone(s.port.store, n, 0.0, 64.0, 550.0, -16.0);
      dsp::SourceColumn gain;
      gain.power.fill(std::pow(10.0f, 0.1f * VisualizerChain::kGainDb)), gain.frames = 512.0;
      s.port.store.write(c.gain, 0.0, 64.0 * kBeat, 1, gain), s.port.store.flush(c.gain);
    }
    s.show(4, 8);
    s.ctx.setStartMarker(6 * kBar);
    const HighlightReadout& card = s.w->readout();
    const std::vector<double> beats = {0.5, 16.5, 17.5, 19.4, 20.5, 21.5, 24.5, 27.0, 28.5, 40.5, 63.0}, rows = {120.0, 350.0, 500.0, 700.0, 2000.0};
    // What every track's EQs do, at every one of those places, always and at most.
    const auto measure = [&] {
      std::vector<double> out;
      for (const VisualizerSource& v : s.port.list)
        for (const bool dynamic : {false, true})
          for (const double beat : beats)
            for (const double hz : rows) {
              double db = 0.0;
              for (const doc::PaintEq& e : doc::paintEqs(*s.ctx.doc(), v.track))
                for (const doc::PaintBand& b : e.bands)
                  if (b.dynamic == dynamic) db += doc::bellDb(b.frequency.at(beat * kBeat), b.q.at(beat * kBeat), b.gain.at(beat * kBeat), hz);
              out.push_back(db);
            }
      return out;
    };
    std::vector<HighlightShape::Time> times;
    double lo = 0.0, hi = 0.0;
    const auto around = [&] {
      s.to("flat");
      const double a = 16.0 + 4.0 * static_cast<double>(of(3)), b = a + 2.0 + static_cast<double>(of(3));
      s.d.drag(s.flatAt(a * kBeat, 300.0), s.flatAt(b * kBeat, 1100.0), 6, mod::kShift);
      s.d.leave();
      s.d.advance(0.3);
      const HighlightTool& tool = card.tool(HighlightReadout::On::Song);
      REQUIRE(tool.has());
      times.assign(tool.shape().times().begin(), tool.shape().times().end());
      lo = static_cast<double>(dsp::sourceRowHz(static_cast<float>(tool.shape().bounds().row0))), hi = static_cast<double>(dsp::sourceRowHz(static_cast<float>(tool.shape().bounds().row1)));
    };
    around();
    std::string log;
    int cuts = 0;
    for (int i = 0; i < 40; ++i) {
      const size_t what = of(15);
      log += " " + std::to_string(what);
      CAPTURE(log);
      if (what < 6) {
        if (card.rows().empty() || card.card().empty()) continue;
        const size_t row = of(card.rows().size());
        if (card.rows()[row].source < 0) continue;
        const std::string name = card.rows()[row].name;
        CAPTURE(name);
        const VisualizerSource* v = s.port.byName(name);
        const auto lit = s.w->drawn();
        const IRect eq = card.eqRect(row);
        s.d.click(vtest::centre(eq.empty() ? card.rowRect(row) : eq));
        if (v == nullptr) {  // (what the effects add has no EQ: its row, as anywhere else on it)
          CHECK(name == "Added");
          CHECK(dynamic_cast<Menu*>(s.layer->top()) == nullptr);
          s.d.advance(0.1);
          continue;
        }
        auto* menu = dynamic_cast<Menu*>(s.layer->top());
        REQUIRE(menu != nullptr);
        CHECK(menu->items()[0].label.starts_with(name + ", "));
        CHECK(menu->items()[0].swatch != 0);
        const auto& items = menu->items();
        std::vector<size_t> can;
        for (size_t k = 0; k < items.size(); ++k)
          if (items[k].enabled && items[k].label.starts_with("Cut ")) can.push_back(k);
        CHECK(can.size() >= 1);
        if (can.empty()) {
          s.d.press("Escape");
          continue;
        }
        const size_t k = can[of(can.size())];
        const std::string label = items[k].label;
        CAPTURE(label);
        const bool song = label.find("whole song") != std::string::npos, loud = label.find("loud") != std::string::npos;
        const std::vector<double> before = measure();
        const size_t steps = s.steps();
        const PlotMode mode = s.w->tools().mode();
        s.d.click(vtest::centre(menu->itemRect(static_cast<int32_t>(k))));
        s.d.advance(0.1);
        ++cuts;
        CHECK(s.steps() == steps + 1);
        CHECK(s.ctx.status().starts_with(name + ": "));
        CHECK((s.ctx.status().find("whole song") != std::string::npos) == song);
        CHECK(s.w->drawn() == lit);
        CHECK(s.w->tools().mode() == mode);
        CHECK(card.tool(HighlightReadout::On::Song).has());
        const std::vector<double> after = measure();
        size_t n = 0;
        int wrong = 0, much = 0;
        for (const VisualizerSource& t : s.port.list)
          for (const bool dynamic : {false, true})
            for (const double beat : beats)
              for (const double hz : rows) {
                const double by = after[n] - before[n];
                ++n;
                const double heard = beat * kBeat + 0.5 * kBeat * (t.late / 0.25);  // (120 BPM: a quarter of a second is half a beat)
                bool in = song, edge = false;
                for (const HighlightShape::Time& x : times) {
                  in = in || (heard >= x.x0 && heard <= x.x1);
                  edge = edge || std::fabs(heard - x.x0) < 0.2 * kBeat || std::fabs(heard - x.x1) < 0.2 * kBeat;
                }
                if (edge && !song) continue;
                if (t.track != v->track || dynamic != loud || !in) wrong += std::fabs(by) > 0.01 ? 1 : 0;
                else if (hz > lo * 1.3 && hz < hi / 1.3) much += by < -0.9 ? 1 : 0;
              }
        CHECK(wrong == 0);
        CHECK(much > 0);
        if (of(3) == 0) {
          REQUIRE(s.ctx.undoEdit());
          s.d.advance(0.1);
          CHECK(s.steps() == steps);
          CHECK(measure() == before);
        }
      } else if (what < 8) {
        if (!card.card().empty() && !card.rows().empty())
          if (const IRect r = card.soloRect(of(card.rows().size())); !r.empty()) s.d.click(vtest::centre(r), of(2) == 0 ? mod::kCtrl : mod::kNone);
      } else if (what == 8) {
        if (!card.showsRect().empty()) s.d.click(vtest::centre(card.showsRect()));
      } else if (what == 9) {
        static constexpr const char* kViews[] = {"flat", "turned", "front"};
        s.to(kViews[of(3)]);
      } else if (what == 10) {
        s.w->setSound(VisualizerWindow::Sound::After, of(2) == 0);
      } else if (what == 11) {
        s.w->setSound(VisualizerWindow::Sound::Summed, of(2) == 0);
      } else if (what == 12) {
        around();
      } else if (what == 13) {  // into the group, and out of it
        const Legend& names = s.w->legend();
        size_t k = 0;
        while (k < names.items().size() && names.items()[k].name != "Drums") ++k;
        if (k < names.items().size()) s.d.doubleClick(vtest::centre(names.itemRect(k)));
        else if (Legend& back = s.w->back(); !back.backRect().empty()) s.d.click(vtest::centre(back.backRect()));
      } else {
        s.ctx.togglePlay();
        for (int f = 0; f < 6; ++f) s.transport.setPlayheadTick(static_cast<Ticks>((18.0 + 0.1 * f) * kBeat)), s.d.advance(1.0 / 60.0);
      }
      s.d.advance(0.1);
      if (i % 4 == 0) REQUIRE(s.d.render().ok());
    }
    CHECK(cuts > 3);
  }
}
