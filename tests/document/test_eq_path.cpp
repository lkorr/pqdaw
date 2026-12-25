// VS.42 (pq/document/edit_eq_path.h): filters drawn over time, against the EQ's real response (svf_design at 48 kHz).
//   the line     the cutoff is where it was drawn, from its first moment to its last; before and after it is open; one band, one stroke, one
//                undo step; from the song's beginning; too short a one is none
//   again        another line of the same kind over it replaces that part of it, the rest goes on: one filter of a kind at every moment; with
//                another slope they lie side by side; a filter that somebody made his own stays
//   Band Pass    two bands, one stroke; its middle at 0 dB at every width and slope, its sides 3 dB down
//   shelves      0 dB before and after, all of the strength in between
//   as strokes   moved, its slope and strength changed, taken away, found by its line; all bands go with the last one
//   the eraser   (VS.41) goes over the line of a Low, High or Band Pass and leaves it as it is; a shelf that was drawn it takes as it takes a bell
//   the preview  tryPath() says what paintPath() writes: a hundred random lines, kinds, slopes over each other
//   no room      every band taken: refused, said why, nothing changed
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numbers>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_eq_path.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_eraser.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/dsp/svf_design.h"

using namespace pq::doc;
using pq::kPpq;
using pq::Ticks;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);
constexpr double kAt = 40.0 * kBeat;  // where the lines are
constexpr double kEdge = static_cast<double>(kPathEdge);
constexpr uint32_t kLow = 0, kHigh = 1, kBand = 2, kLowShelf = 5, kHighShelf = 6;

using Way = std::vector<std::pair<double, double>>;  // beats from kAt, Hz

EqPath pathOf(uint32_t type, const Way& way, uint32_t stages = 2, double gainDb = -12.0, double width = 2.0) {
  EqPath out;
  out.type = type, out.stages = stages, out.gainDb = gainDb, out.width = width;
  std::vector<EqPath::Point>& piece = out.pieces.emplace_back();
  constexpr int kSteps = 24;
  for (size_t i = 0; i + 1 < way.size(); ++i)
    for (int k = i == 0 ? 0 : 1; k <= kSteps; ++k) {
      const double s = static_cast<double>(k) / kSteps;
      piece.push_back({kAt + (way[i].first + (way[i + 1].first - way[i].first) * s) * kBeat, way[i].second * std::pow(way[i + 1].second / way[i].second, s)});
    }
  return out;
}

double bandDb(const PaintBand& b, double tick, double hz) {
  pq::dsp::SvfParams p = pq::dsp::svfParamsFromInputs(static_cast<float>(b.frequency.at(tick)), static_cast<float>(b.q.at(tick)), static_cast<float>(std::pow(10.0, b.gain.at(tick) / 20.0)),
                                                      static_cast<float>(b.type), static_cast<float>(b.stages), 0.0f, 48000.0);
  return 20.0 * std::log10(std::max(1e-9, std::abs(pq::dsp::svfResponse(p, 2.0 * std::numbers::pi * hz / 48000.0))));
}
double octaves(double a, double b) { return std::fabs(std::log2(a / b)); }

struct Song {
  DocumentStore store;
  TrackId track;
  Song() { track = step(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  // One undo step, undone and redone exactly, saved and loaded.
  ops::Edit step(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    if (e->empty()) return *e;
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot edited = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *edited);
    const auto text = serializeProject(doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    const auto back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
    return *e;
  }
  ops::Edit draw(const EqPath& path) { return step(ops::paintPath(doc(), store.ids(), track, path)); }
  PaintEq eq() const {
    const std::optional<PaintEq> e = paintEq(doc(), track);
    REQUIRE(e.has_value());
    return *e;
  }
  std::vector<PaintedStroke> strokes() const { return paintedStrokes(eq()); }
  size_t bands() const {
    const std::optional<PaintEq> e = paintEq(doc(), track);
    return e ? e->bands.size() : 0;
  }
  // Those of a kind that take something away at a moment.
  std::vector<PaintBand> working(uint32_t type, double beat) const {
    std::vector<PaintBand> out;
    for (const PaintBand& b : eq().bands)
      if (b.type == type && !bandOpen(type, b.frequency.positionAt(kAt + beat * kBeat))) out.push_back(b);
    return out;
  }
  double cutoff(uint32_t type, double beat) const {
    const std::vector<PaintBand> on = working(type, beat);
    REQUIRE(on.size() == 1);
    return on.front().frequency.at(kAt + beat * kBeat);
  }
  double db(double beat, double hz) const {
    double sum = 0.0;
    for (const PaintBand& b : eq().bands)
      if (!bandTypeOpenAt(b.type) || !bandOpen(b.type, b.frequency.positionAt(kAt + beat * kBeat))) sum += bandDb(b, kAt + beat * kBeat, hz);
    return sum;
  }
};

}  // namespace

TEST_CASE("VS.42 a filter that is drawn: its cutoff is the line, and before and after it is open") {
  for (const uint32_t type : {kLow, kHigh}) {
    CAPTURE(type);
    Song s;
    const Way way{{0.0, 8000.0}, {2.0, 300.0}, {4.0, 2400.0}};
    const ops::Edit e = s.draw(pathOf(type, way));
    CHECK(s.store.history().undoLabel() == (type == kLow ? "Draw Low Pass" : "Draw High Pass"));
    REQUIRE(s.bands() == 1);
    CHECK(e.devices.size() == 2);
    const PaintBand b = s.eq().bands[0];
    CHECK((b.type == type && b.stages == 2 && b.strokes && b.active && !b.dynamic));
    CHECK(b.gain.at(kAt + kBeat) == 0.0);
    double worst = 0.0;
    for (int i = 0; i <= 400; ++i) {
      const double beat = 4.0 * i / 400.0;
      const double hz = beat < 2.0 ? 8000.0 * std::pow(300.0 / 8000.0, beat / 2.0) : 300.0 * std::pow(8.0, (beat - 2.0) / 2.0);
      worst = std::max(worst, octaves(s.cutoff(type, beat), hz));
    }
    CHECK(worst < 1.0 / 30.0);
    // Few points: a hand's line has hundreds.
    REQUIRE(b.frequency.lane);
    CHECK(b.frequency.lane->points.size() < 40);
    // Outside: open, from a short way beside the line on.
    for (const double t : {0.0, kAt - 8.0 * kBeat, kAt - kEdge, kAt + 4.0 * kBeat + kEdge, kAt + 100.0 * kBeat}) CHECK(bandOpen(type, b.frequency.positionAt(t)));
    CHECK_FALSE(bandOpen(type, b.frequency.positionAt(kAt - 0.5 * kEdge)));
    // One stroke, which knows where its line runs.
    REQUIRE(s.strokes().size() == 1);
    const PaintedStroke k = s.strokes()[0];
    CHECK((k.from == static_cast<Ticks>(kAt - kEdge) && k.to == static_cast<Ticks>(kAt + 4.0 * kBeat + kEdge) && !k.endless && k.parts.size() == 1));
    CHECK((k.parts[0].first == static_cast<Ticks>(kAt) && k.parts[0].last == static_cast<Ticks>(kAt + 4.0 * kBeat)));
    CHECK(strokeType(s.eq(), k) == type);
    // What it takes away: 24 dB per octave beyond the line.
    CHECK(s.db(2.0, 300.0) == doctest::Approx(-3.0).epsilon(0.03));
    CHECK(s.db(2.0, type == kLow ? 1200.0 : 75.0) < -44.0);
    CHECK(std::fabs(s.db(2.0, type == kLow ? 60.0 : 1500.0)) < 0.1);
    CHECK(s.db(-1.0, 1000.0) == 0.0);
  }
}

TEST_CASE("VS.42 from the song's very beginning; a click and a tiny one are none") {
  Song s;
  EqPath p;
  p.type = kLow, p.stages = 1;
  p.pieces = {{{0.0, 500.0}, {2.0 * kBeat, 500.0}}};
  s.draw(p);
  REQUIRE(s.bands() == 1);
  CHECK(s.eq().bands[0].frequency.at(0.0) == doctest::Approx(500.0).epsilon(0.001));
  CHECK(bandOpen(kLow, s.eq().bands[0].frequency.positionAt(3.0 * kBeat)));
  REQUIRE(s.strokes().size() == 1);
  CHECK(s.strokes()[0].from == 0);
  CHECK((s.strokes()[0].parts[0].first == 0 && s.strokes()[0].parts[0].last == 2 * kPpq));
  const Snapshot was = s.store.current();
  for (const Way& w : {Way{{5.0, 300.0}, {5.0 + 1.0 / 32.0, 900.0}}, Way{{5.0, 300.0}, {5.0, 300.0}}}) CHECK(s.draw(pathOf(kLow, w)).empty());
  CHECK(tryPath(paintEq(s.doc(), s.track), pathOf(kLow, {{5.0, 300.0}, {5.0, 300.0}})).eq == std::nullopt);
  CHECK(*s.store.current() == *was);
}

TEST_CASE("VS.42 drawn over the same time again: that part moves, the rest goes on, and there is one filter of a kind") {
  Song s;
  s.draw(pathOf(kLow, {{0.0, 4000.0}, {8.0, 4000.0}}));
  s.draw(pathOf(kLow, {{2.0, 500.0}, {4.0, 500.0}}));
  CHECK(s.bands() == 1);
  REQUIRE(s.strokes().size() == 1);
  for (const auto& [beat, hz] : Way{{0.0, 4000.0}, {1.9, 4000.0}, {2.0, 500.0}, {3.0, 500.0}, {4.0, 500.0}, {4.1, 4000.0}, {8.0, 4000.0}}) {
    CAPTURE(beat);
    CHECK(octaves(s.cutoff(kLow, beat), hz) < 0.02);
  }
  // Over its end and on: one longer stroke. Beside it: another one, in the same band.
  s.draw(pathOf(kLow, {{7.0, 1000.0}, {10.0, 1000.0}}));
  CHECK((s.bands() == 1 && s.strokes().size() == 1));
  s.draw(pathOf(kLow, {{12.0, 1000.0}, {14.0, 2000.0}}));
  CHECK((s.bands() == 1 && s.strokes().size() == 2));
  CHECK(s.working(kLow, 11.0).empty());
  // The other kind has a band of its own.
  s.draw(pathOf(kHigh, {{0.0, 60.0}, {8.0, 200.0}}));
  CHECK((s.bands() == 2 && s.strokes().size() == 3));
  CHECK(s.cutoff(kLow, 3.0) == doctest::Approx(500.0).epsilon(0.01));
}

TEST_CASE("VS.42 drawn again with another slope: beside each other, never two at a moment") {
  Song s;
  s.draw(pathOf(kHigh, {{0.0, 200.0}, {8.0, 200.0}}, 1));
  s.draw(pathOf(kHigh, {{2.0, 800.0}, {4.0, 800.0}}, 4));
  CHECK(s.bands() == 2);
  CHECK(s.strokes().size() == 3);
  for (double beat = 0.0; beat <= 8.0; beat += 0.25) {
    CAPTURE(beat);
    const std::vector<PaintBand> on = s.working(kHigh, beat);
    REQUIRE(on.size() == 1);
    CHECK(on[0].stages == (beat >= 2.0 && beat <= 4.0 ? 4u : 1u));
  }
  // All of what is left of the first: its band goes too.
  s.draw(pathOf(kHigh, {{-1.0, 300.0}, {9.0, 300.0}}, 4));
  CHECK((s.bands() == 1 && s.strokes().size() == 1));
  CHECK(s.eq().bands[0].stages == 4);
}

TEST_CASE("VS.42 the user's own filters are not touched") {
  Song s;
  ops::PaintBandEdit own;
  own.type = kLow, own.hz = 9000.0;
  s.step(ops::paintBands(s.doc(), s.store.ids(), s.track, std::span(&own, 1), "Own"));
  const PaintBand was = s.eq().bands[0];
  s.draw(pathOf(kLow, {{0.0, 4000.0}, {4.0, 300.0}}));
  REQUIRE(s.bands() == 2);
  CHECK(s.eq().bands[0] == was);
  // One that was drawn and then made something else of on the panel, too.
  s.step(ops::setBandType(s.doc(), s.eq().bands[1].id, kBand));
  const PaintBand theirs = s.eq().bands[1];
  s.draw(pathOf(kLow, {{1.0, 700.0}, {2.0, 700.0}}));
  REQUIRE(s.bands() == 3);
  CHECK(s.eq().bands[1] == theirs);
}

TEST_CASE("VS.42 a line as long as a clip goes along with it whole, its way in and out too; so does one inside it, and one beside it stays") {
  for (const uint32_t type : {kLow, kHigh, kBand, kLowShelf}) {
    CAPTURE(type);
    Song s;
    s.track = s.step(ops::createTrack(s.doc(), s.store.ids(), TrackKind::Midi, {}, "M")).tracks.at(0);
    const auto at = static_cast<Ticks>(kAt);
    const ClipRef clip = s.step(ops::insertEmptyClip(s.doc(), s.store.ids(), s.track, at, at + 4 * kPpq)).clips.at(0);
    s.draw(pathOf(type, {{0.0, 400.0}, {4.0, 1600.0}}));
    s.draw(pathOf(type, {{-8.0, 300.0}, {-6.0, 300.0}}));
    REQUIRE(s.strokes().size() == 2);
    const PaintEq was = s.eq();
    s.step(ops::moveClipsBy(s.doc(), s.store.ids(), std::span(&clip, 1), 16 * kPpq, {.copy = false, .moveAutomation = true}));
    const PaintEq now = s.eq();
    REQUIRE(now.bands.size() == was.bands.size());
    CHECK(s.strokes().size() == 2);
    const double e = 0.5 * kEdge / kBeat;
    for (size_t i = 0; i < now.bands.size(); ++i)
      for (const double beat : {-e, 0.0, 1.0, 3.9, 4.0, 4.0 + e})
        for (const double hz : {200.0, 1000.0, 4000.0}) {
          CAPTURE(beat);
          CHECK(bandDb(now.bands[i], kAt + (16.0 + beat) * kBeat, hz) == doctest::Approx(bandDb(was.bands[i], kAt + beat * kBeat, hz)).epsilon(0.01).scale(1.0));
        }
    for (const PaintedStroke& x : s.strokes()) CHECK((x.from < static_cast<Ticks>(kAt - 5.0 * kBeat) || x.from > static_cast<Ticks>(kAt + 15.0 * kBeat)));  // (nothing left behind)
  }
}

TEST_CASE("VS.42 a line without a way in and out runs from the stroke's one end to the other: a copied clip's, and what a clip leaves behind") {
  const auto at = static_cast<Ticks>(kAt);
  for (const uint32_t type : {kLow, kHigh, kBand})
    for (const bool bends : {false, true}) {
      CAPTURE(type);
      CAPTURE(bends);
      const auto song = [&](Song& s, double from, double to) {
        s.track = s.step(ops::createTrack(s.doc(), s.store.ids(), TrackKind::Midi, {}, "M")).tracks.at(0);
        const ClipRef clip = s.step(ops::insertEmptyClip(s.doc(), s.store.ids(), s.track, at, at + 4 * kPpq)).clips.at(0);
        s.draw(pathOf(type, bends ? Way{{from, 400.0}, {0.5 * (from + to), 1600.0}, {to, 500.0}} : Way{{from, 700.0}, {to, 700.0}}));
        return clip;
      };
      const auto runs = [&](const Song& s, double from, double to) {  // strokes whose line has just these ends (beats from kAt)
        size_t n = 0;
        for (const PaintedStroke& k : s.strokes())
          n += std::all_of(k.parts.begin(), k.parts.end(), [&](const PaintedStroke::Part& p) { return p.first == at + static_cast<Ticks>(from * kBeat) && p.last == at + static_cast<Ticks>(to * kBeat); }) ? 1 : 0;
        return n;
      };
      {
        Song s;  // the line is as long as the clip, which is copied
        const ClipRef clip = song(s, 0.0, 4.0);
        s.step(ops::moveClipsBy(s.doc(), s.store.ids(), std::span(&clip, 1), 16 * kPpq, {.copy = true, .moveAutomation = true}));
        CHECK(s.strokes().size() == 2);
        CHECK((runs(s, 0.0, 4.0) == 1 && runs(s, 16.0, 20.0) == 1));
      }
      {
        Song s;  // it goes on beyond the clip on both sides, and the clip leaves with its piece
        const ClipRef clip = song(s, -4.0, 8.0);
        s.step(ops::moveClipsBy(s.doc(), s.store.ids(), std::span(&clip, 1), 16 * kPpq, {.copy = false, .moveAutomation = true}));
        CHECK(s.strokes().size() == 3);
        CHECK((runs(s, -4.0, 0.0) == 1 && runs(s, 4.0, 8.0) == 1 && runs(s, 16.0, 20.0) == 1));
      }
    }
}

TEST_CASE("VS.42 a line keeps its end where the next one jumps in on the last tick of its way out") {
  const auto at = static_cast<Ticks>(kAt);
  for (const uint32_t type : {kLow, kHigh, kBand}) {
    CAPTURE(type);
    Song s;
    s.track = s.step(ops::createTrack(s.doc(), s.store.ids(), TrackKind::Midi, {}, "M")).tracks.at(0);
    const ClipRef clip = s.step(ops::insertEmptyClip(s.doc(), s.store.ids(), s.track, at, at + 4 * kPpq)).clips.at(0);
    s.draw(pathOf(type, {{0.0, 400.0}, {2.0, 1600.0}, {4.0, 500.0}}));  // (as long as the clip: its copy begins with a jump)
    s.draw(pathOf(type, {{8.0, 900.0}, {12.0, 900.0}}));
    const Ticks end = s.strokes().at(1).to, last = at + 12 * kPpq;
    REQUIRE(end > last);
    s.step(ops::moveClipsBy(s.doc(), s.store.ids(), std::span(&clip, 1), end - at, {.copy = true, .moveAutomation = true}));
    const std::vector<PaintedStroke> all = s.strokes();
    REQUIRE(all.size() == 3);
    CHECK(all[1].to == end);
    for (const PaintedStroke::Part& p : all[1].parts) CHECK(p.last == last);
    CHECK(all[2].from == end);
    for (const PaintedStroke::Part& p : all[2].parts) CHECK((p.first == end && p.last == end + 4 * kPpq));
  }
}

TEST_CASE("VS.42 the eraser goes over a drawn filter's line and leaves it; a drawn shelf it takes as it takes a bell") {
  const auto rub = [](Song& s, double hz, double from, double to) {  // (so wide that it is over all of a shelf's side)
    BrushMask m(eraserBrush(0.25 * kBeat, 9.0, 0.2, 1.0));
    for (int k = 0; k <= 48; ++k) m.moveTo(kAt + (from + (to - from) * k / 48.0) * kBeat, hz);
    EraseJob job(s.store.current(), paintEq(s.doc(), s.track), m, 1.0);
    REQUIRE(job.step(std::numeric_limits<double>::infinity()));
    const StrokesErased what = job.take();
    s.step(ops::eraseStrokes(s.doc(), s.store.ids(), s.track, what));
    return !what.empty();
  };
  for (const uint32_t type : {kLow, kHigh, kBand}) {
    CAPTURE(type);
    Song s;
    s.draw(pathOf(type, {{0.0, 700.0}, {4.0, 700.0}}));
    const Snapshot drawn = s.store.current();
    CHECK_FALSE(rub(s, 700.0, -1.0, 5.0));
    CHECK(*s.store.current() == *drawn);
    s.step(ops::deleteStroke(s.doc(), s.store.ids(), s.track, s.strokes().at(0)));  // (what a click of it does)
    CHECK(s.bands() == 0);
  }
  for (const uint32_t type : {kLowShelf, kHighShelf}) {
    CAPTURE(type);
    const double side = type == kLowShelf ? 60.0 : 9000.0;
    Song s;
    s.draw(pathOf(type, {{0.0, 700.0}, {8.0, 700.0}}));
    const auto gain = [&](double beat) { return s.eq().bands.at(0).gain.at(kAt + beat * kBeat); };
    REQUIRE(gain(2.0) == doctest::Approx(-12.0).epsilon(0.01));
    CHECK(rub(s, side, -1.0, 4.0));
    CHECK(std::fabs(gain(2.0)) < 0.5);
    CHECK(gain(6.0) == doctest::Approx(-12.0).epsilon(0.01));
    CHECK(rub(s, side, 3.0, 9.0));
    CHECK(s.bands() == 0);
  }
}

TEST_CASE("VS.42 a Band Pass: two bands that are one stroke, its middle at 0 dB") {
  for (const uint32_t stages : {1u, 2u, 4u, 8u})
    for (const double width : {0.5, 1.0, 2.0, 4.0}) {
      CAPTURE(stages);
      CAPTURE(width);
      Song s;
      s.draw(pathOf(kBand, {{0.0, 500.0}, {4.0, 2000.0}}, stages, 0.0, width));
      CHECK(s.bands() == 2);
      REQUIRE(s.strokes().size() == 1);
      CHECK(s.strokes()[0].parts.size() == 2);
      CHECK(strokeType(s.eq(), s.strokes()[0]) == kBand);
      CHECK(octaves(s.cutoff(kLow, 2.0), s.cutoff(kHigh, 2.0)) == doctest::Approx(width).epsilon(0.02));
      CHECK(octaves(std::sqrt(s.cutoff(kLow, 2.0) * s.cutoff(kHigh, 2.0)), 1000.0) < 0.03);
      // (0.5 octaves at the steepest: as near as the EQ's Q goes.)
      if (width >= 1.0 || stages <= 2) CHECK(std::fabs(s.db(2.0, 1000.0)) < 0.35);
      // (One stage has a higher Q the narrower it is, for the middle to stay at 0 dB (bandQ): at 2 octaves its sides are 0.6 dB up.)
      if (width >= 2.0) CHECK(std::fabs(s.db(2.0, 1000.0 * std::exp2(0.5 * width)) + 3.0) < (stages == 1 ? 0.7 : 0.3));
      CHECK(s.db(2.0, 1000.0 * std::exp2(0.5 * width + 2.0)) < -20.0 * stages);
      CHECK(s.db(2.0, 1000.0 * std::exp2(-0.5 * width - 2.0)) < -20.0 * stages);
    }
}

TEST_CASE("VS.42 a Band Pass that is there is read back, and drawn over itself with another width and slope it is that one") {
  Song s;
  s.draw(pathOf(kBand, {{0.0, 500.0}, {2.0, 2000.0}, {4.0, 1000.0}}, 2, 0.0, 2.0));
  const PaintedStroke was = s.strokes().at(0);
  std::optional<EqPath> p = bandPassOf(s.eq(), was);
  REQUIRE(p.has_value());
  CHECK((p->type == kBand && p->stages == 2));
  CHECK(p->width == doctest::Approx(2.0).epsilon(0.02));
  p->width = 1.0, p->stages = 4;
  s.draw(*p);
  REQUIRE((s.bands() == 2 && s.strokes().size() == 1));
  CHECK((s.strokes()[0].from == was.from && s.strokes()[0].to == was.to));
  CHECK(octaves(s.cutoff(kLow, 2.0), s.cutoff(kHigh, 2.0)) == doctest::Approx(1.0).epsilon(0.03));
  CHECK(octaves(std::sqrt(s.cutoff(kLow, 1.0) * s.cutoff(kHigh, 1.0)), 1000.0) < 0.04);
  for (const PaintBand& b : s.eq().bands) CHECK(b.stages == 4);
  s.draw(pathOf(kLow, {{10.0, 500.0}, {12.0, 500.0}}));
  CHECK_FALSE(bandPassOf(s.eq(), s.strokes().back()).has_value());
}

TEST_CASE("VS.42 a shelf: 0 dB before and after, its strength along the line") {
  Song s;
  s.draw(pathOf(kHighShelf, {{0.0, 6000.0}, {4.0, 1500.0}}, 1, -9.0));
  REQUIRE(s.bands() == 1);
  const PaintBand b = s.eq().bands[0];
  CHECK((b.type == kHighShelf && b.strokes));
  for (const double t : {0.0, kAt - kEdge, kAt + 4.0 * kBeat + kEdge, kAt + 90.0 * kBeat}) CHECK(b.gain.at(t) == 0.0);
  for (const double beat : {0.0, 1.0, 2.0, 4.0}) {
    CAPTURE(beat);
    CHECK(b.gain.at(kAt + beat * kBeat) == doctest::Approx(-9.0).epsilon(0.001));
    CHECK(octaves(b.frequency.at(kAt + beat * kBeat), 6000.0 * std::pow(0.25, beat / 4.0)) < 0.03);
  }
  // Its corner stands while it comes in and goes out.
  CHECK(octaves(b.frequency.at(kAt - kEdge), 6000.0) < 0.03);
  CHECK(octaves(b.frequency.at(kAt + 4.0 * kBeat + kEdge), 1500.0) < 0.03);
  REQUIRE(s.strokes().size() == 1);
  CHECK(s.strokes()[0].db() == doctest::Approx(-9.0).epsilon(0.001));
  // Its strength, as any stroke's; and drawn over again with another one.
  s.step(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, s.strokes()[0], 6.0));
  CHECK(s.eq().bands[0].gain.at(kAt + 2.0 * kBeat) == doctest::Approx(6.0).epsilon(0.001));
  s.draw(pathOf(kHighShelf, {{1.0, 3000.0}, {2.0, 3000.0}}, 1, -3.0));
  CHECK((s.bands() == 1 && s.strokes().size() >= 1));
  CHECK(s.eq().bands[0].gain.at(kAt + 1.5 * kBeat) == doctest::Approx(-3.0).epsilon(0.001));
  CHECK(s.eq().bands[0].gain.at(kAt + 3.0 * kBeat) == doctest::Approx(6.0).epsilon(0.001));
}

TEST_CASE("VS.42 as every stroke: moved, another slope, found by its line, taken away") {
  for (const uint32_t type : {kLow, kHigh, kBand}) {
    CAPTURE(type);
    Song s;
    s.draw(pathOf(type, {{0.0, 1000.0}, {4.0, 2000.0}}));
    const PaintedStroke k = s.strokes().at(0);
    const size_t bands = s.bands();
    // On its line, not where nothing of it is.
    const PaintEq eq = s.eq();
    const std::vector<PaintedStroke> all = s.strokes();
    const double line = pathSides(pathOf(type, {{0.0, 1.0}, {1.0, 1.0}}), 1000.0 * std::sqrt(2.0)).hz[0];
    CHECK(strokeAt(eq, all, kAt + 2.0 * kBeat, line) == &all[0]);
    CHECK(strokeAt(eq, all, kAt + 6.0 * kBeat, line) == nullptr);
    if (type == kBand) {
      // Also where it was drawn, in the middle of what it lets through, but not anywhere in there.
      const double middle = 1000.0 * std::sqrt(2.0);
      CHECK(strokeAt(eq, all, kAt + 2.0 * kBeat, middle) == &all[0]);
      CHECK(strokeAt(eq, all, kAt + 2.0 * kBeat, middle * std::exp2(0.1)) == &all[0]);
      CHECK(strokeAt(eq, all, kAt + 2.0 * kBeat, middle * std::exp2(0.5)) == nullptr);
      CHECK(strokeAt(eq, all, kAt + 6.0 * kBeat, middle) == nullptr);
    }
    // No strength of its own.
    CHECK_FALSE(ops::setStrokeDb(s.doc(), s.store.ids(), s.track, k, -6.0).ok());
    CHECK_FALSE(ops::setStrokeThreshold(s.doc(), s.store.ids(), s.track, k, std::vector<double>(k.parts.size(), -30.0)).ok());
    // Four beats later, an octave up.
    s.step(ops::moveStroke(s.doc(), s.store.ids(), s.track, k, static_cast<Ticks>(4.0 * kBeat), 1.0));
    REQUIRE(s.strokes().size() == 1);
    CHECK(s.bands() == bands);
    CHECK(s.strokes()[0].from == k.from + static_cast<Ticks>(4.0 * kBeat));
    CHECK(strokeType(s.eq(), s.strokes()[0]) == type);
    for (const uint32_t side : {kLow, kHigh}) {
      if (type != kBand && type != side) continue;
      CHECK(s.working(side, 2.0).empty());
      const double middle = pathSides(pathOf(type, {{0.0, 1.0}, {1.0, 1.0}}), 1000.0 * std::sqrt(2.0) * 2.0).hz[type == kBand && side == kLow ? 1 : 0];
      CHECK(octaves(s.cutoff(side, 6.0), middle) < 0.03);
    }
    s.step(ops::setStrokeStages(s.doc(), s.store.ids(), s.track, s.strokes()[0], 4));
    REQUIRE(s.strokes().size() == 1);
    CHECK(s.bands() == bands);
    for (const PaintBand& b : s.eq().bands) CHECK(b.stages == 4);
    s.step(ops::deleteStroke(s.doc(), s.store.ids(), s.track, s.strokes()[0]));
    CHECK((s.bands() == 0 && s.strokes().empty()));
  }
}

TEST_CASE("VS.42 another slope for one of two strokes in a band: the other one keeps its own") {
  Song s;
  s.draw(pathOf(kLow, {{0.0, 1000.0}, {2.0, 1000.0}}, 1));
  s.draw(pathOf(kLow, {{4.0, 3000.0}, {6.0, 3000.0}}, 1));
  REQUIRE((s.bands() == 1 && s.strokes().size() == 2));
  const auto first = s.strokes()[0].from < s.strokes()[1].from ? s.strokes()[0] : s.strokes()[1];
  s.step(ops::setStrokeStages(s.doc(), s.store.ids(), s.track, first, 4));
  CHECK((s.bands() == 2 && s.strokes().size() == 2));
  CHECK((s.working(kLow, 1.0).size() == 1 && s.working(kLow, 1.0)[0].stages == 4 && s.cutoff(kLow, 1.0) == doctest::Approx(1000.0).epsilon(0.01)));
  CHECK((s.working(kLow, 5.0).size() == 1 && s.working(kLow, 5.0)[0].stages == 1 && s.cutoff(kLow, 5.0) == doctest::Approx(3000.0).epsilon(0.01)));
}

TEST_CASE("VS.42 what is shown while it is drawn is what is written then: lines of every kind over each other") {
  std::mt19937 rng(42);
  const auto in = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
  Song s;
  double worst = 0.0;
  for (int n = 0; n < 100; ++n) {
    CAPTURE(n);
    constexpr uint32_t kKinds[] = {kLow, kHigh, kBand, kLowShelf, kHighShelf};
    const uint32_t type = kKinds[std::uniform_int_distribution<int>(0, 4)(rng)];
    Way way{{in(-8.0, 24.0), in(30.0, 15000.0)}};
    for (int k = 0, more = std::uniform_int_distribution<int>(1, 4)(rng); k < more; ++k) way.push_back({way.back().first + in(0.1, 4.0), in(30.0, 15000.0)});
    EqPath path = pathOf(type, way, 1u << std::uniform_int_distribution<int>(0, 2)(rng), in(-18.0, 12.0), in(0.5, 3.0));
    if (n % 3 == 0) {
      const EqPath more = pathOf(type, {{way.back().first + in(0.05, 2.0), 700.0}, {way.back().first + 4.0, 900.0}});
      path.pieces.push_back(more.pieces[0]);
    }
    const PathTry t = tryPath(paintEq(s.doc(), s.track), path);
    const ops::EditResult r = ops::paintPath(s.doc(), s.store.ids(), s.track, path);
    REQUIRE(r.ok() == t.why.empty());
    if (!r.ok()) {
      CHECK(r.error().message == t.why);
      continue;
    }
    REQUIRE(t.eq.has_value());
    s.step(r);
    // (Bands that hold nothing any more are gone in the document, and do nothing in the preview.)
    const PaintEq is = s.eq();
    const auto sum = [](const PaintEq& e, double tick, double hz) {
      double db = 0.0;
      for (const PaintBand& b : e.bands)
        if (!bandTypeOpenAt(b.type) || !bandOpen(b.type, b.frequency.positionAt(tick))) db += bandDb(b, tick, hz);
      return db;
    };
    for (int k = 0; k < 40; ++k) {
      const double tick = kAt + in(-10.0, 44.0) * kBeat;
      for (const double hz : {60.0, 400.0, 2500.0, 11000.0}) worst = std::max(worst, std::fabs(std::max(sum(*t.eq, tick, hz), -90.0) - std::max(sum(is, tick, hz), -90.0)));
    }
    // One of a kind at a moment, but for the short ways from one to the other.
    const double apart = kEdge / kBeat + 1e-4;
    for (int k = 0; k < 10; ++k) {
      const double beat = in(-8.0, 40.0);
      for (const uint32_t side : {kLow, kHigh})
        if (s.working(side, beat).size() > 1) CHECK((s.working(side, beat - apart).size() <= 1 || s.working(side, beat + apart).size() <= 1));
    }
  }
  MESSAGE("bands: " << s.bands() << ", strokes: " << s.strokes().size() << ", preview against document at most " << worst << " dB");
  CHECK(worst < 0.01);
}

TEST_CASE("VS.42 all bands are taken: refused, and it says so") {
  Song s;
  for (int i = 0; i < static_cast<int>(kMaxBandsPerChain); ++i) {
    ops::PaintBandEdit own;
    own.hz = 100.0 + 100.0 * i, own.gainDb = -1.0;
    s.step(ops::paintBands(s.doc(), s.store.ids(), s.track, std::span(&own, 1), "Own"));
  }
  const EqPath path = pathOf(kBand, {{0.0, 500.0}, {2.0, 500.0}});
  const ops::EditResult r = ops::paintPath(s.doc(), s.store.ids(), s.track, path);
  REQUIRE_FALSE(r.ok());
  CHECK(r.error().message.find(std::to_string(kMaxBandsPerChain) + " bands") != std::string::npos);
  const PathTry t = tryPath(paintEq(s.doc(), s.track), path);
  CHECK_FALSE(t.eq.has_value());
  CHECK(t.why == r.error().message);
}

TEST_CASE("VS.42 a line drawn a piece at a time: the same bands in every preview") {
  Song s;
  s.draw(pathOf(kLow, {{0.0, 4000.0}, {8.0, 4000.0}}));
  EqPath path = pathOf(kBand, {{2.0, 500.0}, {6.0, 1500.0}});
  const std::vector<EqPath::Point> whole = path.pieces[0];
  std::vector<DeviceId> ids;
  for (size_t n = 4; n <= whole.size(); n += 5) {
    path.pieces[0].assign(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(n));
    const PathTry t = tryPath(paintEq(s.doc(), s.track), path);
    REQUIRE(t.eq.has_value());
    std::vector<DeviceId> now;
    for (const PaintBand& b : t.eq->bands) now.push_back(b.id);
    if (!ids.empty()) CHECK(now == ids);
    ids = now;
  }
}
