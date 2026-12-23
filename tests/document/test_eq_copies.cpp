// The strokes of an EQ brush in the copies of an EQ (pq/document/model.h BlockSet::lanes, edit_devices.h "THE DEVICE VIEW'S COPIES")
// and in its presets (edit_modules.h presetBlocks).
//   copies    Duplicate, copy and paste, cut and paste: the same strokes at the same places in the song, on the track, on another one,
//             in another project; several EQs at once, an EQ in a group, a rack's chain; one undo step each; nothing shared with the original
//   as before the user's own automation of the device stays with the device
//   presets   the EQ as if nobody had painted on it, also of a group that holds one, also on a frozen track; a band of the brush's that
//             the user made their own stays, as one of theirs; put in an EQ whose strokes differ between its sides: each stays on its side
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/library_files.h"
#include "pq/document/model.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/racks.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;
using pq::kPpq;
using pq::Ticks;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);

struct Song {
  DocumentStore store;
  TrackId track;
  Song() { track = audio("A"); }
  const Project& doc() const { return *store.current(); }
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
  TrackId audio(const char* name) { return step(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, name)).tracks.at(0); }
  void paint(TrackId t, DeviceId eq, double beat, double hz0, double hz1, double db, std::vector<double> thresholds = {}) {
    BrushMask m(EqBrush{kBeat, 1.0, 1.0, db});
    for (int k = 0; k <= 12; ++k) m.moveTo((beat + k / 3.0) * kBeat, hz0 * std::pow(hz1 / hz0, k / 12.0));
    const BrushFit f = fitBrush(m);
    if (!thresholds.empty()) thresholds.resize(f.tracks.size(), thresholds.front());
    step(ops::paintStroke(doc(), store.ids(), PaintTarget{t, eq}, f, thresholds));
  }
  // An EQ with an own band that has automation, and three strokes, one of them dynamic.
  DeviceId painted(TrackId t) {
    const DeviceId eq = test_blocks::addModule(store, t, "eq");
    const DeviceId gain = eqInfo(doc(), eq)->bands[0][1].gain;
    AutomationLane own{store.ids().lane(), ParamRef::device(gain, kValueParam), {{0, 0.5f, 0.0f, store.ids().breakpoint()}, {kPpq * 4, 0.6f, 0.0f, store.ids().breakpoint()}}, std::string(kValueParam)};
    REQUIRE(store.dispatch(AddAutomationLane{t, std::make_shared<const AutomationLane>(std::move(own))}).ok());
    paint(t, eq, 8.0, 300.0, 900.0, -9.0);
    paint(t, eq, 24.0, 2000.0, 2000.0, 6.0);
    paint(t, eq, 8.0, 5000.0, 5000.0, -6.0, {-40.0});
    return eq;
  }
  std::vector<DeviceId> copy(DeviceId eq) const { return {eq}; }
};

const PaintEq one(const Project& p, TrackId t, DeviceId eq) {
  for (PaintEq& e : paintEqs(p, t))
    if (e.id == eq) return std::move(e);
  FAIL("no such EQ");
  return {};
}

// The strokes of both: the same places, the same sound, and no id in common.
void sameStrokes(const Project& pa, TrackId ta, DeviceId a, const Project& pb, TrackId tb, DeviceId b, bool sameProject = true) {
  const PaintEq ea = one(pa, ta, a), eb = one(pb, tb, b);
  const std::vector<PaintedStroke> sa = paintedStrokes(ea), sb = paintedStrokes(eb);
  REQUIRE(sa.size() == sb.size());
  CHECK_FALSE(sa.empty());
  for (size_t i = 0; i < sa.size(); ++i) {
    CHECK(sa[i].from == sb[i].from);
    CHECK(sa[i].to == sb[i].to);
    CHECK(sa[i].threshold() == sb[i].threshold());
    REQUIRE(sa[i].parts.size() == sb[i].parts.size());
    for (int t = 0; t <= 8; ++t)
      for (const double hz : {300.0, 600.0, 900.0, 2000.0, 5000.0}) {
        const double tick = static_cast<double>(sa[i].from) + t / 8.0 * static_cast<double>(sa[i].to - sa[i].from);
        CHECK(strokeDb(ea, sa[i], tick, hz) == strokeDb(eb, sb[i], tick, hz));
      }
  }
  if (!sameProject) return;
  std::vector<uint32_t> ids;  // of lanes and points
  forEachTrack(pa, [&](const Track& t, const Track*) {
    for (const LanePtr& l : t.lanes) {
      ids.push_back(l->id.value);
      for (const Breakpoint& p : l->points) ids.push_back(p.id.value);
    }
  });
  std::sort(ids.begin(), ids.end());
  CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());
}

// The lanes on controls of the user's own bands of `eq`.
size_t ownLanes(const Project& p, TrackId t, DeviceId eq) {
  size_t n = 0;
  for (const PaintBand& b : one(p, t, eq).bands)
    if (!b.strokes) n += (b.gain.lane != nullptr) + (b.frequency.lane != nullptr) + (b.q.lane != nullptr);
  return n;
}

}  // namespace

TEST_CASE("eq copies: Duplicate and copy and paste take the strokes along, to the same places in the song") {
  Song s;
  const DeviceId eq = s.painted(s.track);
  const size_t strokes = paintedStrokes(one(s.doc(), s.track, eq)).size();
  REQUIRE(strokes == 3);
  SUBCASE("Duplicate") {
    const DeviceId two[] = {eq};
    const DeviceId copy = s.step(ops::duplicateDevices(s.doc(), s.store.ids(), two)).devices.at(0);
    sameStrokes(s.doc(), s.track, eq, s.doc(), s.track, copy);
    CHECK(ownLanes(s.doc(), s.track, eq) == 1);
    CHECK(ownLanes(s.doc(), s.track, copy) == 0);  // the user's own automation stays with the device
    // Nothing is shared: a stroke of the copy moved, one deleted; the EQ deleted, the copy still plays.
    s.step(ops::deleteStroke(s.doc(), s.store.ids(), {s.track, copy}, paintedStrokes(one(s.doc(), s.track, copy))[0]));
    CHECK(paintedStrokes(one(s.doc(), s.track, eq)).size() == strokes);
    CHECK(paintedStrokes(one(s.doc(), s.track, copy)).size() == strokes - 1);
    s.step(ops::dissolveDevices(s.doc(), s.store.ids(), nullptr, two));
    CHECK(paintedStrokes(one(s.doc(), s.track, copy)).size() == strokes - 1);
    for (const LanePtr& l : findTrackPtr(s.doc(), s.track)->lanes) CHECK(findDevice(s.doc(), DeviceId{l->param.owner}).device != nullptr);
  }
  SUBCASE("onto another track, twice") {
    const pq::Result<DeviceSet> set = ops::copyDevices(s.doc(), s.copy(eq));
    REQUIRE(set.ok());
    const TrackId b = s.audio("B");
    const DeviceId first = s.step(ops::pasteDevices(s.doc(), s.store.ids(), b, *set)).devices.at(0);
    const DeviceId second = s.step(ops::pasteDevices(s.doc(), s.store.ids(), b, *set)).devices.at(0);
    sameStrokes(s.doc(), s.track, eq, s.doc(), b, first);
    sameStrokes(s.doc(), s.track, eq, s.doc(), b, second);
    CHECK(ownLanes(s.doc(), b, first) == 0);
  }
  SUBCASE("in the circuit, beside the path") {
    const pq::Result<BlockSet> set = ops::copyBlocks(s.doc(), s.copy(eq));
    REQUIRE(set.ok());
    const DeviceId copy = s.step(ops::pasteBlocks(s.doc(), s.store.ids(), s.track, *set)).devices.at(0);
    sameStrokes(s.doc(), s.track, eq, s.doc(), s.track, copy);
  }
  SUBCASE("cut and paste: moved") {
    const Snapshot before = s.store.current();
    const pq::Result<DeviceSet> set = ops::copyDevices(s.doc(), s.copy(eq));
    REQUIRE(set.ok());
    s.step(ops::dissolveDevices(s.doc(), s.store.ids(), nullptr, s.copy(eq)));
    CHECK(findTrackPtr(s.doc(), s.track)->lanes.empty());
    const DeviceId moved = s.step(ops::pasteDevices(s.doc(), s.store.ids(), s.track, *set)).devices.at(0);
    sameStrokes(*before, s.track, eq, s.doc(), s.track, moved, false);
  }
  SUBCASE("into another project") {
    const pq::Result<DeviceSet> set = ops::copyDevices(s.doc(), s.copy(eq));
    REQUIRE(set.ok());
    const Snapshot from = s.store.current();
    Song other;  // its ids begin where this one's did: the copies' old ids mean other things there
    const DeviceId theirs = other.painted(other.track);
    const DeviceId copy = other.step(ops::pasteDevices(other.doc(), other.store.ids(), other.track, *set)).devices.at(0);
    CHECK(copy != theirs);
    sameStrokes(*from, s.track, eq, other.doc(), other.track, copy, false);
    sameStrokes(other.doc(), other.track, theirs, other.doc(), other.track, copy);
  }
}

TEST_CASE("eq copies: several EQs at once, one in a group, one in a rack's chain") {
  Song s;
  const DeviceId a = s.painted(s.track), b = test_blocks::addModule(s.store, s.track, "eq"), plain = test_blocks::addModule(s.store, s.track, "eq");
  s.paint(s.track, b, 40.0, 150.0, 80.0, 12.0);
  const std::vector<DeviceId> all{a, b, plain};
  {
    const ops::Edit e = s.step(ops::duplicateDevices(s.doc(), s.store.ids(), all));
    REQUIRE(e.devices.size() == 3);
    sameStrokes(s.doc(), s.track, a, s.doc(), s.track, e.devices[0]);
    sameStrokes(s.doc(), s.track, b, s.doc(), s.track, e.devices[1]);
    CHECK(paintedStrokes(one(s.doc(), s.track, e.devices[2])).empty());
    REQUIRE(s.store.undo());
  }
  const std::vector<DeviceId> both{a, b};
  const DeviceId rack = s.step(ops::groupDevices(s.doc(), s.store.ids(), both)).devices.at(0);
  {
    std::vector<DeviceId> blocks{rack};
    if (const std::optional<RackInfo> r = rackOf(s.doc(), rack)) blocks = ops::rackBlocks(*r);
    const ops::Edit e = s.step(ops::duplicateDevices(s.doc(), s.store.ids(), blocks));
    std::vector<DeviceId> copies;
    for (const PaintEq& x : paintEqs(s.doc(), s.track))
      if (x.id != a && x.id != b && x.id != plain) copies.push_back(x.id);
    REQUIRE(copies.size() == 2);
    sameStrokes(s.doc(), s.track, a, s.doc(), s.track, copies[0]);
    sameStrokes(s.doc(), s.track, b, s.doc(), s.track, copies[1]);
    REQUIRE(s.store.undo());
  }
  if (const std::optional<RackInfo> r = rackOf(s.doc(), rack)) {
    s.step(ops::duplicateChain(s.doc(), s.store.ids(), r->chains.at(0).id));
    CHECK(paintEqs(s.doc(), s.track).size() == 5);
    size_t strokes = 0;
    for (const PaintEq& x : paintEqs(s.doc(), s.track)) strokes += paintedStrokes(x).size();
    CHECK(strokes == 8);
  }
}

TEST_CASE("eq presets: a painted EQ is saved as if nobody had painted on it") {
  Song s;
  const DeviceId eq = test_blocks::addModule(s.store, s.track, "eq");
  const pq::Result<BlockSet> clean = ops::copyBlocks(s.doc(), s.copy(eq));
  REQUIRE(clean.ok());
  {
    const pq::Result<ops::PresetBlocks> none = ops::presetBlocks(s.doc(), s.copy(eq));
    REQUIRE(none.ok());
    CHECK(none->blocks == *clean);
    CHECK_FALSE(none->strokes);
  }
  s.paint(s.track, eq, 8.0, 300.0, 900.0, -9.0);
  s.paint(s.track, eq, 8.0, 5000.0, 5000.0, -6.0, {-40.0});
  REQUIRE(one(s.doc(), s.track, eq).bands.size() >= 6);
  const Snapshot before = s.store.current();
  const auto asNew = [&](const pq::Result<ops::PresetBlocks>& kept) {
    REQUIRE_MESSAGE(kept.ok(), (kept.ok() ? std::string() : kept.error().message));
    CHECK(kept->strokes);
    CHECK(kept->blocks.lanes.empty());
    CHECK(kept->blocks.devices.size() == clean->devices.size());
    for (const DevicePtr& d : kept->blocks.devices) CHECK(d->setting(kBandStrokesSetting) == nullptr);
    const auto text = serializeGroupPreset(kept->blocks, "Mine", "module:eq");
    REQUIRE(text.ok());
    // Pasted, it is an EQ of the same bands, in series, with the strip for them.
    Song other;
    const DeviceId copy = other.step(ops::pasteDevices(other.doc(), other.store.ids(), other.track, ops::deviceSetOf(kept->blocks))).devices.at(0);
    const PaintEq is = one(other.doc(), other.track, copy);
    PaintEq was = one(*before, s.track, eq);
    std::erase_if(was.bands, [](const PaintBand& b) { return b.strokes; });
    CHECK(is.bands.size() == 4);
    CHECK(is.form == EqForm::Plain);
    CHECK(is.known);
    for (size_t i = 0; i < is.bands.size(); ++i) {
      CHECK(is.bands[i].frequency.position == was.bands[i].frequency.position);
      CHECK(is.bands[i].type == was.bands[i].type);
    }
    CHECK(findDevice(other.doc(), copy).device->panel->width == clean->devices.front()->panel->width);
    CHECK(findTrackPtr(other.doc(), other.track)->lanes.empty());
  };
  asNew(ops::presetBlocks(s.doc(), s.copy(eq)));
  CHECK(s.store.current() == before);  // the document is not touched
  REQUIRE(s.store.dispatch(SetTrackFrozen{s.track, true}).ok());
  asNew(ops::presetBlocks(s.doc(), s.copy(eq)));
  REQUIRE(s.store.undo());
  // A band of the brush's that the user made their own (its lane gone, its Gain turned up) stays, as any other of theirs.
  const std::vector<PaintBand> all = one(s.doc(), s.track, eq).bands;
  const auto painted = std::find_if(all.begin(), all.end(), [](const PaintBand& b) { return b.strokes; });
  REQUIRE(painted != all.end());
  const PaintBand band = *painted;
  REQUIRE(s.store.dispatch(RemoveAutomationLane{s.track, band.gain.lane->id}).ok());
  {
    const pq::Result<ops::PresetBlocks> kept = ops::presetBlocks(s.doc(), s.copy(eq));  // at 0 dB: it would do nothing
    REQUIRE(kept.ok());
    CHECK(kept->blocks.devices.size() == clean->devices.size());
  }
  ops::PaintBandEdit up;
  up.band = band.id;
  up.gainDb = 3.0;
  s.step(ops::paintBands(s.doc(), s.store.ids(), PaintTarget{s.track, eq}, std::span(&up, 1), "up"));
  const pq::Result<ops::PresetBlocks> kept = ops::presetBlocks(s.doc(), s.copy(eq));
  REQUIRE(kept.ok());
  CHECK(kept->strokes);  // (the other stroke's)
  const auto kind = [](const BlockSet& b) { return std::count_if(b.devices.begin(), b.devices.end(), [](const DevicePtr& d) { return d->module == "eq_band"; }); };
  CHECK(kind(kept->blocks) == kind(*clean) + 1);
  for (const DevicePtr& d : kept->blocks.devices) CHECK(d->setting(kBandStrokesSetting) == nullptr);
  // A band by itself, saved from the circuit: the strokes stay behind, the band is what is saved.
  for (const PaintBand& b : one(s.doc(), s.track, eq).bands)
    if (b.strokes && b.gain.lane) {
      const pq::Result<ops::PresetBlocks> alone = ops::presetBlocks(s.doc(), s.copy(b.id));
      REQUIRE_MESSAGE(alone.ok(), (alone.ok() ? std::string() : alone.error().message));
      CHECK(alone->strokes);
      CHECK(alone->blocks.lanes.empty());
      CHECK(kind(alone->blocks) == 1);
      CHECK(alone->blocks.devices.front()->setting(kBandStrokesSetting) == nullptr);
    }
  // A group that holds the EQ.
  const DeviceId rack = s.step(ops::groupDevices(s.doc(), s.store.ids(), s.copy(eq))).devices.at(0);
  const pq::Result<ops::PresetBlocks> group = ops::presetBlocks(s.doc(), s.copy(rack));
  REQUIRE(group.ok());
  CHECK(group->strokes);
  CHECK(group->blocks.lanes.empty());
  CHECK(kind(group->blocks) == kind(*clean) + 1);
}

TEST_CASE("eq presets: strokes that differ between the sides of an EQ in L/R or M/S stay on theirs, whatever mode the preset is in") {
  // The preset: 700 Hz +5 dB; in M/S `apart`: its Mid without it.
  const auto preset = [](EqMode mode, bool apart = false) {
    Song o;
    const DeviceId from = test_blocks::addModule(o.store, o.track, "eq");
    const DeviceId fifth = o.step(ops::addBand(o.doc(), o.store.ids(), from, 0, 4, 700.0, 5.0)).devices.at(0);
    if (mode != EqMode::Stereo) o.step(ops::setEqMode(o.doc(), o.store.ids(), from, mode));
    if (apart) o.step(ops::removeBand(o.doc(), o.store.ids(), fifth));
    return ops::presetBlocks(o.doc(), o.copy(from))->blocks;
  };
  // Painted in Stereo, then split; `without`: the side `gone` of whose strokes are deleted (2: neither's).
  struct Split : Song {
    DeviceId eq;
    std::optional<PaintEq> was[2];
    Split(EqMode mode, uint32_t without, size_t gone = 2) {
      eq = test_blocks::addModule(store, track, "eq");
      paint(track, eq, 8.0, 300.0, 900.0, -9.0);
      paint(track, eq, 8.0, 5000.0, 5000.0, 6.0);  // (a boost: with the same sign too the two would read as one stroke)
      paint(track, eq, 24.0, 2000.0, 2000.0, 6.0, {-40.0});
      step(ops::setEqMode(doc(), store.ids(), eq, mode));
      for (size_t i = 0; without < 2 && i < gone; ++i) {
        const PaintEq side = *paintEqSide(doc(), eq, without);
        const auto b = std::find_if(side.bands.begin(), side.bands.end(), [](const PaintBand& x) { return x.strokes; });
        REQUIRE(b != side.bands.end());
        step(ops::removeBand(doc(), store.ids(), b->id));
      }
      for (uint32_t c = 0; c < 2; ++c) was[c] = paintEqSide(doc(), eq, c);
    }
    EqMode mode() const { return static_cast<EqMode>(std::lround(valueBlockUnits(*findDevice(doc(), eqInfo(doc(), eq)->mode).device))); }
    std::string swap(BlockSet with) {
      std::string also;
      const ops::Edit e = step(ops::swapModule(doc(), store.ids(), eq, std::move(with), &also));
      CHECK(e.batch().label == "Hot-Swap Preset");
      return also;
    }
    // The painted bands of a side, or the others: what they do (PaintEq's ==).
    static PaintEq only(const PaintEq& e, bool strokes) {
      PaintEq out;
      for (const PaintBand& b : e.bands)
        if (b.strokes == strokes) out.bands.push_back(b);
      return out;
    }
    PaintEq strokes(uint32_t c) const { return only(*paintEqSide(doc(), eq, c), true); }
    PaintEq own(uint32_t c) const { return only(*paintEqSide(doc(), eq, c), false); }
  };
  const auto fifths = [](const PaintEq& e) { return std::count_if(e.bands.begin(), e.bands.end(), [](const PaintBand& b) { return b.gain.at(0.0) > 4.9; }); };
  for (const EqMode mode : {EqMode::LeftRight, EqMode::MidSide})
    for (const uint32_t without : {0u, 1u})
      for (const size_t gone : {size_t{1}, size_t{3}}) {  // (3: that side has none left)
        CAPTURE(static_cast<int>(mode));
        CAPTURE(without);
        CAPTURE(gone);
        Split s(mode, without, gone);
        REQUIRE(Split::only(*s.was[without], true).bands.size() == 3 - gone);
        const std::string also = s.swap(preset(EqMode::Stereo));
        CHECK(also == std::string("The EQ stays in ") + (mode == EqMode::LeftRight ? "L/R" : "M/S") + ", with the preset on both sides: the painted strokes differ between them.");
        CHECK(s.mode() == mode);
        for (uint32_t c = 0; c < 2; ++c) {
          CHECK(s.strokes(c) == Split::only(*s.was[c], true));
          CHECK(s.own(c).bands.size() == 5);
          CHECK(fifths(s.own(c)) == 1);
        }
        CHECK(s.own(0) == s.own(1));
        // Once more, now with one in the EQ's own mode: nothing to say.
        CHECK(s.swap(preset(mode, true)).empty());
        CHECK(fifths(s.own(0)) == 0);
        CHECK(fifths(s.own(1)) == 1);
        for (uint32_t c = 0; c < 2; ++c) CHECK(s.strokes(c) == Split::only(*s.was[c], true));
      }
  // The same on both sides: in Stereo they do the same, once.
  Split same(EqMode::LeftRight, 2);
  CHECK(same.swap(preset(EqMode::Stereo)).empty());
  CHECK(same.mode() == EqMode::Stereo);
  CHECK(same.strokes(0) == Split::only(*same.was[0], true));
  CHECK(eqInfo(same.doc(), same.eq)->bands[1].empty());
  // A preset in Stereo that has bands on its second side, from when it was split: nobody hears them, nor after this.
  const BlockSet stale = [] {
    Song o;
    const DeviceId from = test_blocks::addModule(o.store, o.track, "eq");
    o.step(ops::setEqMode(o.doc(), o.store.ids(), from, EqMode::LeftRight));
    o.step(ops::addBand(o.doc(), o.store.ids(), from, 1, 4, 3000.0, 12.0));
    o.step(ops::setEqMode(o.doc(), o.store.ids(), from, EqMode::Stereo));
    return ops::presetBlocks(o.doc(), o.copy(from))->blocks;
  }();
  Split left(EqMode::LeftRight, 1);
  CHECK_FALSE(left.swap(stale).empty());
  CHECK(left.own(0) == left.own(1));
  CHECK(fifths(left.own(1)) == 0);
  // In the other split mode: with the same on both sides it is laid as one in Stereo is …
  Split alike(EqMode::LeftRight, 1);
  CHECK(alike.swap(preset(EqMode::MidSide)).starts_with("The EQ stays in L/R"));
  CHECK(alike.mode() == EqMode::LeftRight);
  for (uint32_t c = 0; c < 2; ++c) CHECK(alike.strokes(c) == Split::only(*alike.was[c], true));
  // … with sides that differ too no EQ does both: said, with how many are left out.
  Split lost(EqMode::LeftRight, 0, 2);
  CHECK(lost.swap(preset(EqMode::MidSide, true)) == "The EQ is in M/S now, its strokes were painted in L/R: those of L act on both sides, 3 of R were left out.");
  CHECK(lost.mode() == EqMode::MidSide);
  for (uint32_t c = 0; c < 2; ++c) CHECK(lost.strokes(c) == Split::only(*lost.was[0], true));
  Split right(EqMode::MidSide, 0, 3);
  CHECK(right.swap(preset(EqMode::LeftRight, true)) == "The EQ is in L/R now, its strokes were painted in M/S: those of S act on both sides.");
  for (uint32_t c = 0; c < 2; ++c) CHECK(right.strokes(c) == Split::only(*right.was[1], true));
}

TEST_CASE("eq presets: a preset put in an EQ leaves its strokes in the song, and its bands to themselves") {
  Song other;  // the preset: a fifth band of the user's, 700 Hz, +5 dB
  const DeviceId from = test_blocks::addModule(other.store, other.track, "eq");
  other.step(ops::addBand(other.doc(), other.store.ids(), from, 0, 4, 700.0, 5.0));
  const auto preset = [&] { return ops::presetBlocks(other.doc(), other.copy(from))->blocks; };
  Song s;
  const DeviceId eq = test_blocks::addModule(s.store, s.track, "eq");
  s.paint(s.track, eq, 8.0, 300.0, 900.0, -9.0);
  s.paint(s.track, eq, 8.0, 5000.0, 5000.0, -6.0, {-40.0});
  const std::vector<PaintedStroke> was = paintedStrokes(one(s.doc(), s.track, eq));
  const size_t lanes = findTrackPtr(s.doc(), s.track)->lanes.size();
  const auto check = [&](uint32_t chains) {
    const EqInfo e = *eqInfo(s.doc(), eq);
    for (uint32_t c = 0; c < chains; ++c) {
      size_t painted = 0, own = 0;
      for (const BandInfo& b : e.bands[c]) {
        const Device& g = *findDevice(s.doc(), b.group).device;
        const bool marked = g.setting(kBandStrokesSetting) != nullptr;
        marked ? ++painted : ++own;
        bool lane = false;
        for (const LanePtr& l : findTrackPtr(s.doc(), s.track)->lanes) lane = lane || l->param == ParamRef::device(b.gain, kValueParam);
        CHECK(lane == marked);
        if (!marked && valueBlockUnits(*findDevice(s.doc(), b.gain).device) > 4.9) CHECK(valueBlockUnits(*findDevice(s.doc(), b.frequency).device) == doctest::Approx(700.0));
        if (marked && b.isDynamic) {
          const auto& wires = wiresOf(s.doc());
          CHECK(std::count_if(wires.begin(), wires.end(), [&](const Wire& w) { return w.to == b.listen && w.param == kMainPort && !w.normal; }) == 1);
        }
      }
      CHECK(painted == 2);
      CHECK(own == 5);
    }
    CHECK(findTrackPtr(s.doc(), s.track)->lanes.size() == lanes * chains);
  };
  const ops::Edit e = s.step(ops::swapModule(s.doc(), s.store.ids(), eq, preset()));
  CHECK(e.batch().label == "Hot-Swap Preset");
  check(1);
  const std::vector<PaintedStroke> is = paintedStrokes(one(s.doc(), s.track, eq));
  REQUIRE(is.size() == was.size());
  for (size_t i = 0; i < is.size(); ++i) {
    CHECK(is[i].from == was[i].from);
    CHECK(is[i].to == was[i].to);
    CHECK(is[i].db() == was[i].db());
    CHECK(is[i].threshold() == was[i].threshold());
  }
  // Again, and with a preset of an EQ in M/S: the strokes are in both of its chains.
  s.step(ops::swapModule(s.doc(), s.store.ids(), eq, preset()));
  check(1);
  other.step(ops::setEqMode(other.doc(), other.store.ids(), from, EqMode::MidSide));
  s.step(ops::swapModule(s.doc(), s.store.ids(), eq, preset()));
  check(2);
  // Reset to Default is the EQ as a new one is.
  s.step(ops::resetModule(s.doc(), s.store.ids(), eq));
  CHECK(findTrackPtr(s.doc(), s.track)->lanes.empty());
  CHECK(one(s.doc(), s.track, eq).bands.size() == 4);
}
