// FD.6 (docs/plans/FD.md "FD.6"; pq/document/modules.h "the Reverb", edit_ops.h "FD.6"):
//   blocks     the Reverb of every preset and N: the catalogue entry, its modules (Lanes, Diffusion, Scatter, Phases, the
//              Tank, the Damping shelf, the Mix Matrix, Merge), the six knobs with the preset's values, settings, face;
//              pasted on a track it lowers with every cable live
//   sub-block  the loop is cut at the Tank and runs on run-time bounds (graph/schedule.h: Size goes to 0, an ordinary Size
//              still runs whole blocks), for every preset and N — also with a cable on Size and on Mod
//   sleep      compiled, the loop's region and the input path sleep in silence; only the Mod LFO's own region runs on
//   presets    setReverb: one undo step (save / load round trip), the six knobs keep their ids and cables, a preset
//              change sets five of them and leaves Mix, an N change leaves them all; setLaneCount on a Reverb; refusals
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/dsp/atoms.h"
#include "pq/engine/project_compile.h"
#include "pq/graph/schedule.h"

using namespace pq::doc;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

constexpr uint32_t kAsked = 1;  // Doc::loopsAsked

struct Doc {
  DocumentStore store;
  TrackId track;
  explicit Doc(TrackKind kind = TrackKind::Audio) { track = edit(ops::createTrack(doc(), store.ids(), kind, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return *e;
  }
  // `e` as one undo step: undo gives back the project before, redo the one after, which saves and loads as itself.
  ops::Edit step(const pq::Result<ops::Edit>& e) {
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
    pq::Result<std::string> text = serializeProject(doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
    return *e;
  }
  const Device& dev(DeviceId d) const { return *findDevice(doc(), d).device; }
  bool has(DeviceId d) const { return findDevice(doc(), d).device != nullptr; }
  // A Reverb on the track's main path.
  DeviceId reverb(ReverbPreset preset, uint32_t lanes) {
    IdSource local;
    ReverbOptions o;
    o.preset = preset;
    o.lanes = lanes;
    const DeviceId g = edit(ops::pasteBlocks(doc(), store.ids(), track, reverbBlocks(local, o))).devices.at(0);
    edit(ops::insertOnPath(doc(), store.ids(), g, 0));
    return g;
  }
  ReverbInfo info(DeviceId g) const {
    const std::optional<ReverbInfo> m = reverbInfo(doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  double units(DeviceId valueBlock) const { return valueBlockUnits(dev(valueBlock)); }
  DeviceId atom(std::string_view name) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::string(kAtomDevicePrefix) + std::string(name), DeviceKind::AudioEffect,
                               ops::kOffPath))
        .devices.at(0);
  }
  WireId wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    Wire w;
    w.id = store.ids().wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    const pq::Status st = store.dispatch(AddWire{w});
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return w.id;
  }
  // The direct members of `g` named `name`.
  std::vector<const Device*> named(DeviceId g, std::string_view name) const {
    std::vector<const Device*> out;
    for (const Device* d : groupMembers(findDevice(doc(), g).track->devices, g))
      if (d->group == g && d->name == name) out.push_back(d);
    return out;
  }
  LoweredProject lowered() const {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.slotOf = [](TrackId) { return 0u; };
    lo.clipSlotOf = [](TrackId) { return 0u; };
    auto low = lower(doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    return std::move(*low);
  }
  // Per Loop region of the project as compiled: whether its frames per iteration are asked at run time (its Tank's taps).
  std::vector<uint32_t> loopsAsked() const {
    const LoweredProject low = lowered();
    pq::engine::ProjectCompileOptions co;
    co.sampleRate = 48000.0;
    co.maxBlockFrames = 1024;
    pq::engine::ProjectCompiler compiler(co);
    auto build = compiler.build(low.graph);
    REQUIRE_MESSAGE(build.ok(), (build.ok() ? std::string() : build.error().message));
    std::vector<uint32_t> subs;
    for (uint32_t u = 0; u < compiler.numUnits(); ++u)
      for (const pq::graph::Region& r : compiler.unit(u).schedule->regions)
        if (r.kind == pq::graph::RegionKind::Loop) subs.push_back(r.numBounds > 0 ? kAsked : 0u);
    return subs;
  }
  void checkWiresLive() const {
    for (const WireState& s : wireStates(doc(), library())) {
      CAPTURE(s.id.value);
      CHECK((s.status == WireStatus::Lowered || s.status == WireStatus::Delayed));
    }
  }
};

constexpr ReverbPreset kPresets[] = {ReverbPreset::Room, ReverbPreset::Hall, ReverbPreset::Plate};

}  // namespace

TEST_CASE("FD.6 Reverb: the catalogue entry, the modules of every preset and N, the knobs, settings, face") {
  const ModuleInfo* m = findModule("reverb");
  REQUIRE(m != nullptr);
  CHECK(m->kind == ModuleKind::Reverb);
  CHECK(m->name == "Reverb");
  CHECK(findModule("Reverb") == m);
  {
    // The catalogue's default: the Hall, 8 lanes.
    Doc d;
    const DeviceId g = test_blocks::addModule(d.store, d.track, "reverb", 0);
    const ReverbInfo info = d.info(g);
    CHECK(info.preset == ReverbPreset::Hall);
    CHECK(info.lanes == 8);
    CHECK(info.complete);
    d.checkWiresLive();
  }
  for (const ReverbPreset preset : kPresets)
    for (const uint32_t lanes : {4u, 8u, 16u}) {
      CAPTURE(static_cast<int>(preset));
      CAPTURE(lanes);
      const ReverbPresetValues& pv = reverbPreset(preset);
      Doc d;
      const DeviceId g = d.reverb(preset, lanes);
      const ReverbInfo info = d.info(g);
      REQUIRE(info.complete);
      CHECK(info.preset == preset);
      CHECK(info.lanes == lanes);
      CHECK(d.dev(g).name == "Reverb");
      // The knobs hold the preset's values, in their units.
      const ReverbRoles& r = info.roles;
      CHECK(d.units(r.size) == doctest::Approx(pv.size));
      CHECK(d.units(r.decay) == doctest::Approx(pv.decay));
      CHECK(d.units(r.damp) == doctest::Approx(pv.damp));
      CHECK(d.units(r.mod) == doctest::Approx(pv.mod));
      CHECK(d.units(r.predelay) == doctest::Approx(pv.predelay).epsilon(1e-6));
      CHECK(d.units(r.mix) == doctest::Approx(pv.mix));
      CHECK(d.units(r.modRate) == doctest::Approx(pv.modHz));
      CHECK(d.units(r.modSpread) == doctest::Approx(1.0));
      CHECK(d.units(r.dampFreq) == doctest::Approx(pv.dampHz));
      // Every time starts at 0.
      for (const ReverbRole role : {ReverbRole::Size, ReverbRole::Mod, ReverbRole::Predelay}) CHECK(pq::dsp::evalCurve(reverbCurve(role), 0.0) == 0.0);
      CHECK(d.dev(r.size).name == "Size");
      CHECK(d.dev(r.decay).name == "Decay");
      // The modules the opened group shows, each of this N.
      const char* groups[] = {"Lanes", "Diffusion", "Scatter", "Phases", "Matrix", "Merge"};
      for (const char* name : groups) {
        CAPTURE(name);
        const std::vector<const Device*> found = d.named(g, name);
        REQUIRE(found.size() == 1);
        CHECK(isGroupDevice(*found[0]));
        REQUIRE(found[0]->setting(kLaneCountSetting) != nullptr);
        CHECK(found[0]->setting(kLaneCountSetting)->value == lanes);
        CHECK(found[0]->hasPanel());
      }
      const std::optional<MatrixInfo> diffusion = matrixInfo(d.doc(), d.named(g, "Diffusion")[0]->id);
      const std::optional<MatrixInfo> loop = matrixInfo(d.doc(), d.named(g, "Matrix")[0]->id);
      REQUIRE(diffusion.has_value());
      REQUIRE(loop.has_value());
      CHECK(diffusion->complete);
      CHECK(diffusion->stages == pv.diffusionStages);
      CHECK(d.units(diffusion->roles.smear) == doctest::Approx(reverbMatrixSmear(pv.diffusionSmear, lanes)));
      CHECK(d.units(diffusion->roles.guard) == 0.0);  // not in the loop: no guard
      CHECK(loop->complete);
      CHECK(loop->stages == 2);
      CHECK(d.units(loop->roles.smear) == doctest::Approx(reverbMatrixSmear(pv.loopSmear, lanes)));
      CHECK(d.units(loop->roles.guard) == 1.0);
      const std::optional<SpreadInfo> scatter = spreadInfo(d.doc(), d.named(g, "Scatter")[0]->id);
      REQUIRE(scatter.has_value());
      CHECK(scatter->shape == SpreadShape::Scatter);
      CHECK(d.units(scatter->roles.min) == doctest::Approx(1.0));
      CHECK(d.units(scatter->roles.max) == doctest::Approx(pv.ratio));
      const std::optional<SpreadInfo> phases = spreadInfo(d.doc(), d.named(g, "Phases")[0]->id);
      REQUIRE(phases.has_value());
      CHECK(phases->shape == SpreadShape::Random);
      CHECK(phases->seed == pv.phaseSeed);
      // One delay line and one shelf on the lane cable, the predelay (BR21.B: the dry / wet is the strip's Mix: no gain_add).
      std::map<std::string, uint32_t> atoms;
      for (const Device* x : groupMembers(findDevice(d.doc(), g).track->devices, g))
        if (x->group == g && isAtomDevice(*x)) ++atoms[std::string(atomDeviceName(*x))];
      CHECK(atoms["delay_cubic"] == 1);
      CHECK(atoms["svf"] == 3);  // the shelf, the input's Low Cut and High Cut
      CHECK(atoms["delay_fade"] == 1);
      CHECK(atoms["gain_add"] == 0);
      CHECK(atoms["phasor"] == 1);
      CHECK(atoms["sine"] == 1);
      CHECK(atoms["exp"] == 2);
      CHECK(atoms["floor"] == 1);
      CHECK(atoms["max"] == 2);
      REQUIRE(d.named(g, "Tank").size() == 1);
      REQUIRE(d.named(g, "Tank")[0]->setting("max") != nullptr);
      CHECK(d.named(g, "Tank")[0]->setting("max")->value >= kReverbSizeMax * kReverbRatioMax + kReverbModMax);
      REQUIRE(d.named(g, "Damping").size() == 1);
      REQUIRE(d.named(g, "Damping")[0]->setting("mode") != nullptr);
      CHECK(d.named(g, "Damping")[0]->setting("mode")->value == 6.0);
      // The face: bound to what is inside.
      const Device& gd = d.dev(g);
      REQUIRE(gd.hasPanel());
      CHECK(gd.panel->width == 332.0f);
      CHECK(bindingsProblem(findTrackPtr(d.doc(), d.track)->devices, g, *gd.panel) == "");
      uint32_t knobs = 0, chips = 0;
      for (const PanelElement& e : gd.panel->elements) {
        if (e.kind == "knob") ++knobs;
        if (e.kind == "reverbpreset" || e.kind == "lanecount") ++chips;
      }
      CHECK(knobs == 10);  // (BR21.B: Mix is the strip's)
      CHECK(chips == 2);
      // On the track's path every cable lowers, and no lane cable reaches the mixer.
      d.checkWiresLive();
      (void)d.lowered();
    }
}

TEST_CASE("FD.6 Reverb: the loop runs on run-time bounds, whatever drives Size and Mod") {
  for (const ReverbPreset preset : kPresets)
    for (const uint32_t lanes : {8u, 16u}) {
      CAPTURE(static_cast<int>(preset));
      CAPTURE(lanes);
      Doc d;
      (void)d.reverb(preset, lanes);
      const std::vector<uint32_t> subs = d.loopsAsked();
      REQUIRE(subs.size() == 1);  // one loop: the stage delays, the shelf and the gains are fused inside it
      CHECK(subs.front() == kAsked);
    }
  // A cable on Size and one on Mod: the controls are driven (no compile-time range), the taps are still asked.
  Doc d;
  const DeviceId g = d.reverb(ReverbPreset::Hall, 8);
  const ReverbRoles r = d.info(g).roles;
  const DeviceId lfo = d.atom("sine_hz");
  for (const DeviceId knob : {r.size, r.mod}) (void)d.wire(lfo, "out", knob, kValueParam);
  d.checkWiresLive();
  const std::vector<uint32_t> subs = d.loopsAsked();
  REQUIRE(subs.size() == 1);
  CHECK(subs.front() == kAsked);
}

TEST_CASE("FD.6 Reverb: in silence everything sleeps, the Mod LFO in a region and a segment of its own (CP.7)") {
  // On an audio track and behind an instrument on a MIDI track (there the LFO is in an earlier stage anyway).
  for (const TrackKind kind : {TrackKind::Audio, TrackKind::Midi})
    for (const ReverbPreset preset : kPresets) {
      CAPTURE(static_cast<int>(kind));
      CAPTURE(static_cast<int>(preset));
      Doc d(kind);
      ReverbRoles roles;
      if (kind == TrackKind::Audio) {
        roles = d.info(d.reverb(preset, 8)).roles;
      } else {
        const DeviceId g = test_blocks::addModule(d.store, d.track, "reverb");
        ops::ReverbChange c;
        c.preset = preset;
        d.edit(ops::setReverb(d.doc(), d.store.ids(), g, c));
        roles = d.info(g).roles;
      }
      const LoweredProject low = d.lowered();
      pq::engine::ProjectCompileOptions co;
      co.sampleRate = 48000.0;
      co.maxBlockFrames = 1024;
      pq::engine::ProjectCompiler compiler(co);
      auto build = compiler.build(low.graph);
      REQUIRE_MESSAGE(build.ok(), (build.ok() ? std::string() : build.error().message));
      uint32_t reverbLoops = 0, lfoRegions = 0;
      for (uint32_t u = 0; u < compiler.numUnits(); ++u) {
        const pq::graph::Schedule& s = *compiler.unit(u).schedule;
        CHECK(s.sleep.dormantCapable);
        for (size_t r = 0; r < s.regions.size(); ++r) {
          const pq::graph::Region& reg = s.regions[r];
          const bool sleeps = r < s.sleep.regions.size() && s.sleep.regions[r].segment != pq::graph::kNone;
          uint32_t phasors = 0, cubic = 0;
          for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
            if (s.ops[i].kind != pq::graph::OpKind::Kernel) continue;
            phasors += s.ops[i].kernel == pq::dsp::Atom::Phasor;
            cubic += s.ops[i].kernel == pq::dsp::Atom::DelayReadCubic;
          }
          if (reg.kind == pq::graph::RegionKind::Loop && cubic == 8) {
            // The Reverb's loop (the Tank's eight split reads): asleep while the input is silent and its lines are empty.
            ++reverbLoops;
            CHECK(reg.numBounds > 0);
            CHECK(sleeps);
          }
          if (reg.poly == pq::graph::Poly::Global && phasors > 0 && reg.kind == pq::graph::RegionKind::Block) {
            ++lfoRegions;
            // CP.7: a phasor's state moves in silence, but the host knows where to: it sleeps while the loop does.
            REQUIRE(sleeps);
            const pq::graph::SleepSegment& g = s.sleep.segments[s.sleep.regions[r].segment];
            CHECK(g.numSources == 0);
            CHECK(g.readBy != 0);
            CHECK_FALSE(g.voices);
          }
        }
      }
      CHECK(reverbLoops == 1);
      CHECK(lfoRegions == 1);
    }
}

TEST_CASE("FD.6 Reverb: setReverb — a preset or N is one undo step; the knobs keep their ids and cables, Mix its value") {
  Doc d;
  const DeviceId g = d.reverb(ReverbPreset::Hall, 8);
  const ReverbRoles r0 = d.info(g).roles;
  // A Mix the user set, a cable on Decay, something patched inside.
  REQUIRE(d.store.dispatch(SetDeviceParam{r0.mix, std::string(kValueParam), 0.8}).ok());
  const DeviceId lfo = d.atom("sine_hz");
  const WireId cable = d.wire(lfo, "out", r0.decay, kValueParam);
  const DeviceId extra = d.atom("tanh");
  REQUIRE(d.store.dispatch(SetDeviceGroup{extra, g}).ok());
  auto wired = [&] {
    for (const Wire& x : wiresOf(d.doc()))
      if (x.id == cable) return true;
    return false;
  };
  auto sameKnobs = [&](const ReverbRoles& r) {
    return r.size == r0.size && r.decay == r0.decay && r.damp == r0.damp && r.mod == r0.mod && r.predelay == r0.predelay && r.mix == r0.mix;
  };

  // Plate: another inside, the five room knobs at the Plate values, Mix where it was put.
  ops::ReverbChange plate;
  plate.preset = ReverbPreset::Plate;
  d.step(ops::setReverb(d.doc(), d.store.ids(), g, plate));
  {
    const ReverbInfo info = d.info(g);
    const ReverbPresetValues& pv = reverbPreset(ReverbPreset::Plate);
    CHECK(info.preset == ReverbPreset::Plate);
    CHECK(info.lanes == 8);
    REQUIRE(info.complete);
    CHECK(sameKnobs(info.roles));
    CHECK(d.units(r0.size) == doctest::Approx(pv.size));
    CHECK(d.units(r0.decay) == doctest::Approx(pv.decay));
    CHECK(d.units(r0.damp) == doctest::Approx(pv.damp));
    CHECK(d.units(r0.mod) == doctest::Approx(pv.mod));
    CHECK(d.units(r0.predelay) == doctest::Approx(pv.predelay).epsilon(1e-6));
    CHECK(d.dev(r0.mix).param(kValueParam)->value == 0.8);
    CHECK(wired());
    CHECK_FALSE(d.has(extra));  // the inside is the preset
    const std::optional<MatrixInfo> diffusion = matrixInfo(d.doc(), d.named(g, "Diffusion").at(0)->id);
    REQUIRE(diffusion.has_value());
    CHECK(d.units(diffusion->roles.smear) == doctest::Approx(reverbMatrixSmear(pv.diffusionSmear, info.lanes)));
    CHECK(bindingsProblem(findTrackPtr(d.doc(), d.track)->devices, g, *d.dev(g).panel) == "");
    d.checkWiresLive();
    CHECK(d.loopsAsked() == std::vector<uint32_t>{kAsked});
  }
  // 16 lanes (the op of the N chip): every knob stays where it is.
  REQUIRE(d.store.dispatch(SetDeviceParam{r0.size, std::string(kValueParam), 0.25}).ok());
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), g, 16));
  {
    const ReverbInfo info = d.info(g);
    CHECK(info.preset == ReverbPreset::Plate);
    CHECK(info.lanes == 16);
    CHECK(sameKnobs(info.roles));
    CHECK(d.dev(r0.size).param(kValueParam)->value == 0.25);
    CHECK(d.dev(r0.mix).param(kValueParam)->value == 0.8);
    CHECK(wired());
    for (const char* name : {"Lanes", "Diffusion", "Scatter", "Phases", "Matrix", "Merge"}) {
      REQUIRE(d.named(g, name).size() == 1);
      CHECK(d.named(g, name)[0]->setting(kLaneCountSetting)->value == 16.0);
    }
    d.checkWiresLive();
    CHECK(d.loopsAsked() == std::vector<uint32_t>{kAsked});
  }
  // The same preset again restores a hand-edited inside and moves no knob.
  const DeviceId tank = d.named(g, "Tank").at(0)->id;
  REQUIRE(d.store.dispatch(RemoveDevice{tank}).ok());
  d.step(ops::setReverb(d.doc(), d.store.ids(), g, plate));
  CHECK(d.named(g, "Tank").size() == 1);
  CHECK(d.dev(r0.size).param(kValueParam)->value == 0.25);
  // A knob that was deleted comes back with the preset.
  REQUIRE(d.store.dispatch(RemoveDevice{r0.damp}).ok());
  CHECK_FALSE(d.info(g).complete);
  ops::ReverbChange room;
  room.preset = ReverbPreset::Room;
  d.step(ops::setReverb(d.doc(), d.store.ids(), g, room));
  {
    const ReverbInfo info = d.info(g);
    REQUIRE(info.complete);
    CHECK(info.roles.size == r0.size);
    CHECK(info.roles.damp != r0.damp);
    CHECK(d.units(info.roles.damp) == doctest::Approx(reverbPreset(ReverbPreset::Room).damp));
    CHECK(bindingsProblem(findTrackPtr(d.doc(), d.track)->devices, g, *d.dev(g).panel) == "");
  }
  // Refusals.
  ops::ReverbChange bad;
  bad.lanes = 17;
  CHECK_FALSE(ops::setReverb(d.doc(), d.store.ids(), g, bad).ok());
  bad.lanes.reset();
  bad.preset = static_cast<ReverbPreset>(4);
  CHECK_FALSE(ops::setReverb(d.doc(), d.store.ids(), g, bad).ok());
  CHECK_FALSE(ops::setReverb(d.doc(), d.store.ids(), r0.size, plate).ok());
}
