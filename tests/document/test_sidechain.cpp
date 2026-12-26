// DY.2 (docs/plans/DY.md "DY.2"; SPEC §8 "sidechain", §15): a cable from another track into a block's SIGNAL input is a
// sidechain (graph::WireKind::Sidechain: compensated, every channel); into a param it stays modulation. The cable
// sources a picker offers (Pre FX / Post FX per other track) and its one-step rewire (doc::ops::setCableSource), the
// Input binding through save / load.
#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/lower.h"
#include "pq/document/main_path.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "../support/blocks.h"
#include "../project_text.h"

using namespace pq::doc;
using pq::Result;
using W = pq::graph::WireKind;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// Kick (MIDI: instrument → latency 480) and Bass (MIDI: instrument → sub, a value block off the path); Pad (audio).
struct Doc {
  DocumentStore store;
  TrackId kick, bass, pad;
  DeviceId lat, sub, val;
  Doc() {
    store.setDeviceLibrary(&library());
    kick = edit(ops::createTrack(doc(), store.ids(), TrackKind::Midi, {}, "Kick")).tracks.at(0);
    bass = edit(ops::createTrack(doc(), store.ids(), TrackKind::Midi, {}, "Bass")).tracks.at(0);
    pad = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "Pad")).tracks.at(0);
    lat = test_blocks::appendAfter(store, kick, "atom:latency");
    edit(ops::setDeviceSetting(doc(), lat, "frames", 480.0));
    sub = test_blocks::appendAfter(store, bass, "atom:sub");
    val = edit(ops::addDevice(doc(), store.ids(), bass, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const size_t before = store.history().cursor();
    REQUIRE(store.dispatch(e->command).ok());
    CHECK(store.history().cursor() == before + (e->empty() ? 0u : 1u));  // one undo step
    return *e;
  }
  WireId wire(Wire ends) { return edit(ops::connect(doc(), store.ids(), std::move(ends))).wires.at(0); }
  DeviceId instrument(TrackId t) const { return mainPath(doc(), *findTrackPtr(doc(), t)).blocks.front()->id; }
  LoweredProject lowered() const {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.slotOf = [](TrackId) { return 0u; };
    auto r = lower(doc(), lo);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }
};

Wire from(DeviceId d, std::string port, DeviceId to, std::string param) {
  Wire w;
  w.from = d;
  w.port = std::move(port);
  w.to = to;
  w.param = std::move(param);
  return w;
}
Wire fromSource(TrackId t, DeviceId to, std::string param) {
  Wire w;
  w.noteSource = t;
  w.to = to;
  w.param = std::move(param);
  return w;
}

std::optional<W> kindOf(const LoweredProject& l, WireId w) {
  const std::string m = "m" + std::to_string(w.value);
  for (const pq::graph::ProjectWire& gw : l.graph.wires)
    if (gw.from.port == m && gw.to.port == m) return gw.kind;
  return std::nullopt;
}
WireStatus statusOf(const LoweredProject& l, WireId w) {
  for (const WireState& s : l.wires)
    if (s.id == w) return s.status;
  return WireStatus::Invalid;
}

}  // namespace

TEST_CASE("DY.2 lowering: a cable from another track into a signal input is a Sidechain; into a param Modulation; a "
          "track's own signal reaches another track's block") {
  Doc d;
  const WireId sc = d.wire(from(d.lat, "", d.sub, "b"));                 // into sub's input b: a sidechain
  const WireId mod = d.wire(from(d.lat, "", d.val, std::string(kValueParam)));  // into a value block's param: modulation
  const WireId own = d.wire(fromSource(d.pad, d.sub, "b"));              // Pad's own signal (Pre FX) into the same input
  const LoweredProject l = d.lowered();
  CHECK(statusOf(l, sc) == WireStatus::Lowered);
  CHECK(statusOf(l, mod) == WireStatus::Lowered);
  CHECK(statusOf(l, own) == WireStatus::Lowered);  // (was Inactive before DY.2: a track's own signal stayed on it)
  CHECK(kindOf(l, sc) == W::Sidechain);
  CHECK(kindOf(l, mod) == W::Modulation);
  CHECK(kindOf(l, own) == W::Sidechain);
  // The sidechain carries every channel: the source exports the block's whole output (no `channel` pick for it), the
  // target reads it as an inferred-width input; the param cable keeps its first channel (as before DY.2).
  size_t kickIdx = 0;
  for (size_t i = 0; i < l.trackIds.size(); ++i)
    if (l.trackIds[i] == d.kick) kickIdx = i;
  const std::string kickText = patchText(*l.patches[kickIdx]);
  CAPTURE(kickText);
  CHECK(kickText.find("export m" + std::to_string(sc.value)) != std::string::npos);
  CHECK(kickText.find("export m" + std::to_string(mod.value)) != std::string::npos);
  // A cable into the track's own block stays on the track (no graph wire).
  const WireId same = d.wire(from(d.instrument(d.bass), "", d.sub, "b"));
  CHECK_FALSE(kindOf(d.lowered(), same).has_value());
}

TEST_CASE("DY.2 cable sources: Pre / Post FX per other track (not the master, not the input's track); one undo step "
          "per pick; the current source read from the wires; save / load") {
  Doc d;
  // A value block "On" the picker sets (0 … 1).
  const DeviceId on = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.bass, std::string(kValueDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  const std::vector<ops::CableSource> src = ops::cableSources(d.doc(), d.bass);
  // Kick: Pre (its instrument's output — a MIDI track's own signal is notes) and Post (the latency block); Pad: Pre only
  // (no blocks: nothing feeds its mixer but its own signal). Not Bass, not the master.
  REQUIRE(src.size() == 3);
  CHECK(src[0].track == d.kick);
  CHECK_FALSE(src[0].post);
  CHECK(src[0].ends.from == d.instrument(d.kick));
  CHECK(src[1].track == d.kick);
  CHECK(src[1].post);
  CHECK(src[1].ends.from == d.lat);
  CHECK(src[2].track == d.pad);
  CHECK(src[2].ends.noteSource == d.pad);
  CHECK(src[2].ends.port.empty());

  const DeviceLibrary* lib = &library();
  auto pick = [&](std::optional<Wire> s) { return d.edit(ops::setCableSource(d.doc(), d.store.ids(), lib, d.sub, "b", s, on, std::string(kValueParam))); };
  auto onValue = [&] {
    const DeviceValue* v = findDevice(d.doc(), on).device->param(kValueParam);
    return v != nullptr ? v->value : -1.0;
  };
  // Kick Post FX: one step, one wire, "On" set.
  pick(src[1].ends);
  std::vector<WireId> now = ops::crossTrackWiresInto(d.doc(), lib, d.sub, "b");
  REQUIRE(now.size() == 1);
  CHECK(ops::sameSourceEnd(*findWire(d.doc(), now[0]), src[1].ends));
  CHECK(onValue() == doctest::Approx(1.0));
  // The same again: an empty edit (nothing recorded).
  CHECK(ops::setCableSource(d.doc(), d.store.ids(), lib, d.sub, "b", src[1].ends, on, std::string(kValueParam))->empty());
  // Pad Pre FX: the old wire goes in the same step.
  pick(src[2].ends);
  now = ops::crossTrackWiresInto(d.doc(), lib, d.sub, "b");
  REQUIRE(now.size() == 1);
  CHECK(findWire(d.doc(), now[0])->noteSource == d.pad);
  // A cable drawn by hand from another track is a cross-track wire into the input too; None removes every one.
  d.wire(from(d.lat, "", d.sub, "b"));
  CHECK(ops::crossTrackWiresInto(d.doc(), lib, d.sub, "b").size() == 2);
  // (its own track, off the chain: not a source — BR21.G: an earlier block of its chain, the instrument, would be)
  const WireId keep = d.wire(from(d.val, "", d.sub, "b"));
  pick(std::nullopt);
  CHECK(ops::crossTrackWiresInto(d.doc(), lib, d.sub, "b").empty());
  CHECK(findWire(d.doc(), keep) != nullptr);
  CHECK(onValue() == doctest::Approx(0.0));
  REQUIRE(d.store.undo());
  CHECK(ops::crossTrackWiresInto(d.doc(), lib, d.sub, "b").size() == 2);
  // Refused: a source on the input's own track that is no earlier point of its chain (BR21.G: an off-path block); the
  // instrument before it is one.
  Wire mine;
  mine.from = d.val;
  CHECK_FALSE(ops::setCableSource(d.doc(), d.store.ids(), lib, d.sub, "b", mine).ok());
  mine.from = d.instrument(d.bass);
  CHECK(ops::setCableSource(d.doc(), d.store.ids(), lib, d.sub, "b", mine).ok());

  // Save / load: the wires and a panel's Input binding round-trip.
  const DeviceId g = d.edit(ops::addDevice(d.doc(), d.store.ids(), d.bass, std::string(kGroupDevice), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  d.edit(ops::setDeviceGroup(d.doc(), d.store.ids(), lib, on, g));
  pick(src[0].ends);
  PanelElement e;
  e.kind = "cablesource";
  e.w = 120, e.h = 30;
  e.bindings = {inputBinding(g), controlBinding(on, std::string(kValueParam))};
  d.edit(ops::addPanelElements(d.doc(), g, {e}));
  d.edit(ops::setCableSource(d.doc(), d.store.ids(), lib, g, "", src[1].ends, on, std::string(kValueParam)));
  REQUIRE(ops::crossTrackWiresInto(d.doc(), lib, g, "").size() == 1);
  auto text = pq::test::spaced(serializeProject(d.doc()));
  REQUIRE(text.ok());
  CHECK(text->find("\"kind\": \"input\"") != std::string::npos);
  auto back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == d.doc());
  const Panel* p = findDevice(*back->project, g).device->panel.get();
  REQUIRE(p != nullptr);
  REQUIRE(p->elements.size() == 1);
  CHECK(p->elements[0].bindings.at(0) == inputBinding(g));
}

// BR21.G (ticket 2026-12-21_08-20-42): a lone track sidechains from its own chain — the picker offers the chain's earlier
// points (its Pre and every path block before the one holding the input), a pick is a forward wire of the track (lowered
// like any in-track wire: no graph wire, no compensation); a block after it is refused; a cable drawn onto the
// sidechain input (ops::connect: the circuit's drag onto its jack) switches the picker's On on in the same step.
TEST_CASE("BR21.G cable sources: the earlier points of the input's own chain; a forward wire; a drawn cable switches On on") {
  DocumentStore store;
  store.setDeviceLibrary(&library());
  auto edit = [&](const Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  };
  const TrackId t = edit(ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Lone")).tracks.at(0);
  const DeviceId util = test_blocks::addModule(store, t, "utility");
  const DeviceId comp = test_blocks::addModule(store, t, "compressor");
  const DeviceId after = test_blocks::addModule(store, t, "utility");
  const Project& p0 = *store.current();
  const MainPath path = mainPath(p0, *findTrackPtr(p0, t));
  REQUIRE(path.blocks.size() == 4);  // instrument, Utility, Compressor, Utility
  CHECK(path.blocks[1]->id == util);
  CHECK(path.blocks[2]->id == comp);
  DeviceId scGroup, on;
  for (const Device* x : groupMembers(findTrackPtr(p0, t)->devices, comp)) {
    if (x->name == "Sidechain" && isGroupDevice(*x)) scGroup = x->id;
    if (x->name == "Sidechain" && isValueDevice(*x)) on = x->id;
  }
  REQUIRE(scGroup.valid());
  REQUIRE(on.valid());
  // The panel's sidechain jack: an Input binding on the Sidechain group, always shown (on the fold's header).
  bool jack = false;
  for (const PanelElement& e : findDevice(p0, comp).device->panel->elements)
    if (e.kind == "jack" && e.binding(0) != nullptr && e.binding(0)->kind == BindingKind::Input && e.binding(0)->device == scGroup) jack = true;
  CHECK(jack);
  // Own-chain sources first: Pre (the instrument's output) and the Utility — not the Compressor, not the Utility after it.
  const std::vector<ops::CableSource> src = ops::cableSources(*store.current(), t, scGroup);
  std::vector<const ops::CableSource*> own;
  for (const ops::CableSource& s : src)
    if (s.own) own.push_back(&s);
  REQUIRE(own.size() == 2);
  CHECK(src[0].own);
  CHECK_FALSE(own[0]->block.valid());
  CHECK(own[0]->ends.from == path.blocks[0]->id);
  CHECK(own[1]->block == util);
  CHECK(ops::cableSources(*store.current(), t).empty());  // (without a target: other tracks only — there are none)
  // Picking the Utility: one wire from it into the Sidechain group, On set; read back as the one source.
  edit(ops::setCableSource(*store.current(), store.ids(), &library(), scGroup, std::string(kMainPort), own[1]->ends, on,
                           std::string(kValueParam)));
  const std::vector<WireId> now = ops::crossTrackWiresInto(*store.current(), &library(), scGroup, std::string(kMainPort));
  REQUIRE(now.size() == 1);
  CHECK(findWire(*store.current(), now[0])->from == util);
  CHECK(findDevice(*store.current(), on).device->param(kValueParam)->value == 1.0);
  // A forward wire of the track: lowered, no cross-track graph wire.
  {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.slotOf = [](TrackId) { return 0u; };
    auto l = lower(*store.current(), lo);
    REQUIRE(l.ok());
    CHECK(statusOf(*l, now[0]) == WireStatus::Lowered);
    CHECK_FALSE(kindOf(*l, now[0]).has_value());
  }
  // A block after the Compressor is no cable source of it.
  CHECK_FALSE(ops::setCableSource(*store.current(), store.ids(), &library(), scGroup, std::string(kMainPort),
                                  from(after, "", DeviceId{}, ""), on, std::string(kValueParam))
                  .ok());
  // None: the wire goes, On off.
  edit(ops::setCableSource(*store.current(), store.ids(), &library(), scGroup, std::string(kMainPort), std::nullopt, on,
                           std::string(kValueParam)));
  CHECK(ops::crossTrackWiresInto(*store.current(), &library(), scGroup, std::string(kMainPort)).empty());
  CHECK(findDevice(*store.current(), on).device->param(kValueParam)->value == 0.0);
  // A cable drawn onto the sidechain input (the jack): On switches on in the same step.
  const size_t h0 = store.history().cursor();
  edit(ops::connect(*store.current(), store.ids(), from(util, "", scGroup, "")));
  CHECK(store.history().cursor() == h0 + 1);
  CHECK(findDevice(*store.current(), on).device->param(kValueParam)->value == 1.0);
}

// BR21.G2: the Sidechain switch follows its cables — the last cable-source wire gone (deleted, or with its source block)
// turns it off in the same command; one undo step brings both back; an edit touching none of them leaves it alone.
TEST_CASE("BR21.G2 the sidechain switch follows its cables: off when the last goes (deleted, or its source block deleted)") {
  DocumentStore store;
  store.setDeviceLibrary(&library());
  auto edit = [&](const Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  };
  const TrackId t = edit(ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Lone")).tracks.at(0);
  const DeviceId util = test_blocks::addModule(store, t, "utility");
  const DeviceId comp = test_blocks::addModule(store, t, "compressor");
  DeviceId scGroup, on;
  for (const Device* x : groupMembers(findTrackPtr(*store.current(), t)->devices, comp)) {
    if (x->name == "Sidechain" && isGroupDevice(*x)) scGroup = x->id;
    if (x->name == "Sidechain" && isValueDevice(*x)) on = x->id;
  }
  auto onValue = [&] {
    const DeviceValue* v = findDevice(*store.current(), on).device->param(kValueParam);
    return v != nullptr ? v->value : 0.0;
  };
  const WireId w = edit(ops::connect(*store.current(), store.ids(), from(util, "", scGroup, ""))).wires.at(0);
  CHECK(onValue() == 1.0);
  // Deleted by hand: off, one step; undo: both back.
  const size_t h0 = store.history().cursor();
  edit(ops::deleteWires(*store.current(), std::vector<WireId>{w}));
  CHECK(store.history().cursor() == h0 + 1);
  CHECK(onValue() == 0.0);
  REQUIRE(store.undo());
  CHECK(findWire(*store.current(), w) != nullptr);
  CHECK(onValue() == 1.0);
  // Switched off by hand while the cable stays; an unrelated cable edit leaves it off.
  REQUIRE(store.dispatch(SetDeviceParam{on, std::string(kValueParam), 0.0}).ok());
  edit(ops::connect(*store.current(), store.ids(),
                    from(util, "", test_blocks::member(*store.current(), comp, "Threshold"), std::string(kValueParam))));
  CHECK(onValue() == 0.0);
  REQUIRE(store.dispatch(SetDeviceParam{on, std::string(kValueParam), 1.0}).ok());
  // The source block deleted: its wire goes, and the switch with it.
  edit(ops::deleteDevices(*store.current(), std::vector<DeviceId>{util}));
  CHECK(findWire(*store.current(), w) == nullptr);
  CHECK(onValue() == 0.0);
}

// IS.9: the cable sources of many inputs are read in one pass over the cables. The oracle: one input after the other, by the definition.
TEST_CASE("IS.9 cable sources of many inputs: the same as one by one; a command reads the cables twice, however many pickers there are") {
  Doc d;
  const DeviceId util = test_blocks::addModule(d.store, d.bass, "utility");
  const DeviceId comp = test_blocks::addModule(d.store, d.bass, "compressor");
  const DeviceId late = test_blocks::addModule(d.store, d.bass, "utility");
  const auto sidechain = [&](DeviceId module) {  // its picker's input and switch
    std::pair<DeviceId, DeviceId> r;
    for (const Device* x : groupMembers(findDevice(d.doc(), module).track->devices, module)) {
      if (x->name == "Sidechain" && isGroupDevice(*x)) r.first = x->id;
      if (x->name == "Sidechain" && isValueDevice(*x)) r.second = x->id;
    }
    REQUIRE((r.first.valid() && r.second.valid()));
    return r;
  };
  const auto [input, on] = sidechain(comp);
  // From another track, from its own chain, from its own track off the chain and after it, a track's own signal, into a named port.
  d.wire(from(d.lat, "", input, ""));
  d.wire(from(util, "", input, ""));
  d.wire(from(d.val, "", input, ""));
  d.wire(fromSource(d.pad, input, ""));
  d.wire(fromSource(d.pad, d.sub, "b"));
  d.wire(from(d.instrument(d.bass), "", d.sub, "b"));
  d.wire(from(d.lat, "", d.val, std::string(kValueParam)));
  const auto byDefinition = [&](const Project& p, DeviceId block, std::string_view param) {
    std::vector<WireId> out;
    const Track* own = findDevice(p, block).track;
    if (own == nullptr) return out;
    const std::vector<ops::CableSource> all = ops::cableSources(p, own->id, block);
    for (const Wire& w : wiresOf(p)) {
      if (w.toMixer() || w.to != block) continue;
      Wire named;
      named.to = block;
      named.param = std::string(param);
      if (w.param != param && w.param != canonicalWire(p, named, &library()).param) continue;
      const Track* t = ops::sourceTrackOf(p, w);
      if (t == nullptr) continue;
      if (t != own || std::any_of(all.begin(), all.end(), [&](const ops::CableSource& x) { return x.own && ops::sameSourceEnd(w, x.ends); }))
        out.push_back(w.id);
    }
    return out;
  };
  // Every block with every name a cable has, a block twice, one that is not there and no block at all.
  const auto compare = [&](const Project& p) {
    std::vector<std::string> names{"", "a", "b", "in", "x", std::string(kValueParam)};
    std::vector<ops::CableInput> inputs;
    forEachTrack(p, [&](const Track& t, const Track*) {
      for (const DevicePtr& x : t.devices)
        for (const std::string& n : names) inputs.push_back({x->id, n});
    });
    std::reverse(inputs.begin(), inputs.end());
    inputs.push_back(inputs.front());
    inputs.push_back({DeviceId{999999}, names[0]});
    inputs.push_back({DeviceId{}, names[0]});
    const auto got = ops::crossTrackWiresInto(p, &library(), inputs);
    REQUIRE(got.size() == inputs.size());
    size_t some = 0;
    for (size_t i = 0; i < inputs.size(); ++i) {
      CAPTURE(inputs[i].block.value);
      CAPTURE(inputs[i].param);
      CHECK(got[i] == byDefinition(p, inputs[i].block, inputs[i].param));
      CHECK(got[i] == ops::crossTrackWiresInto(p, &library(), inputs[i].block, inputs[i].param));
      some += got[i].empty() ? 0 : 1;
    }
    return some;
  };
  CHECK(ops::crossTrackWiresInto(d.doc(), &library(), input, "").size() == 3);  // (not the value block's)
  CHECK(compare(d.doc()) >= 2);
  d.edit(ops::deleteDevices(d.doc(), std::vector<DeviceId>{d.lat}));
  CHECK(compare(d.doc()) >= 2);
  CHECK(ops::crossTrackWiresInto(Project{}, &library(), std::vector<ops::CableInput>{{input, ""}}) == std::vector<std::vector<WireId>>(1));
  // What a command reads: with one picker and with nine.
  const auto cost = [&] {
    const uint64_t before = ops::cableSourceReads();
    const size_t cables = wiresOf(d.doc()).size();
    const WireId w = d.wire(from(d.instrument(d.kick), "", late, ""));
    CHECK(ops::cableSourceReads() - before == cables + wiresOf(d.doc()).size());
    d.edit(ops::deleteWires(d.doc(), std::vector<WireId>{w}));
  };
  cost();
  std::vector<std::pair<DeviceId, DeviceId>> more;
  for (int i = 0; i < 8; ++i) more.push_back(sidechain(test_blocks::addModule(d.store, d.pad, "compressor")));
  cost();
  // … and each switch still follows its own cables.
  const auto isOn = [&](DeviceId x) { return findDevice(d.doc(), x).device->param(kValueParam)->value == 1.0; };
  const WireId a = d.wire(from(d.instrument(d.kick), "", more[2].first, "")), b = d.wire(from(d.instrument(d.kick), "", more[5].first, ""));
  for (size_t i = 0; i < more.size(); ++i) CHECK(isOn(more[i].second) == (i == 2 || i == 5));
  d.edit(ops::deleteWires(d.doc(), std::vector<WireId>{a}));
  for (size_t i = 0; i < more.size(); ++i) CHECK(isOn(more[i].second) == (i == 5));
  d.edit(ops::deleteWires(d.doc(), std::vector<WireId>{b}));
  for (size_t i = 0; i < more.size(); ++i) CHECK_FALSE(isOn(more[i].second));
  (void)on;
}
