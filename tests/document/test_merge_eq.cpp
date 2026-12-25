// VS.46 (pq/document/paint_eq.h "what follows", "one of two"): the EQ that is drawn on is found through what does the same to an EQ's
// sound before and behind it, and EQs that painting made apart are put into one.
//   letting pass   an imager, however it is set and automated; not what an oscillator or a sound moves, a reverb, a delay
//   late           what holds the sound back lets it pass where all of the sound is as late: a rack's chains, a group; not an echo, not a lead
//   painting       behind an imager it goes on in the EQ before it: no second one; on the master too
//   together       two of them, from an older song: the next line or stroke makes them one, in its undo step; what stays apart
//   marks          a stroke that was changed by hand is none "as painted" afterwards, whatever puts them together
//   not for        erasing in one of them, or moving a stroke to where it needs a band of its own: that is done in the EQ it is in
//   by hand        ops::mergeEqs, and why not
//   the picture    a change of an EQ before an imager outdates no print
#include <doctest/doctest.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_eq_path.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/eq_eraser.h"
#include "pq/document/main_path.h"
#include "pq/document/model.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;
namespace dsp = pq::dsp;
using pq::kPpq;
using pq::Ticks;

namespace {

constexpr auto kBeat = static_cast<double>(kPpq);

struct Doc {
  DocumentStore store;
  TrackId track;
  Doc() { track = step(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  const Track& t() const { return *findTrackPtr(doc(), track); }
  // One undo step that undoes exactly, and whose document saves and loads as itself.
  ops::Edit step(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *after);
    const auto text = serializeProject(doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    const auto back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
    return *e;
  }
  void set(const Command& c) {
    const pq::Status st = store.dispatch(c);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  DeviceId add(std::string_view key, uint32_t slot = kAppend) { return test_blocks::addModule(store, track, key, slot); }
  DeviceId line(const PaintTarget& at, double hz, double db) {
    ops::PaintBandEdit b;
    b.hz = hz, b.gainDb = db;
    return step(ops::paintBands(doc(), store.ids(), at, std::span(&b, 1), "EQ Line")).devices.at(0);
  }
  // A dab; the EQ it is in.
  DeviceId dab(const PaintTarget& at, double beat, double hz, double db = -9.0) {
    BrushMask m(EqBrush{kBeat, 1.0, 1.0, db});
    m.moveTo(beat * kBeat, hz);
    return step(ops::paintStroke(doc(), store.ids(), at, fitBrush(m))).devices.at(0);
  }
  std::vector<PaintEq> eqs() const { return paintEqs(doc(), track); }
  PaintEq eq(DeviceId id) const {
    for (PaintEq& e : eqs())
      if (e.id == id) return e;
    FAIL("no such EQ");
    return {};
  }
  DeviceId home(const PaintTarget& t) const {
    const std::optional<PaintHome> h = trackEqs(doc(), t.track).home(t);
    return h ? h->eq.id : DeviceId{};
  }
  std::vector<DeviceId> path() const {
    const MainPath p = mainPath(doc(), t());
    CHECK(p.complete);
    std::vector<DeviceId> out;
    for (const Device* d : p.blocks) out.push_back(d->id);
    return out;
  }
  DeviceId inside(DeviceId group, std::string_view name) const {
    const DeviceId d = test_blocks::member(doc(), group, name);
    REQUIRE_MESSAGE(d.valid(), std::string(name));
    return d;
  }
  void units(DeviceId block, double v) {
    const dsp::Curve& c = *findDevice(doc(), block).device->curve(kValueParam);
    set(SetDeviceParam{block, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, v))});
  }
  void automate(DeviceId block, float from, float to) {
    auto l = std::make_shared<AutomationLane>();
    l->id = store.ids().lane();
    l->param = ParamRef::device(block, kValueParam);
    l->paramName = std::string(kValueParam);
    l->points = {Breakpoint{0, from, 0.0f, store.ids().breakpoint()}, Breakpoint{8 * kPpq, to, 0.0f, store.ids().breakpoint()}};
    set(AddAutomationLane{track, std::move(l)});
  }
  // Two EQs as painting left them before VS.46: the second made because the first was not found, neither marked.
  std::pair<DeviceId, DeviceId> apart(std::string_view between) {
    const DeviceId a = dab(track, 1.0, 400.0), mid = add(between);
    const DeviceId b = dab({track, {}, true}, 3.0, 2000.0, 6.0);
    CHECK(a != b);
    set(SetDeviceSetting{a, std::string(kEqPaintedSetting), std::nullopt});
    set(SetDeviceSetting{b, std::string(kEqPaintedSetting), std::nullopt});
    CHECK(path() == std::vector<DeviceId>{a, mid, b});
    return {a, b};
  }
};

std::vector<DeviceId> bandsOf(const PaintEq& e) {
  std::vector<DeviceId> out;
  for (const PaintBand& b : e.bands) out.push_back(b.id);
  return out;
}

}  // namespace

TEST_CASE("VS.46 one EQ: what lets it pass is known by what it is made of and by what moves it") {
  const auto place = [](Doc& d, std::string_view key) {
    const DeviceId eq = d.add("eq"), after = d.add(key);
    return std::pair{eq, after};
  };
  {
    Doc d;
    const auto [eq, imager] = place(d, "stereo_imager");
    CHECK(d.eq(eq).place == EqPlace::Clear);
    CHECK(d.eq(eq).exact());
    // Its knobs and what is drawn in it, Wide automated, the linear-phase mode.
    d.automate(d.inside(imager, "Wide"), 0.2f, 0.9f);
    CHECK(d.eq(eq).exact());
    for (const DevicePtr& x : d.t().devices)
      if (isMetaDevice(*x) && metaDeviceType(*x) == "imager_eq") d.set(SetDeviceSetting{x->id, "mode", 0.0});
    CHECK(d.eq(eq).exact());
    // An LFO on its Wide.
    const DeviceId lfo = d.add("lfo", ops::kOffPath);
    REQUIRE(d.store.dispatch(ops::connectDepthWire(d.doc(), d.store.ids(), lfo, "", d.inside(imager, "Wide"), std::string(kValueParam))->command).ok());
    CHECK(d.eq(eq).place == EqPlace::Under);
    REQUIRE(d.store.undo());
    // Switched off it is not there; with some of the sound by it, too.
    CHECK(d.eq(eq).exact());
    d.set(SetDeviceActive{imager, false});
    CHECK(d.eq(eq).exact());
  }
  for (const std::string_view key : {"auto_pan", "chorus", "phaser", "reverb", "convolution", "delay_tap", "compressor", "saturator", "limiter"}) {
    CAPTURE(std::string(key));
    Doc d;
    CHECK(d.eq(place(d, key).first).place == EqPlace::Under);
  }
  // An atom by itself on the way: a gain passes, times an oscillator it does not.
  Doc d;
  const DeviceId eq = d.add("eq");
  const auto atom = ops::addDevice(d.doc(), d.store.ids(), d.track, std::string(kAtomDevicePrefix) + "mul", DeviceKind::AudioEffect, kAppend);
  if (atom.ok()) {
    d.set(atom->command);
    CHECK(d.eq(eq).exact());
  }
}

TEST_CASE("VS.46 one EQ: what is late lets it pass where all of the sound is as late") {
  struct Late : Doc {
    DeviceId eqId = dab(track, 1.0, 400.0);
    DeviceId atom(std::string_view name, double frames, uint32_t slot = kAppend) {
      const DeviceId d = step(ops::addDevice(doc(), store.ids(), track, std::string(kAtomDevicePrefix) + std::string(name), DeviceKind::AudioEffect, slot)).devices.at(0);
      set(SetDeviceSetting{d, "frames", frames});
      return d;
    }
    DeviceId grouped(std::vector<DeviceId> what) {
      step(ops::groupDevices(doc(), store.ids(), what));
      return findDevice(doc(), what.front()).device->group;
    }
    void wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
      Wire w;
      w.id = store.ids().wire();
      w.from = from, w.port = std::string(port), w.to = to, w.param = std::string(param);
      w.law = WireLaw::Raw;
      set(AddWire{w});
    }
    // A group of chains side by side, each a group: as late as its latencies together (none: a Utility).
    void chains(const std::vector<std::vector<double>>& all) {
      DeviceId rack;
      for (const std::vector<double>& c : all) {  // (each made on the main path; the first one is grouped there, the others are moved in beside it)
        std::vector<DeviceId> row;
        for (const double frames : c) row.push_back(atom("latency", frames));
        if (row.empty()) row.push_back(add("utility"));
        const DeviceId chain = grouped(row);
        if (!rack.valid()) {
          rack = grouped({chain});
          continue;
        }
        std::vector<Command> move;
        for (const Wire& w : wiresOf(doc())) {
          if (w.to == chain && w.param == kMainPort) move.push_back(RemoveWire{w.id});
          if (w.from != chain || w.port != kMainPort) continue;
          Wire end = w;  // (the rack is the end of the path again)
          end.id = store.ids().wire(), end.from = rack;
          move.push_back(RemoveWire{w.id}), move.push_back(AddWire{end});
        }
        for (const Command& m : move) set(m);
        set(SetDeviceGroup{chain, rack});
        wire(rack, kGroupInPort, chain, kMainPort);
        wire(chain, kMainPort, rack, kGroupOutPort);
      }
      CHECK(path() == std::vector<DeviceId>{eqId, rack});
    }
    // Whether an EQ behind it could be put into the one before it. That one is painted on either way (VS.49).
    bool passes() {
      const bool clear = eq(eqId).place == EqPlace::Clear;
      CHECK(eq(eqId).exact() == clear);
      CHECK(home(track) == eqId);
      const DeviceId behind = add("eq");
      const EqMerge m = eqMerge(doc(), behind);
      CHECK(m.into == eqId);
      CHECK_MESSAGE(m.problem.empty() == clear, m.problem);
      REQUIRE(store.undo());
      return clear;
    }
  };
  SUBCASE("on its way") {
    Late d;
    (void)d.atom("latency", 4800.0);
    CHECK(d.passes());
  }
  SUBCASE("it only says so") {
    Late d;
    (void)d.atom("lead", 4800.0);
    CHECK_FALSE(d.passes());
  }
  SUBCASE("in a group, and with a way round it") {
    Late d;
    const DeviceId late = d.atom("latency", 4800.0), g = d.grouped({late});
    CHECK(d.passes());
    d.wire(g, kGroupInPort, g, kGroupOutPort);
    CHECK_FALSE(d.passes());
    d.set(SetDeviceSetting{late, "frames", 0.0});
    CHECK(d.passes());
    d.set(SetDeviceSetting{late, "frames", 4800.0});
    d.set(SetDeviceActive{late, false});
    CHECK(d.passes());
  }
  SUBCASE("a rack") {
    for (const auto& [chains, clear] : std::vector<std::pair<std::vector<std::vector<double>>, bool>>{
             {{{}, {}}, true}, {{{480.0}, {480.0}}, true}, {{{480.0}, {240.0, 240.0}, {480.0}}, true}, {{{480.0}, {}}, false}, {{{480.0}, {479.0}}, false}, {{{}, {}, {480.0}}, false}}) {
      Late d;
      d.chains(chains);
      std::string say;
      for (const auto& c : chains) {
        say += " [";
        for (const double f : c) say += " " + std::to_string(static_cast<int>(f));
        say += " ]";
      }
      CAPTURE(say);
      CHECK(d.passes() == clear);
    }
  }
  SUBCASE("a rack that is in no group: with one chain; the chains of more part the sound, and an EQ before them is not painted on") {
    Late d;
    const DeviceId first = d.step(ops::addRack(d.doc(), d.store.ids(), d.track, false)).devices.at(0);
    CHECK(d.passes());
    d.step(ops::addChain(d.doc(), d.store.ids(), first));
    CHECK(d.eq(d.eqId).place == EqPlace::Beside);
  }
  SUBCASE("two imagers side by side, one of them or both with linear phase") {
    Late d;
    const DeviceId a = d.add("stereo_imager"), b = d.add("stereo_imager", ops::kOffPath), g = d.grouped({a});
    d.set(SetDeviceGroup{b, g});
    d.wire(g, kGroupInPort, b, kMainPort);
    d.wire(b, kMainPort, g, kGroupOutPort);
    const auto linear = [&](DeviceId imager, bool on) {
      for (const Device* x : groupMembersDeep(d.t().devices, imager))
        if (isMetaDevice(*x) && metaDeviceType(*x) == "imager_eq") return d.set(SetDeviceSetting{x->id, "mode", on ? 0.0 : 1.0});
      FAIL("no engine");
    };
    linear(a, false), linear(b, false);
    CHECK(d.passes());
    linear(b, true);
    CHECK_FALSE(d.passes());
    linear(a, true);
    CHECK(d.passes());
  }
}

TEST_CASE("VS.46 one EQ: painting goes on in the EQ before an imager; there is no second one") {
  Doc d;
  const DeviceId a = d.dab(d.track, 1.0, 400.0), imager = d.add("stereo_imager");
  CHECK(paintEqOf(d.doc(), d.track) == a);
  CHECK(d.home(d.track) == a);
  CHECK(d.dab(d.track, 3.0, 2000.0) == a);
  CHECK(d.line(d.track, 90.0, 2.0) == a);
  CHECK(d.path() == std::vector<DeviceId>{a, imager});
  // Nor is there with a compressor behind them (VS.49): the one that was painted on is the one. A new one is there when it is asked for, and goes on
  // being the one.
  const DeviceId comp = d.add("compressor");
  CHECK(d.dab(d.track, 5.0, 900.0) == a);
  CHECK(d.path() == std::vector<DeviceId>{a, imager, comp});
  const DeviceId b = d.dab({d.track, {}, true}, 7.0, 900.0);
  CHECK(d.path() == std::vector<DeviceId>{a, imager, comp, b});
  CHECK(d.dab(d.track, 9.0, 900.0) == b);

  // The master's, before the limiter that ends it.
  Doc m;
  const TrackId master = m.doc().master->id;
  const DeviceId first = m.line(master, 3000.0, -2.0), wide = test_blocks::addModule(m.store, master, "stereo_imager"), limiter = test_blocks::addModule(m.store, master, "limiter");
  CHECK(paintEq(m.doc(), master)->limited);
  CHECK(m.line(master, 300.0, 1.0) == first);
  const MainPath p = mainPath(m.doc(), *m.doc().master);
  REQUIRE(p.blocks.size() == 3);
  CHECK(p.blocks[1]->id == wide);
  CHECK(p.blocks[2]->id == limiter);
}

TEST_CASE("VS.46 one EQ: two that painting made become one with the next stroke, as they are, in its undo step") {
  Doc d;
  const auto [a, b] = d.apart("stereo_imager");
  const DeviceId imager = d.path()[1];
  d.units(eqInfo(d.doc(), a)->output, -2.0);
  d.units(eqInfo(d.doc(), b)->output, 5.0);
  const PaintEq was[] = {d.eq(a), d.eq(b)};
  // The menu says where it will go, before.
  CHECK(paintEqOf(d.doc(), d.track) == b);
  CHECK(d.home(d.track) == a);
  CHECK(d.home({d.track, b}) == a);
  CHECK(d.home({d.track, a}) == a);
  CHECK(trackEqs(d.doc(), d.track).home(d.track)->joins == std::vector<DeviceId>{b});
  const Snapshot apart = d.store.current();
  for (const PaintTarget& t : {PaintTarget{d.track}, PaintTarget{d.track, a}, PaintTarget{d.track, b}}) {
    CHECK(d.dab(t, 6.0, 700.0) == a);
    CHECK(d.path() == std::vector<DeviceId>{a, imager});
    const PaintEq now = d.eq(a);
    CHECK(now.exact());
    CHECK(now.told());
    CHECK(now.painted);
    CHECK(now.outputDb == doctest::Approx(3.0));
    // The bands with their ids and lanes: every stroke is where it was.
    REQUIRE(now.bands.size() >= was[0].bands.size() + was[1].bands.size());
    for (const PaintEq& w : was)
      for (const PaintBand& x : w.bands) {
        const auto y = std::find_if(now.bands.begin(), now.bands.end(), [&](const PaintBand& n) { return n.id == x.id; });
        REQUIRE(y != now.bands.end());
        CHECK(y->strokes);
        for (const double beat : {0.5, 1.0, 1.2, 2.9, 3.0, 3.3, 9.0}) {
          CHECK(y->gain.at(beat * kBeat) == x.gain.at(beat * kBeat));
          CHECK(y->frequency.at(beat * kBeat) == x.frequency.at(beat * kBeat));
          CHECK(y->q.at(beat * kBeat) == x.q.at(beat * kBeat));
        }
      }
    REQUIRE(d.store.undo());
    CHECK(*d.store.current() == *apart);
  }
  // A line does it too; a change of what is there does not.
  CHECK(d.line(d.track, 90.0, 2.0) == a);
  CHECK(d.eqs().size() == 1);
  REQUIRE(d.store.undo());
  const std::vector<PaintedStroke> strokes = paintedStrokes(d.eq(b));
  REQUIRE(strokes.size() == 1);
  d.step(ops::moveStroke(d.doc(), d.store.ids(), {d.track, b}, strokes[0], kPpq, 0.0));
  CHECK(d.eqs().size() == 2);
}

TEST_CASE("VS.49 one EQ: … and so with a stroke that was heard while it was painted, where no band had to be made for it") {
  Doc d;
  const auto [a, b] = d.apart("stereo_imager");
  BrushMask m(EqBrush{kBeat, 1.0, 1.0, -9.0});
  m.moveTo(6.0 * kBeat, 700.0);
  const BrushFit fit = fitBrush(m);
  IdSource ids = d.store.ids(), same = ids;
  const auto once = ops::paintStroke(d.doc(), ids, {d.track, b}, fit), heard = ops::finishStroke(d.doc(), same, {d.track, b}, fit, {}, {}, {});
  REQUIRE(once.ok());
  REQUIRE(heard.ok());
  CHECK(heard->devices.at(0) == a);
  ChangeSet changes, others;
  const auto one = apply(d.store.current(), once->command, changes), other = apply(d.store.current(), heard->command, others);
  REQUIRE(one.ok());
  REQUIRE(other.ok());
  CHECK(**one == **other);
  CHECK(paintEqs(**other, d.track).size() == 1);
}

TEST_CASE("VS.46 one EQ: erasing and moving strokes in one of two leave both where they are, though it takes new bands") {
  Doc d;
  const auto [a, b] = d.apart("stereo_imager");
  const DeviceId imager = d.path()[1];
  // One more in `b`, painted while that one counts as asked for.
  const auto stroke = [&](double from, double to, double hz, double oct) {
    BrushMask m(EqBrush{kBeat, oct, 0.6, -12.0});
    for (int i = 0; i <= 24; ++i) m.moveTo((from + (to - from) * i / 24.0) * kBeat, hz);
    d.set(SetDeviceSetting{b, std::string(kEqPaintedSetting), 0.0});
    CHECK(d.step(ops::paintStroke(d.doc(), d.store.ids(), {d.track, b}, fitBrush(m))).devices.at(0) == b);
    d.set(SetDeviceSetting{b, std::string(kEqPaintedSetting), std::nullopt});
    REQUIRE(d.home({d.track, b}) == a);  // (what is painted next puts them together)
  };
  const PaintEq first = d.eq(a);
  const auto same = [&] {
    CHECK(d.path() == std::vector<DeviceId>{a, imager, b});
    const PaintEq now = d.eq(a);
    CHECK(bandsOf(now) == bandsOf(first));
    CHECK(now.outputDb == first.outputDb);
  };

  SUBCASE("a hole in a wide stroke: what is left of it is found anew") {
    stroke(8.0, 16.0, 1000.0, 2.0);
    const std::vector<DeviceId> had = bandsOf(d.eq(b));
    BrushMask hole(eraserBrush(kBeat, 0.4, 0.6));
    for (int i = 0; i <= 24; ++i) hole.moveTo((7.0 + 10.0 * i / 24.0) * kBeat, 1000.0);
    EraseJob job(d.store.current(), d.eq(b), hole, 1.0);
    REQUIRE(job.step(std::numeric_limits<double>::infinity()));
    const StrokesErased what = job.take();
    REQUIRE_FALSE(what.again.empty());
    d.step(ops::eraseStrokes(d.doc(), d.store.ids(), {d.track, b}, what));
    same();
    CHECK(bandsOf(d.eq(b)) != had);
  }
  SUBCASE("a stroke moved to where its band is taken") {
    stroke(12.0, 13.0, 300.0, 1.0);
    const std::vector<PaintedStroke> two = paintedStrokes(d.eq(b));
    REQUIRE(two.size() == 2);
    REQUIRE(d.eq(b).bands.size() == 1);  // (they share it)
    const PaintedStroke& late = two[0].from > two[1].from ? two[0] : two[1];
    d.step(ops::moveStroke(d.doc(), d.store.ids(), {d.track, b}, late, -9 * kPpq, 0.0));
    same();
    CHECK(d.eq(b).bands.size() == 2);
  }
}

TEST_CASE("VS.46 one EQ: a stroke that was changed by hand stays by hand in the EQ it is put into, the others as painted") {
  Doc d;
  const DeviceId a = d.apart("stereo_imager").first;
  // In each: one dab as it was painted, one changed by hand (it has lost its mark).
  const auto marksOf = [&](DeviceId band) {
    const auto& all = findDevice(d.doc(), band).device->settings;
    std::vector<std::string> out;
    for (const DeviceValue& v : all)
      if (strokeMarkSetting(v.name)) out.push_back(v.name);
    return out;
  };
  const DeviceId b = d.eqs().back().id, first = bandsOf(d.eq(a)).at(0), hand = bandsOf(d.eq(b)).at(0);
  REQUIRE(marksOf(first).size() == 1);
  REQUIRE(marksOf(hand).size() == 1);
  d.set(SetDeviceSetting{b, std::string(kEqPaintedSetting), 0.0});
  CHECK(d.dab({d.track, b}, 3.0, 8000.0) == b);  // (at the same time as the other one: in a band of its own)
  d.set(SetDeviceSetting{b, std::string(kEqPaintedSetting), std::nullopt});
  REQUIRE(bandsOf(d.eq(b)).size() == 2);
  const DeviceId painted = bandsOf(d.eq(b)).at(1);
  REQUIRE(marksOf(painted).size() == 1);
  const std::string lost = marksOf(hand).front(), kept[] = {marksOf(first).front(), marksOf(painted).front()};
  d.set(SetDeviceSetting{hand, lost, std::nullopt});
  REQUIRE(d.home(d.track) == a);

  SUBCASE("a filter drawn as a line") {
    EqPath low;
    low.type = 0;
    low.pieces = {{{20.0 * kBeat, 4000.0}, {24.0 * kBeat, 900.0}}};
    CHECK(d.step(ops::paintPath(d.doc(), d.store.ids(), d.track, low)).devices.at(0) == a);
  }
  SUBCASE("a stroke") { CHECK(d.dab(d.track, 20.0, 700.0) == a); }
  CHECK(d.eqs().size() == 1);
  // (By the stroke, not by the band: what is new may lie in one of theirs, and has a mark of its own.)
  const auto marked = [&](DeviceId band, const std::string& stroke) {
    const std::vector<std::string> all = marksOf(band);
    return std::find(all.begin(), all.end(), stroke) != all.end();
  };
  CHECK_FALSE(marked(hand, lost));
  CHECK(marked(first, kept[0]));
  CHECK(marked(painted, kept[1]));
}

TEST_CASE("VS.46 one EQ: three, with one of the user's between them") {
  Doc d;
  const auto [a, b] = d.apart("stereo_imager");
  const DeviceId mine = d.add("eq");
  const DeviceId c = d.dab({d.track, {}, true}, 5.0, 5000.0);
  d.set(SetDeviceSetting{c, std::string(kEqPaintedSetting), 1.0});
  const std::vector<DeviceId> theirs = bandsOf(d.eq(mine));
  CHECK(d.dab(d.track, 9.0, 700.0) == a);
  CHECK(d.path() == std::vector<DeviceId>{a, d.path()[1], mine});
  CHECK(bandsOf(d.eq(mine)) == theirs);  // (nobody touched it)
  CHECK(findDevice(d.doc(), b).device == nullptr);
  // … and it stays the one, though the user's own comes last (VS.49).
  CHECK(paintEqOf(d.doc(), d.track) == a);
}

TEST_CASE("VS.46 one EQ: what painting leaves apart") {
  const auto stays = [](Doc& d, DeviceId a, DeviceId b, const PaintTarget& t) {
    CHECK(d.home(t) == paintEqOf(d.doc(), t));
    (void)d.dab(t, 6.0, 700.0);
    CHECK(findDevice(d.doc(), a).device != nullptr);
    CHECK(findDevice(d.doc(), b).device != nullptr);
  };
  SUBCASE("what lies between them is no filter") {
    Doc d;
    const auto [a, b] = d.apart("compressor");
    stays(d, a, b, d.track);
    stays(d, a, b, {d.track, a});
  }
  SUBCASE("one was asked for by itself") {
    Doc d;
    const DeviceId a = d.dab(d.track, 1.0, 400.0), b = d.dab({d.track, {}, true}, 3.0, 2000.0);
    stays(d, a, b, {d.track, b});
    stays(d, a, b, {d.track, a});
  }
  SUBCASE("one has a name") {
    Doc d;
    const auto [a, b] = d.apart("stereo_imager");
    d.set(RenameDevice{a, "Vocal room"});
    stays(d, a, b, d.track);
  }
  SUBCASE("one is the user's, with strokes in it") {
    Doc d;
    const DeviceId a = d.add("eq");
    CHECK(d.dab(d.track, 1.0, 400.0) == a);
    (void)d.add("stereo_imager");
    const DeviceId b = d.dab({d.track, {}, true}, 3.0, 2000.0);
    d.set(SetDeviceSetting{b, std::string(kEqPaintedSetting), 1.0});
    stays(d, a, b, d.track);
  }
  SUBCASE("a dynamic band of the later one hears the earlier one") {
    Doc d;
    const auto [a, b] = d.apart("stereo_imager");
    d.step(ops::setBandDynamic(d.doc(), d.store.ids(), d.eq(b).bands.front().id, true));
    stays(d, a, b, d.track);
  }
  SUBCASE("somebody else listens between them") {
    Doc d;
    const auto [a, b] = d.apart("stereo_imager");
    const DeviceId follow = d.add("envelope_follower", ops::kOffPath);
    REQUIRE(d.store.dispatch(ops::connectWire(d.doc(), d.store.ids(), d.path()[1], "", follow, "")->command).ok());
    stays(d, a, b, d.track);
  }
  SUBCASE("together they have too many bands") {
    Doc d;
    const auto [a, b] = d.apart("stereo_imager");
    for (uint32_t i = 0; i < kMaxBandsPerChain / 2; ++i) {
      for (const DeviceId e : {a, b}) {
        const auto x = ops::addBand(d.doc(), d.store.ids(), e, 0, 4, 100.0 + 50.0 * i, -1.0);
        d.set(x->command);
        d.set(SetDeviceSetting{x->devices.front(), std::string(kBandStrokesSetting), 1.0});
      }
    }
    CHECK(d.eq(a).painted);
    stays(d, a, b, d.track);
  }
}

TEST_CASE("VS.46 one EQ: with no room for what is new they stay apart, and it is painted all the same") {
  Doc d;
  const auto [a, b] = d.apart("stereo_imager");
  for (uint32_t i = 0; i < kMaxBandsPerChain - 2; ++i) {
    const auto x = ops::addBand(d.doc(), d.store.ids(), a, 0, 4, 100.0 + 50.0 * i, -1.0);
    d.set(x->command);
    d.set(SetDeviceSetting{x->devices.front(), std::string(kBandStrokesSetting), 1.0});
  }
  REQUIRE(d.eq(a).bands.size() + d.eq(b).bands.size() == kMaxBandsPerChain);
  CHECK(d.home(d.track) == b);  // (they would fit, a line more would not)
  d.set(ops::removeBand(d.doc(), d.store.ids(), d.eq(a).bands.back().id)->command);
  REQUIRE(d.home(d.track) == a);
  // Room for one, and two at once are drawn.
  ops::PaintBandEdit two[2];
  two[0].hz = 90.0, two[0].gainDb = 2.0, two[1].hz = 9000.0, two[1].gainDb = -2.0;
  CHECK(d.step(ops::paintBands(d.doc(), d.store.ids(), d.track, two, "EQ Line")).devices.at(0) == b);
  CHECK(d.eqs().size() == 2);
  REQUIRE(d.store.undo());
  CHECK(d.line(d.track, 90.0, 2.0) == a);
  CHECK(d.eqs().size() == 1);
  CHECK(d.eq(a).bands.size() == kMaxBandsPerChain);
}

TEST_CASE("VS.46 one EQ: by hand: one of the user's into the one before it, or why not") {
  Doc d;
  const DeviceId a = d.add("eq"), pan = d.add("utility"), b = d.add("eq");
  d.units(eqInfo(d.doc(), b)->bands[0][1].gain, -7.0);
  d.step(ops::setBandDynamic(d.doc(), d.store.ids(), eqInfo(d.doc(), a)->bands[0][2].group, true));  // (of the earlier one: it hears what it heard)
  CHECK_FALSE(eqMerge(d.doc(), a).into.valid());
  CHECK_FALSE(eqMerge(d.doc(), pan).into.valid());
  CHECK(eqMerge(d.doc(), b).into == a);
  CHECK(eqMerge(d.doc(), b).problem.empty());
  const std::vector<DeviceId> bands[] = {bandsOf(d.eq(a)), bandsOf(d.eq(b))};
  const ops::Edit e = d.step(ops::mergeEqs(d.doc(), d.store.ids(), b));
  CHECK(e.devices == std::vector<DeviceId>{a});
  CHECK(d.path() == std::vector<DeviceId>{a, pan});
  std::vector<DeviceId> all = bands[0];
  all.insert(all.end(), bands[1].begin(), bands[1].end());
  CHECK(bandsOf(d.eq(a)) == all);
  CHECK(d.eq(a).known);
  std::vector<std::string> names;
  for (const DeviceId x : all) names.push_back(findDevice(d.doc(), x).device->name);
  std::sort(names.begin(), names.end());
  CHECK(std::adjacent_find(names.begin(), names.end()) == names.end());
  CHECK_FALSE(d.eq(a).painted);
  // (Into one with fewer than it: its own names are not given twice either.)
  {
    Doc few;
    const DeviceId one = few.dab(few.track, 1.0, 400.0), two = few.dab({few.track, {}, true}, 3.0, 2000.0);
    REQUIRE(few.eq(one).bands.size() == 1);
    few.step(ops::addBand(few.doc(), few.store.ids(), two, 0, 4, 90.0, -1.0));
    REQUIRE(few.eq(two).bands.size() == 2);
    few.step(ops::mergeEqs(few.doc(), few.store.ids(), two));
    std::vector<std::string> called;
    for (const DeviceId x : bandsOf(few.eq(one))) called.push_back(findDevice(few.doc(), x).device->name);
    CHECK(called.size() == 3);
    std::sort(called.begin(), called.end());
    CHECK(std::adjacent_find(called.begin(), called.end()) == called.end());
  }
  // Its strip has them all.
  const Device* g = findDevice(d.doc(), a).device;
  REQUIRE(g->panel);
  const Panel laid = layEqStrip(*g->panel, eqInfo(d.doc(), a)->bands);  // (its elements are numbered anew each time)
  CHECK(g->panel->elements.size() == laid.elements.size());
  CHECK(g->panel->width == laid.width);
  CHECK(bindingsProblem(d.t().devices, a, *g->panel).empty());
  REQUIRE(d.store.undo());

  const auto why = [&](const char* word) {
    const EqMerge m = eqMerge(d.doc(), b);
    CHECK(m.into == a);
    CHECK_MESSAGE(m.problem.find(word) != std::string::npos, m.problem);
    CHECK_FALSE(ops::mergeEqs(d.doc(), d.store.ids(), b).ok());
    REQUIRE(d.store.undo());
    CHECK(eqMerge(d.doc(), b).problem.empty());
  };
  d.step(ops::setEqMode(d.doc(), d.store.ids(), a, EqMode::MidSide));
  why("mid and side");
  d.set(SetDeviceActive{a, false});
  why("switched off");
  d.step(ops::setBandDynamic(d.doc(), d.store.ids(), eqInfo(d.doc(), b)->bands[0][1].group, true));
  why("dynamic");
  d.automate(eqInfo(d.doc(), b)->output, 0.4f, 0.6f);
  why("Output");
  (void)d.add("compressor", 1);
  why("does not do the same");
}

TEST_CASE("VS.46 one EQ: a change of one before an imager, and two put together, outdate no print") {
  Doc d;
  const DeviceId a = d.dab(d.track, 1.0, 400.0);
  (void)d.add("stereo_imager");
  const Project was = withoutPaintEqs(d.doc(), d.track);
  (void)d.dab(d.track, 3.0, 2000.0);
  CHECK(withoutPaintEqs(d.doc(), d.track) == was);
  (void)d.line(d.track, 90.0, 3.0);
  CHECK(withoutPaintEqs(d.doc(), d.track) == was);
  const DeviceId b = d.dab({d.track, {}, true}, 5.0, 5000.0);
  d.set(SetDeviceSetting{b, std::string(kEqPaintedSetting), 1.0});
  CHECK(withoutPaintEqs(d.doc(), d.track) == was);
  CHECK(d.dab(d.track, 7.0, 700.0) == a);
  CHECK(d.eqs().size() == 1);
  CHECK(withoutPaintEqs(d.doc(), d.track) == was);
}
