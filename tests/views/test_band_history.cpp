// VS.11 (src/views/src/visualizer/band_history.h): what the dynamic bands of the EQ that is painted on did, by the place in the song
// where it is heard. A band's tap is written by hand as the engine writes it: the engine's beat, and at each frame the share for
// the sound that is there, which is `late` frames older than the beat.
//   place      for a latency, none and a Track Delay ahead of time: every column of a loop holds what the band did to the sound
//              of that column, over the loop's end too; before anything was played, and past the loop, nothing is known
//   rest       a band that had nothing to do for so long that its feed rests: what it does next is where that is heard
//   tempo      a tempo that changes in between moves nothing
//   standing   a transport that stands still keeps nothing; what is heard then is now()
//   again      a second pass replaces the first; the gain is the one the band had while it played
//   watching   the tap is read only while a dynamic band is followed
//   delayed    behind a Track Delay (VS.15) all of it is by the place in the lanes: the Gain that was at work, what an edit changed,
//              and where it stays when the delay is another one
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../../src/views/src/visualizer/band_history.h"
#include "pq/core/tap_ring.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/dsp/band_dynamics.h"
#include "pq/views/fake_transport.h"

using namespace pq;
using namespace pq::views;
using namespace pq::views::visualizer;

namespace {

constexpr double kC = static_cast<double>(dsp::PrintStore::kColumnTicks), kTicks = static_cast<double>(kPpq);
constexpr uint32_t kSource = 3;

struct Played {
  FakeTransport port;
  ViewContext ctx{port};
  std::shared_ptr<TapRing> ring = std::make_shared<TapRing>(4, 65536, 4096);
  doc::TrackId track;
  doc::DeviceId band, eq;
  BandHistory h{ctx};
  int64_t frame = 0;                                              // the engine's
  double loop = 1e9;                                              // beats
  std::vector<double> beats;                                      // the engine's, per frame, from `start` on
  std::function<double(double)> perSecond = [](double) { return 2.0; };  // beats, at a second
  std::function<double(double)> share = [](double beat) { return 0.15 + 0.2 * beat; };

  Played() {
    ctx.setAnalysisSource([](doc::DeviceId) -> std::shared_ptr<TapRing> { return nullptr; }, 48000.0);
    ctx.setSignalTapSource([this](doc::DeviceId, std::string_view path) -> std::shared_ptr<TapRing> {
      return path == doc::tapPath(doc::ElementTap::Signal, doc::kBandShareOutput) ? ring : nullptr;
    });
    doc::DocumentStore& st = ctx.store();
    const auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Pad");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    track = t->tracks.at(0);
    doc::ops::PaintBandEdit e;
    e.hz = 1000.0, e.q = 1.0, e.gainDb = -12.0, e.dynamic = true;
    band = edit(e);
    eq = doc::paintEqOf(*st.current(), doc::PaintTarget{track});
  }
  doc::DeviceId edit(const doc::ops::PaintBandEdit& e) {
    doc::DocumentStore& st = ctx.store();
    const auto r = doc::ops::paintBands(*st.current(), st.ids(), doc::PaintTarget{track}, std::span(&e, 1), "EQ");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    REQUIRE(st.dispatch(r->command).ok());
    return r->devices.size() > 1 ? r->devices[1] : doc::DeviceId{};
  }
  void follow(const LaneTime& time = {}) {
    const std::optional<doc::PaintEq> e = doc::paintEq(*ctx.doc(), doc::PaintTarget{track});
    REQUIRE(e.has_value());
    for (const doc::PaintBand& b : e->bands)
      if (b.id == band) share_ = b.share;
    h.follow(kSource, &*e, time);
    REQUIRE(h.following());
    (void)h.poll();
  }
  // The engine for `n` frames, a tap that is `late`, the poll after every `each` frames.
  void run(int64_t n, int64_t late, bool playing = true, uint32_t each = 1600) {
    ring->setLatency(static_cast<float>(late));
    const auto beatOf = [&](int64_t f) { return beats[static_cast<size_t>(std::clamp<int64_t>(f, 0, static_cast<int64_t>(beats.size()) - 1))]; };
    double at = beats.empty() ? 0.0 : beats.back() + (playing ? perSecond(static_cast<double>(frame) / 48000.0) / 48000.0 : 0.0);
    for (int64_t f = frame; f < frame + n + 48000; ++f) {  // (a second ahead: what a negative latency looks into)
      if (at >= loop) at -= loop;
      if (static_cast<size_t>(f) >= beats.size()) beats.push_back(at);
      if (playing) at += perSecond(static_cast<double>(f) / 48000.0) / 48000.0;
    }
    std::vector<float> beat(each), none(each, 0.0f), s(each);
    for (const int64_t end = frame + n; frame < end;) {
      for (uint32_t i = 0; i < each; ++i) {
        beat[i] = static_cast<float>(beatOf(frame + i));
        s[i] = frame + i - late < 0 ? 0.0f : static_cast<float>(share(beatOf(frame + i - late)));
      }
      const float* ch[4] = {beat.data(), none.data(), s.data(), s.data()};
      ring->write(ch, 4, each);
      frame += each;
      devices::SpectrumFeed* f = ctx.analysisFeed(share_, doc::tapPath(doc::ElementTap::Signal, doc::kBandShareOutput));
      REQUIRE(f != nullptr);
      bool settled = false;
      const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (ring->wanted() && f->scopeEnd(settled) < static_cast<uint64_t>(frame) && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      if (ring->wanted()) REQUIRE(f->scopeEnd(settled) >= static_cast<uint64_t>(frame));  // (all of it, also while the feed rests)
      (void)h.poll();
    }
    beats.resize(static_cast<size_t>(frame));
  }
  doc::DeviceId share_;
  // What is kept at a beat; NaN: nothing.
  float at(double beat, uint32_t source = kSource, bool heard = false) const {
    std::array<BandMove, 8> out;
    const size_t n = heard ? h.heard(source, beat * kTicks, out) : h.at(source, beat * kTicks, out);
    REQUIRE(n <= 1);
    if (n == 0) return std::nanf("");
    CHECK(out[0].band == band);
    return out[0].db;
  }
  // The farthest from what the band did to the sound at each column in [from, to) beats; an unknown one: 100.
  double worst(double from, double to, double gain = -12.0) const {
    double out = 0.0;
    for (auto c = static_cast<int64_t>(std::ceil(from * kTicks / kC)); (static_cast<double>(c) + 1.0) * kC <= to * kTicks; ++c) {
      const double beat = (static_cast<double>(c) + 0.5) * kC / kTicks;
      const float is = at(beat);
      out = std::max(out, std::isnan(is) ? 100.0 : std::fabs(static_cast<double>(is) - dsp::bandDynamicsGainDb(share(beat), gain)));
    }
    return out;
  }
};

}  // namespace

TEST_CASE("VS.11 band history: a column holds what the band did to its own sound, whatever the latency before the tap, over a loop's end too") {
  for (const int64_t late : {int64_t{0}, int64_t{3000}, int64_t{37}, int64_t{-2000}}) {
    CAPTURE(late);
    Played x;
    x.loop = 4.0;
    x.follow();
    CHECK(std::isnan(x.at(1.0)));
    x.run(48000, late);  // two beats
    CHECK(x.worst(late < 0 ? 0.1 : 0.05, 1.8) < 0.16);  // (ahead of time: what sounded before the first frame was never seen)
    CHECK(std::isnan(x.at(2.2)));
    x.run(72000, late);  // … round the loop's end and on
    CHECK(x.worst(0.0, 4.0) < 0.16);
    CHECK(std::isnan(x.at(4.01)));
    CHECK(std::isnan(x.at(1.0, kSource + 1)));
    CHECK(std::isnan(x.at(1.0, BandMotion::kMaster)));
  }
}

TEST_CASE("VS.11 band history: while it plays, what comes just after the last reading is what the band does now") {
  Played x;
  x.loop = 4.0;
  x.follow();
  x.run(96000, 0);  // once round
  x.share = [](double beat) { return beat < 1.0 ? 0.0 : 1.0; };
  x.run(28800, 0);  // 1.2 beats into the second pass
  const float before = x.at(1.5);  // of the first one
  CHECK(static_cast<double>(before) == doctest::Approx(dsp::bandDynamicsGainDb(0.45, -12.0)).epsilon(0.05));
  x.port.play(0);
  CHECK(static_cast<double>(x.at(1.25)) == doctest::Approx(-12.0).epsilon(0.01));
  CHECK(static_cast<double>(x.at(1.5)) == doctest::Approx(-12.0).epsilon(0.01));
  CHECK(static_cast<double>(x.at(3.0)) == doctest::Approx(dsp::bandDynamicsGainDb(0.75, -12.0)).epsilon(0.05));  // (far ahead: the pass before)
  CHECK(std::isnan(x.at(0.5)));
  x.port.stop();
  CHECK(x.at(1.5) == before);
}

TEST_CASE("VS.11 band history: after a long rest what the band does is still kept where it is heard, whatever the latency before the tap") {
  for (const int64_t late : {int64_t{0}, int64_t{12000}, int64_t{-12000}}) {
    CAPTURE(late);
    Played x;
    x.share = [](double beat) { return beat >= 7.0 && beat < 7.4 ? 1.0 : 0.0; };  // (3.5 s: the feed rests after 2.2)
    x.follow();
    x.run(4096 * 52, late, true, 4096);  // … to beat 8.8
    for (const double beat : {7.05, 7.2, 7.35}) CHECK(x.at(beat) == doctest::Approx(-12.0).epsilon(0.01));
    for (double beat = 0.05; beat < 8.2; beat += 0.1)
      if (beat < 6.95 || beat > 7.45) CHECK(std::isnan(x.at(beat)));
  }
}

TEST_CASE("VS.11 band history: a tempo that changes on the way moves nothing") {
  Played x;
  x.follow();
  x.perSecond = [](double s) { return s < 0.6 ? 2.0 : 5.5; };
  x.run(96000, 9000);
  CHECK(x.worst(0.05, 4.0) < 0.2);
}

TEST_CASE("VS.11 band history: a transport that stands still keeps nothing; what is heard then is now") {
  Played x;
  x.follow();
  x.run(24000, 500);
  const uint64_t was = x.h.stamp();
  const float kept = x.at(0.5);
  x.share = [](double) { return 1.0; };
  x.run(16000, 500, false);
  CHECK(x.h.now(x.band) == doctest::Approx(-12.0).epsilon(0.01));
  CHECK(x.at(0.5) == kept);
  CHECK(std::isnan(x.at(1.2)));
  CHECK(x.h.stamp() <= was + 1);  // (nothing to draw again but the end of what had played)
  x.share = [](double) { return 0.0; };
  x.run(3200, 500, false);
  CHECK(x.h.now(x.band) == 0.0f);
}

TEST_CASE("VS.11 band history: played again it is what the band does now, at the gain it has then") {
  Played x;
  x.loop = 2.0;
  x.follow();
  x.run(48000, 0);
  CHECK(x.worst(0.05, 1.95) < 0.16);
  doc::ops::PaintBandEdit e;
  e.band = x.band, e.gainDb = -6.0;
  (void)x.edit(e);
  x.follow();
  CHECK(x.worst(0.05, 1.95) < 0.16);  // (what was printed was printed with 12)
  x.run(48000, 0);
  CHECK(x.worst(0.05, 1.95, -6.0) < 0.16);
  // A share of 0 is known and says nothing.
  x.share = [](double) { return 0.0; };
  x.run(48000, 0);
  CHECK(std::isnan(x.at(1.0)));
}

TEST_CASE("VS.13 band history: what an edit of the band made untrue was not heard; what comes next is not either") {
  Played x;
  x.loop = 4.0;
  x.follow();
  x.run(96000, 0);
  const auto heard = [&](double beat) { return x.at(beat, kSource, true); };
  CHECK(heard(1.5) == x.at(1.5));
  const auto change = [&](auto&& set) {
    doc::ops::PaintBandEdit e;
    e.band = x.band;
    set(e);
    if (e.gainDb || e.hz || e.q || e.thresholdDb) (void)x.edit(e);
    const uint64_t was = x.h.stamp();
    x.follow();
    CHECK(x.h.stamp() != was);
  };
  const auto forgets = [&](bool moves, auto&& set) {
    const float before = x.at(1.5);
    REQUIRE(heard(1.5) == before);
    change(set);
    CHECK(std::isnan(heard(1.5)));
    CHECK(std::isnan(heard(3.5)));
    if (moves) CHECK(std::isnan(x.at(1.5)));  // (what it did elsewhere)
    else CHECK(x.at(1.5) == before);          // (it is in the print)
    x.run(96000, 0);                          // and once round
    CHECK(heard(1.5) == x.at(1.5));
  };
  forgets(false, [](doc::ops::PaintBandEdit& e) { e.gainDb = -3.0; });
  forgets(true, [](doc::ops::PaintBandEdit& e) { e.hz = 3000.0; });
  forgets(true, [](doc::ops::PaintBandEdit& e) { e.q = 3.0; });
  forgets(false, [](doc::ops::PaintBandEdit& e) { e.thresholdDb = -11.0; });
  // How it answers, on the EQ's panel; what it hears.
  doc::DocumentStore& st = x.ctx.store();
  const auto step = [&](const doc::ops::EditResult& r) {
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    REQUIRE(st.dispatch(r->command).ok());
  };
  const doc::BandInfo band = *doc::bandInfo(*st.current(), x.band);
  for (const doc::DeviceId block : {band.ratio, band.attack, band.release})
    forgets(false, [&](doc::ops::PaintBandEdit&) { step(doc::ops::setDeviceParam(*st.current(), block, std::string(doc::kValueParam), 0.1)); });
  const auto other = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Kick");
  step(other);
  const auto listen = [&](doc::ops::PaintBandEdit&) {
    for (const doc::ops::CableSource& s : doc::ops::cableSources(*st.current(), x.track, band.sidechain))
      if (s.track == other->tracks.at(0) && !s.post) return step(doc::ops::setCableSource(*st.current(), st.ids(), nullptr, band.sidechain, std::string(doc::kMainPort), s.ends));
    FAIL("no such source");
  };
  forgets(false, listen);
  // The same again is no edit.
  const uint64_t was = x.h.stamp();
  x.follow();
  CHECK(x.h.stamp() == was);
  CHECK(heard(1.5) == x.at(1.5));
  // Half a beat ahead of what was read last at() answers with now(): there nothing was heard yet but in the pass before.
  const float before = heard(1.5);
  x.share = [](double) { return 1.0; };
  x.run(28800, 0);
  x.port.play(0);
  CHECK(x.at(1.5) != before);
  CHECK(heard(1.5) == before);
  CHECK(heard(1.0) == x.at(1.0));
}

TEST_CASE("VS.15 band history: behind a Track Delay it is what the band did to the sound of its lanes, and stays there under another delay") {
  for (const double late : {0.5, -0.5}) {  // seconds: a beat
    CAPTURE(late);
    Played x;
    x.share = [](double) { return 1.0; };
    doc::ops::PaintBandEdit none;
    none.band = x.band, none.gainDb = 0.0;
    (void)x.edit(none);
    // Two strokes: around beat 4 and around beat 6.
    const auto at = [](double beats, double db) { return doc::Breakpoint{static_cast<Ticks>(beats * kTicks), static_cast<float>(doc::paintPosition(doc::BandRole::Gain, db)), 0.0f, {}}; };
    const auto paint = [&](double beat, double db) {
      doc::ops::PaintBandEdit e;
      e.band = x.band;
      doc::ops::PaintStretch s;
      s.gain = {at(beat - 0.4, 0.0), at(beat - 0.3, db), at(beat + 0.3, db), at(beat + 0.4, 0.0)};
      e.stretches = {s};
      (void)x.edit(e);
    };
    paint(4.0, -12.0), paint(6.0, -8.0);
    const LaneTime time(x.ctx.doc()->timeline, late);
    x.follow(time);
    x.run(10 * 24000, 3000);
    const auto heard = [&](double beat) { return x.at(beat, kSource, true); };
    CHECK(x.at(4.0) == doctest::Approx(-12.0).epsilon(0.02));
    CHECK(x.at(6.0) == doctest::Approx(-8.0).epsilon(0.03));
    for (const double beside : {3.0, 5.0, 7.0}) CHECK(std::isnan(x.at(beside)));  // (it has no Gain there)
    CHECK(heard(4.0) == x.at(4.0));
    // An edit of one of them, in its place.
    paint(6.0, -4.0);
    x.follow(time);
    CHECK(std::isnan(heard(6.0)));
    CHECK(heard(4.0) == x.at(4.0));
    // The delay is taken away: the lanes, and what was done to their sound, are where they were.
    const uint64_t was = x.h.stamp();
    x.follow();
    CHECK(x.h.stamp() != was);
    CHECK(x.at(4.0) == doctest::Approx(-12.0).epsilon(0.02));
    CHECK(heard(4.0) == x.at(4.0));
  }
}

TEST_CASE("VS.11 band history: the tap is read only while a dynamic band is followed; what was kept is there again") {
  Played x;
  CHECK_FALSE(x.ring->wanted());
  x.follow();
  CHECK(x.ring->wanted());
  x.run(24000, 0);
  const float was = x.at(0.5);
  CHECK_FALSE(std::isnan(was));
  x.h.follow(kSource, nullptr);
  CHECK_FALSE(x.ring->wanted());
  CHECK_FALSE(x.h.following());
  CHECK(std::isnan(x.at(0.5)));
  x.follow();
  CHECK(x.at(0.5) == was);
  // Static: nothing of it moves.
  doc::ops::PaintBandEdit e;
  e.band = x.band, e.dynamic = false;
  (void)x.edit(e);
  const std::optional<doc::PaintEq> eq = doc::paintEq(*x.ctx.doc(), doc::PaintTarget{x.track});
  x.h.follow(kSource, &*eq);
  CHECK_FALSE(x.h.following());
  CHECK_FALSE(x.ring->wanted());
  x.h.clear();
  CHECK(std::isnan(x.at(0.5)));
}
