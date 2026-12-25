// FZ.2: the freeze service through the playback link (pq/app/freeze_service.h; docs/plans/RB.md D2, D3), on the playback
// fixture (120 BPM: a bar is 2 s, 96 000 frames):
//   null      freezing Lead (a MIDI track through the default instrument, sending to Echo, panned, −3 dB) plays its render:
//             the PDC-trimmed master equals the live master within −100 dB; Lead's patch is one clip player and its
//             mixer (no device calls), its own cables Inactive; unfreezing returns to the very same IR
//   stale     a tempo edit makes the render stale: Lead plays live at once (no slot), re-renders in the background and
//             nulls against the live render at the new tempo; a new link (a load) reuses the cached file (no render);
//             deleting cache/ renders again
//   key       what moves the key: tempo, tunings, a cable from another track into Lead's blocks (Q252: that track joins
//             the render document); what does not: Lead's mixer, name, colour, another track, a cable into Lead's mixer
//   AF.0      every project field is in the render document or known not to be heard; the key holds only what is heard
//             (grooves and tunings the kept tracks resolve to; no names, colours, unplayed takes), both directions
//   AU.app    H2 a rate change renders to its own path; H3 a cable from a group's sum keys on its contributors (an
//             unrelated edit costs one compare, a feeder burst one plan off the UI thread); M6 Save As copies the
//             playing render on the service thread; M5 the sweep; L7 the executable and the sample files in the key;
//             M2 RF64 past the RIFF limit (a lowered limit)
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/export_render.h"
#include "pq/app/freeze_service.h"
#include "pq/app/project_link.h"
#include "pq/app/steady_cost.h"
#include "pq/core/denormal_guard.h"
#include "pq/jit/compiler.h"
#include "pq/media/probe.h"
#include "pq/media/wav_file.h"
#include "../support/blocks.h"
#include "../support/latent_lanes.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/groove.h"
#include "pq/document/modules_eq.h"
#include "pq/document/serialize.h"

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;

namespace {

using Channels = std::vector<std::vector<float>>;

fs::path freshDir(const std::string& name) {
  const fs::path d = fs::temp_directory_path() / ("pq_test_freeze_" + name);
  fs::remove_all(d);
  fs::create_directories(d);
  return d;
}

std::unique_ptr<app::ProjectLink> makeLink(const Snapshot& s, const fs::path& dir, bool freeze = true) {
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;  // interpreter images (bit-identical to the JIT's): the JIT's compile time would dominate
  c.freeze = freeze;
  c.projectDir = dir.string();
  auto l = app::ProjectLink::create(c, s);
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  return std::move(l.value());
}

struct Collect final : engine::AudioSink {
  Channels ch;
  Status begin(uint32_t n, uint32_t, uint64_t) override {
    ch.assign(n, {});
    return Ok{};
  }
  Status write(const float* const* x, uint32_t frames) override {
    for (size_t c = 0; c < ch.size(); ++c) ch[c].insert(ch[c].end(), x[c], x[c] + frames);
    return Ok{};
  }
  Status end() override { return Ok{}; }
};

// A few blocks, so the engine takes the images the last compile published: these tests drive no audio thread, and a
// unit's next publish waits (up to 5 s) for room while the engine has not run since the last one.
void pump(app::ProjectLink& link) {
  Collect out;
  REQUIRE(link.renderOffline(0, 256, out).ok());
}

// The master over [0, to), PDC-trimmed (renderPass).
Channels master(app::ProjectLink& link, const Project& p, Ticks to) {
  Collect out;
  app::PassSpec spec;
  spec.from = 0;
  spec.to = to;
  spec.targets.push_back(app::PassTarget{engine::kNoBus, &out});
  auto r = app::renderPass(link, p, spec);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  return out.ch;
}

Channels busOf(app::ProjectLink& link, const Project& p, Ticks to, uint32_t bus) {
  Collect out;
  app::PassSpec spec;
  spec.from = 0;
  spec.to = to;
  spec.targets.push_back(app::PassTarget{bus, &out});
  auto r = app::renderPass(link, p, spec);
  REQUIRE(r.ok());
  return out.ch;
}

// `bus` and the master of one pass over [0, to): both are heard in the same render.
struct Heard {
  Channels own, all;
};
Heard heard(app::ProjectLink& link, const Project& p, Ticks to, uint32_t bus) {
  Collect own, all;
  app::PassSpec spec;
  spec.from = 0;
  spec.to = to;
  spec.targets = {app::PassTarget{bus, &own}, app::PassTarget{engine::kNoBus, &all}};
  auto r = app::renderPass(link, p, spec);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  return {std::move(own.ch), std::move(all.ch)};
}

// 20·log10(max |a − b| / max |a|).
double nullDb(const Channels& a, const Channels& b) {
  REQUIRE(a.size() == b.size());
  double peak = 0.0, diff = 0.0;
  for (size_t c = 0; c < a.size(); ++c) {
    REQUIRE(a[c].size() == b[c].size());
    for (size_t i = 0; i < a[c].size(); ++i) {
      peak = std::max(peak, std::fabs(static_cast<double>(a[c][i])));
      diff = std::max(diff, std::fabs(static_cast<double>(a[c][i]) - static_cast<double>(b[c][i])));
    }
  }
  REQUIRE(peak > 0.01);
  return 20.0 * std::log10(std::max(diff, 1e-30) / peak);
}

const LoweredPatch& patchOf(const LoweredProject& lp, TrackId t) {
  for (size_t i = 0; i < lp.trackIds.size(); ++i)
    if (lp.trackIds[i] == t) return *lp.patches[i];
  FAIL("track " << t.value << " not lowered");
  return *lp.patches.front();
}

}  // namespace

TEST_CASE("FZ.2: a frozen track plays its render (master null <= -100 dB, one clip player); unfreeze = the same IR") {
  playback_fixture::Fixture f;
  const fs::path dir = freshDir("null");
  auto link = makeLink(f.snap(), dir);
  [[maybe_unused]] const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  const Ticks to = 2 * kTicksPerWhole;  // Lead's clip
  const std::shared_ptr<const LoweredProject> live = link->lastLowering();
  // (EX.x-fix-settle: a link's first pass equals its later ones — Grp's automated volume settles at its start value —
  // so the references are first passes.)
  const Channels reference = master(*link, *f.snap(), to);
  const Channels leadLive = busOf(*link, *f.snap(), to, link->trackOutBus(f.lead));

  REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
  link->flush();
  CHECK(link->freezeStatus(f.lead).state == app::FreezeState::Rendering);
  CHECK(link->frozenSlot(f.lead) == app::ProjectLink::kNoSlot);  // live until the render is in
  REQUIRE(link->waitForFreeze());
  REQUIRE_MESSAGE(link->freezeStatus(f.lead).state == app::FreezeState::Ready, link->freezeStatus(f.lead).error);
  REQUIRE(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  REQUIRE(link->freezeService()->stats().finished == 1);
  const auto render = link->frozenRender(f.lead);
  REQUIRE(render.has_value());
  CHECK(fs::exists(dir / "cache" / "freeze" / (std::to_string(f.lead.value) + ".json")));
  CHECK(render->channels == 1);  // the own sum's width: the default instrument is mono (the mixer pans it as live)
  CHECK(render->frames >= 2 * 96000u);  // the range, then its tail

  // Lead is one clip player and its mixer: no block is lowered.
  const std::shared_ptr<const LoweredProject> frozen = link->lastLowering();
  const std::string text = patchText(patchOf(*frozen, f.lead));
  CHECK(text.find("clipPlayer") != std::string::npos);
  CHECK(text.find("\n  d") == std::string::npos);  // a block's node is named d<id>
  CHECK(frozen->frozenKeep.empty());
  MESSAGE("Lead's patch: " << patchOf(*live, f.lead).patch.nodes().size() << " nodes live, "
                           << patchOf(*frozen, f.lead).patch.nodes().size() << " frozen");
  // Its own cables are Inactive in the wire states the link reports.
  const Track* lead = findTrackPtr(*f.snap(), f.lead);
  uint32_t own = 0;
  for (const WireState& w : link->wireStates()) {
    const Wire* wire = findWire(*f.snap(), w.id);
    if (wire == nullptr || !ownedByFrozen(*lead, *wire)) continue;
    ++own;
    CHECK(w.status == WireStatus::Inactive);
  }
  CHECK(own > 0);

  const double leadDb = nullDb(leadLive, busOf(*link, *f.snap(), to, link->trackOutBus(f.lead)));
  const double db = nullDb(reference, master(*link, *f.snap(), to));
  MESSAGE("frozen vs live: Lead's out " << leadDb << " dB, the master " << db << " dB");
  CHECK(leadDb <= -100.0);
  CHECK(db <= -100.0);

  // Unfreeze: live again, the IR of before (its blocks kept their meta / curve slot ids), the sound of before.
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, false}).ok());
  link->flush();
  CHECK(link->freezeStatus(f.lead).state == app::FreezeState::None);
  CHECK(link->frozenSlot(f.lead) == app::ProjectLink::kNoSlot);
  CHECK(patchOf(*link->lastLowering(), f.lead).hash == patchOf(*live, f.lead).hash);
  CHECK(patchOf(*link->lastLowering(), f.lead).patch == patchOf(*live, f.lead).patch);
  CHECK(nullDb(reference, master(*link, *f.snap(), to)) <= -120.0);
  CHECK(fs::exists(dir / "cache" / "freeze" / (std::to_string(f.lead.value) + ".json")));  // the file stays
  link.reset();
  fs::remove_all(dir);
}

TEST_CASE("AF.5: how far a frozen track's render is moves the generation the views poll; queued is not rendering") {
  playback_fixture::Fixture f;
  // A minute and more of song: the render takes long enough to be looked at.
  REQUIRE(f.store.dispatch(AddClip{f.lead, playback_fixture::clip(f.store.ids(), 40 * kTicksPerWhole, kTicksPerWhole,
                                                                  {playback_fixture::note(f.store.ids(), 0, kPpq, 0)}, "late")}).ok());
  std::promise<void> go;
  std::atomic<bool> held{false};
  auto link = makeLink(f.snap(), freshDir("progress"));
  struct Release {  // (before the link goes, whose thread waits for it)
    std::promise<void>* go;
    void now() {
      if (go != nullptr) std::exchange(go, nullptr)->set_value();
    }
    ~Release() { now(); }
  } release{&go};
  const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  // The one render thread stands in the post of Mos's finished render until it is let go: Lead's is queued behind it for as
  // long as this test looks, however slow the PC is. (What is posted, waitForFreeze takes by itself.)
  link->setUiPoster([&held, gone = go.get_future().share(), ui = std::this_thread::get_id()](std::function<void()>) {
    if (std::this_thread::get_id() == ui) return;
    held.store(true, std::memory_order_release);
    gone.wait();
  });
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.mos, true}).ok());
  for (int k = 0; k < 60000 && !held.load(std::memory_order_acquire); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  REQUIRE(held.load(std::memory_order_acquire));
  const uint64_t finished = link->freezeService()->stats().finished;
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
  CHECK(link->freezeStatus(f.lead).state == app::FreezeState::Rendering);
  CHECK(link->freezeStatus(f.lead).waiting);
  uint64_t gen = link->freezeGeneration();
  release.now();
  float shown = 0.0f;  // as ViewContext::pollFreeze reads it: only when the generation moved
  int steps = 0;
  for (int k = 0; k < 60000 && link->freezeService()->stats().finished == finished; ++k) {
    if (const uint64_t g = link->freezeGeneration(); g != gen) {
      gen = g;
      const app::FreezeStatus s = link->freezeStatus(f.lead);
      if (s.state == app::FreezeState::Rendering && !s.waiting && s.progress > shown) {
        shown = s.progress;
        ++steps;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(steps >= 3);
  REQUIRE(link->waitForFreeze());
  CHECK(link->freezeStatus(f.lead).state == app::FreezeState::Ready);
  CHECK_FALSE(link->freezeStatus(f.lead).waiting);
  gen = link->freezeGeneration();
  CHECK(link->freezeGeneration() == gen);
  f.store.unsubscribe(sub);
}

TEST_CASE("VS.11: a frozen track with dynamic EQ bands plays what it played live, moved by itself and by another track") {
  playback_fixture::Fixture f;
  DocumentStore& s = f.store;
  s.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(s.dispatch(e->command).ok());
    return *e;
  };
  const DeviceId eq = test_blocks::addModule(s, f.lead, "eq");
  DeviceId band[2];
  for (int i = 0; i < 2; ++i) band[i] = run(ops::addBand(*s.current(), s.ids(), eq, 0, 4, i == 0 ? 300.0 : 700.0, i == 0 ? 12.0 : -18.0)).devices.at(0);
  const fs::path dir = freshDir("dynamic_band");
  auto link = makeLink(f.snap(), dir);
  [[maybe_unused]] const ListenerId sub = s.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  const Ticks to = 2 * kTicksPerWhole;
  const Channels still = master(*link, *f.snap(), to);
  for (const DeviceId b : band) run(ops::setBandDynamic(*s.current(), s.ids(), b, true, -50.0));
  const DeviceId in = bandInfo(*s.current(), band[1])->sidechain;
  std::vector<ops::CableSource> from = ops::cableSources(*s.current(), f.lead, in);
  std::erase_if(from, [&](const ops::CableSource& c) { return c.track != f.mos; });
  REQUIRE_FALSE(from.empty());
  run(ops::setCableSource(*s.current(), s.ids(), &playback_fixture::unitsLibrary(), in, std::string(kMainPort), from.front().ends));
  link->flush();
  const Channels live = master(*link, *f.snap(), to);
  REQUIRE(s.dispatch(SetTrackFrozen{f.lead, true}).ok());
  link->flush();
  REQUIRE(link->waitForFreeze());
  REQUIRE_MESSAGE(link->freezeStatus(f.lead).state == app::FreezeState::Ready, link->freezeStatus(f.lead).error);
  REQUIRE(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  const double same = nullDb(live, master(*link, *f.snap(), to)), other = nullDb(live, still);
  MESSAGE("frozen vs live " << same << " dB; static bands vs dynamic " << other << " dB");
  CHECK(same <= -100.0);
  CHECK(other > -20.0);
  // The one that moves it turns: rendered again, and the same again.
  const uint64_t renders = link->freezeService()->stats().started;
  REQUIRE(s.dispatch(RemoveNotes{ClipRef{f.mos, f.mosClip}, {keyOf(*findTrackPtr(*f.snap(), f.mos)->clips.front().clip->notes.begin())}}).ok());
  link->flush();
  REQUIRE(link->waitForFreeze());
  CHECK(link->freezeService()->stats().started == renders + 1);
  auto plain = makeLink(f.snap(), dir, false);  // the same document, every track live
  const double again = nullDb(master(*plain, *f.snap(), to), master(*link, *f.snap(), to));
  MESSAGE("… and after an edit of the sidechain's track " << again << " dB");
  CHECK(again <= -100.0);
  link.reset();
  fs::remove_all(dir);
}

TEST_CASE("FZ.2: a tempo edit re-renders while the track plays live; a load reuses the cache; deleting cache/ re-renders") {
  playback_fixture::Fixture f;
  const fs::path dir = freshDir("stale");
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
  auto link = makeLink(f.snap(), dir);
  [[maybe_unused]] const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  REQUIRE(link->waitForFreeze());
  REQUIRE(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  REQUIRE(link->freezeService()->stats().started == 1);
  pump(*link);

  // 100 BPM: stale at once (live), then rendered again.
  REQUIRE(f.store.dispatch(SetTempoMap{{TempoPoint{0, 100.0}}}).ok());
  link->flush();
  CHECK(link->frozenSlot(f.lead) == app::ProjectLink::kNoSlot);
  CHECK(link->freezeStatus(f.lead).state == app::FreezeState::Rendering);
  pump(*link);
  REQUIRE(link->waitForFreeze());
  REQUIRE(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  CHECK(link->freezeService()->stats().started == 2);
  const Ticks to = 2 * kTicksPerWhole;
  const Channels played = master(*link, *f.snap(), to);
  {
    auto plain = makeLink(f.snap(), dir, false);  // the same document, every track live (its first pass)
    const double db = nullDb(master(*plain, *f.snap(), to), played);
    MESSAGE("re-rendered at 100 BPM vs live: " << db << " dB");
    CHECK(db <= -100.0);
  }
  link.reset();

  // A load: the cached render plays without rendering.
  {
    auto loaded = makeLink(f.snap(), dir);
    REQUIRE(loaded->waitForFreeze());
    CHECK(loaded->freezeService()->stats().started == 0);
    CHECK(loaded->freezeService()->stats().cacheHits == 1);
    CHECK(loaded->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  }
  // cache/ deleted: rendered again on load.
  fs::remove_all(dir / "cache");
  {
    auto loaded = makeLink(f.snap(), dir);
    REQUIRE(loaded->waitForFreeze());
    CHECK(loaded->freezeService()->stats().started == 1);
    CHECK(loaded->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  }
  fs::remove_all(dir);
}

TEST_CASE("FZ.2: a tuning moved to another size re-renders a frozen track, though its code stays what it was") {
  // The size of a tuning is data behind its table slot: the patches do not change with it. The render's key is made of the
  // document, so the render goes stale all the same.
  playback_fixture::Fixture f;
  const fs::path dir = freshDir("tuning_size");
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
  auto link = makeLink(f.snap(), dir);
  [[maybe_unused]] const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  REQUIRE(link->waitForFreeze());
  REQUIRE(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  pump(*link);
  const Ticks to = 2 * kTicksPerWhole;
  const Channels before = master(*link, *f.snap(), to);
  const auto keyNow = [&] {
    auto p = app::planFreeze(*f.snap(), f.lead, 48000.0);
    REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
    return p->key;
  };
  const app::FreezeKey k0 = keyNow();

  TuningDef def = findTuning(*f.snap(), f.t31)->def;  // Lead's: 31 -> 22 steps
  def.system = tuning::Edo::make(22).value();
  REQUIRE(f.store.dispatch(SetTuningDef{f.t31, def}).ok());
  CHECK_FALSE(keyNow() == k0);
  link->flush();
  CHECK(link->frozenSlot(f.lead) == app::ProjectLink::kNoSlot);  // live at once
  CHECK(link->freezeStatus(f.lead).state == app::FreezeState::Rendering);
  pump(*link);
  REQUIRE(link->waitForFreeze());
  REQUIRE(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  CHECK(link->freezeService()->stats().started == 2);
  const Channels after = master(*link, *f.snap(), to);
  auto plain = makeLink(f.snap(), dir, false);  // the same document, every track live
  const double same = nullDb(master(*plain, *f.snap(), to), after), old = nullDb(before, after);
  MESSAGE("re-rendered in 22-EDO vs live " << same << " dB, vs the 31-EDO render " << old << " dB");
  CHECK(same <= -100.0);
  CHECK(old > -20.0);
  link.reset();
  fs::remove_all(dir);
}

TEST_CASE("FZ.2: the render key follows tempo, tunings and cables into the frozen blocks; not the mixer or other tracks") {
  playback_fixture::Fixture f;
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
  auto keyNow = [&] {
    auto p = app::planFreeze(*f.snap(), f.lead, 48000.0);
    REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
    return p->key;
  };
  const app::FreezeKey k0 = keyNow();
  // The render document: Lead (and the master as an empty container), nothing else.
  {
    const auto d = app::freezeDocument(*f.snap(), f.lead);
    REQUIRE(d.has_value());
    CHECK(d->tracks.size() == 1);
    CHECK(d->returns.empty());
    CHECK(d->master->devices.empty());
  }
  // Not part of Lead's own contribution: its mixer, name, colour, other tracks.
  REQUIRE(f.store.dispatch(SetTrackVolume{f.lead, -12.0f}).ok());
  REQUIRE(f.store.dispatch(SetTrackPan{f.lead, 0.3f}).ok());
  REQUIRE(f.store.dispatch(SetTrackMute{f.lead, true}).ok());
  REQUIRE(f.store.dispatch(RenameTrack{f.lead, "Frozen lead"}).ok());
  REQUIRE(f.store.dispatch(SetTrackColour{f.lead, Colour{0x123456}}).ok());
  REQUIRE(f.store.dispatch(SetTrackVolume{f.mos, -20.0f}).ok());
  REQUIRE(f.store.dispatch(AddTrack{playback_fixture::track(f.store.ids().track(), TrackKind::Midi, "New"), {}, kAppend}).ok());
  CHECK(keyNow() == k0);
  // A cable from Mos's instrument into Lead's mixer stays live (not Lead's own): the same key.
  const Track* mos = findTrackPtr(*f.snap(), f.mos);
  const Track* lead = findTrackPtr(*f.snap(), f.lead);
  REQUIRE(!mos->devices.empty());
  REQUIRE(!lead->devices.empty());
  Wire toMixer;
  toMixer.id = f.store.ids().wire();
  toMixer.from = mos->devices.front()->id;
  toMixer.mixer = f.lead;
  REQUIRE(f.store.dispatch(AddWire{toMixer}).ok());
  CHECK(keyNow() == k0);
  // A cable from Mos into one of Lead's blocks: Mos joins the render document; the key moves (Q252).
  Wire toBlock;
  toBlock.id = f.store.ids().wire();
  toBlock.from = mos->devices.front()->id;
  toBlock.to = lead->devices.back()->id;
  const auto added = f.store.dispatch(AddWire{toBlock});
  REQUIRE_MESSAGE(added.ok(), (added.ok() ? std::string() : added.error().message));
  const app::FreezeKey k1 = keyNow();
  CHECK(k1.content != k0.content);
  CHECK(k1.tempo == k0.tempo);
  {
    const auto d = app::freezeDocument(*f.snap(), f.lead);
    REQUIRE(d.has_value());
    bool hasMos = false;
    forEachTrack(*d, [&](const Track& t, const Track*) { hasMos |= t.id == f.mos; });
    CHECK(hasMos);
  }
  // Tempo and tunings.
  REQUIRE(f.store.dispatch(SetTempoMap{{TempoPoint{0, 90.0}}}).ok());
  const app::FreezeKey k2 = keyNow();
  CHECK(k2.tempo != k1.tempo);
  CHECK(k2.content != k1.content);
  CHECK(k2.tunings == k1.tunings);
  REQUIRE(f.store.dispatch(SetTuningParam{f.t31, ParamKind::TuningReference, 432.0}).ok());
  const app::FreezeKey k3 = keyNow();
  CHECK(k3.tunings != k2.tunings);
  CHECK(k3.content != k2.content);
  // Another rate: another key.
  auto p96 = app::planFreeze(*f.snap(), f.lead, 96000.0);
  REQUIRE(p96.ok());
  CHECK_FALSE(p96->key == k3);
}

TEST_CASE("AF.0: every project field is either in the render document or known not to be heard") {
  playback_fixture::Fixture f;
  const Project base = *f.snap();
  auto planOf = [&](const Project& p) {
    auto r = app::planFreeze(p, f.lead, 48000.0);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return *r;
  };
  const app::FreezeKey k0 = planOf(base).key;
  // A new field of doc::Project stops this binding from compiling. Decide then whether anything the lowering or the
  // offline link reads depends on it: freezeDocument copies it (check below that it moves the key), or it is listed
  // with the fields that move nothing.
  const auto& [timeline, tunings, defaultTuning, grooves, masterGroove, locators, loop, tracks, returns, master, wires,
               samples, punch, record, controlMappings, mtsEspSource, lockEnvelopes, loopOversample, circuitPlaces] = base;
  (void)std::tie(timeline, tunings, defaultTuning, grooves, masterGroove, tracks, returns, master, wires, samples);  // the key's cases
  // Heard: the most oversampling a feedback loop runs at.
  {
    Project p = base;
    REQUIRE(loopOversample == kDefaultLoopOversample);
    p.loopOversample = 16;
    const app::FreezePlan plan = planOf(p);
    CHECK(plan.project->loopOversample == 16);  // what renders
    CHECK_FALSE(plan.key == k0);
  }
  // Not heard in a track's own contribution.
  auto same = [&](const std::string& what, auto&& change) {
    CAPTURE(what);
    Project p = base;
    change(p);
    CHECK_FALSE(p == base);
    CHECK(planOf(p).key == k0);
  };
  same("locators", [&](Project& p) {
    LocatorList l = locators ? *locators : LocatorList{};
    l.push_back(Locator{});
    p.locators = std::make_shared<const LocatorList>(std::move(l));
  });
  same("loop", [&](Project& p) { p.loop.enabled = !loop.enabled; });
  same("punch", [&](Project& p) { p.punch.in = !punch.in; });
  same("record", [&](Project& p) { p.record.metronome = !record.metronome; });
  same("control mappings", [&](Project& p) {
    ControlMappingList l = controlMappings ? *controlMappings : ControlMappingList{};
    l.push_back(ControlMapping{});
    p.controlMappings = std::make_shared<const ControlMappingList>(std::move(l));
  });
  same("MTS-ESP source", [&](Project& p) { p.mtsEspSource = mtsEspSource == f.mos ? f.lead : f.mos; });
  same("lock envelopes", [&](Project& p) { p.lockEnvelopes = !lockEnvelopes; });
  same("places in the circuit view", [&](Project& p) {
    CircuitPlaces places = circuitPlaces ? *circuitPlaces : CircuitPlaces{};
    places.of(CircuitLayout::Islands).put({{f.lead.value, PlacePart::Island}, p.master->id.value, 1.0f, 2.0f, 0, 0});
    p.circuitPlaces = std::make_shared<const CircuitPlaces>(std::move(places));
  });
}

TEST_CASE("AF.0: the render key holds what a frozen track's own contribution is heard through, and nothing else") {
  playback_fixture::Fixture f;
  DocumentStore& st = f.store;
  IdSource& ids = st.ids();
  auto run = [&](DocumentStore& s, const Command& c) {
    const Status r = s.dispatch(c);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  };
  // Lead under a group that carries a groove; a spare groove and a spare tuning; a clip of Lead's in 5L2s; a device lane.
  const TrackId box = ids.track();
  run(st, AddTrack{playback_fixture::track(box, TrackKind::Group, "Box"), {}, kAppend});
  run(st, MoveTrack{f.lead, box, kAppend});
  auto groove = [&](const char* name, double swing) {
    GrooveSlot g;
    g.id = ids.groove();
    g.name = name;
    g.sections = {GrooveSection{{0, 2 * kTicksPerWhole}, GrooveLayers{Groove{}, grooveSwing(grooveDivide(kPpq, 2), swing)}}};
    return g;
  };
  const GrooveSlot played = groove("Played", 0.4), spare = groove("Spare", 0.2), parked = [&] {
    GrooveSlot g = groove("Parked", 0.3);
    g.enabled = false;
    return g;
  }();
  for (const GrooveSlot& g : {played, spare, parked}) run(st, AddGroove{g});
  run(st, SetTrackGroove{box, GrooveAssignment::mainGroove(played.id)});
  const ClipId second = ids.clip();
  {
    NoteClip c;
    c.id = second;
    c.name = "Second";
    c.start = 2 * kTicksPerWhole;
    c.notes = std::move(NoteSeq::fromNotes({playback_fixture::note(ids, 0, kPpq, 2)})).value();
    c.tuning = TuningAssignment::mainTuning(f.tMos);
    run(st, AddClip{f.lead, std::make_shared<const NoteClip>(std::move(c))});
  }
  const Track& lead0 = *findTrackPtr(*f.snap(), f.lead);
  auto take = [&](const char* name) {
    TakeLane t;
    t.id = ids.lane();
    t.name = name;
    ClipPtr c = playback_fixture::clip(ids, 0, kTicksPerWhole, {playback_fixture::note(ids, 0, kPpq, 5)}, "Take");
    t.clips.push_back(ClipSlot{c->id, c, nullptr, {}});
    return std::make_shared<const TakeLane>(std::move(t));
  };
  const TakeLanePtr takeA = take("A");
  const DeviceId group = lead0.devices.front()->id;
  const Snapshot base = f.snap();
  auto keyOf = [&](const Project& p) {
    auto r = app::planFreeze(p, f.lead, 48000.0);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return r->key;
  };
  // Both the key (on disk) and the compare that says "stale" while playing.
  auto check = [&](const std::string& what, bool heard, const std::vector<Command>& change, const Snapshot& from) {
    CAPTURE(what);
    DocumentStore s(from);
    for (const Command& c : change) run(s, c);
    CHECK_FALSE(*s.current() == *from);
    CHECK((keyOf(*s.current()) == keyOf(*from)) == !heard);
    CHECK(app::sameRenderDocument(*app::freezeDocument(*from, f.lead), *app::freezeDocument(*s.current(), f.lead)) == !heard);
  };
  auto swung = [](GrooveSlot g, double s) {
    g.sections.front().groove = GrooveLayers{Groove{}, grooveSwing(grooveDivide(kPpq, 2), s)};
    return g;
  };
  auto named = [](GrooveSlot g) {
    g.name = "Other";
    g.colour = Colour{0x010203};
    return g;
  };
  auto lane = [&](ParamRef r, float v) {
    AutomationLane l;
    l.id = ids.lane();
    l.param = r;
    l.points = {{0, v, 0.0f, ids.breakpoint()}, {kTicksPerWhole, v, 0.0f, ids.breakpoint()}};
    return std::make_shared<const AutomationLane>(std::move(l));
  };
  const TuningId t12 = base->defaultTuning;
  TuningSlot fresh{ids.tuning(), "19", Colour{}, {}};
  fresh.def.system = tuning::Edo::make(19).value();

  // ---- not heard ----
  check("a groove no kept track uses", false, {SetGroove{swung(spare, 0.45)}}, base);
  check("a groove that is off", false, {SetGroove{swung(parked, 0.45)}}, base);
  check("the Master groove, overridden by the group's", false, {[&] {
    GrooveSlot m = swung(played, 0.1);
    m.id = base->masterGroove;
    m.name = "Master";
    return SetGroove{m};
  }()}, base);
  check("another groove", false, {AddGroove{[&] { GrooveSlot g = spare; g.id = ids.groove(); return g; }()}}, base);
  check("the played groove's name and colour", false, {SetGroove{named(played)}}, base);
  check("a lane of a groove no kept track uses", false,
        {AddAutomationLane{f.mos, lane(ParamRef::groove(ParamKind::GrooveSwing, spare.id, GrooveLayer::Beat), 0.1f)}}, base);
  check("a tuning no kept track uses", false, {SetTuningParam{t12, ParamKind::TuningReference, 300.0}}, base);
  check("a lane of a tuning no kept track uses", false,
        {AddAutomationLane{f.mos, lane(ParamRef::tuning(ParamKind::TuningReference, t12), 300.0f)}}, base);
  check("another tuning", false, {AddTuning{fresh}}, base);
  check("another default tuning", false, {SetDefaultTuning{f.t31}}, base);
  check("the group's tuning, overridden by the track's", false, {SetTrackTuning{box, TuningAssignment::mainTuning(f.tMos)}}, base);
  check("the played tuning's name", false, {RenameTuning{f.t31, "Thirty-one"}}, base);
  check("the played tuning's colour", false, {SetTuningColour{f.t31, Colour{0x010203}}}, base);
  check("a clip's name", false, {RenameClip{ClipRef{f.lead, f.leadClip}, "Other"}}, base);
  check("a device's name", false, {RenameDevice{group, "Other"}}, base);
  check("a take that does not play", false, {AddTakeLane{f.lead, takeA}}, base);
  // ---- heard ----
  check("the played groove", true, {SetGroove{swung(played, 0.45)}}, base);
  check("the played groove off", true, {SetGroove{[&] { GrooveSlot g = played; g.enabled = false; return g; }()}}, base);
  check("a lane of the played groove, on another track", true,
        {AddAutomationLane{f.mos, lane(ParamRef::groove(ParamKind::GrooveSwing, played.id, GrooveLayer::Beat), 0.1f)}}, base);
  check("the group's groove", true, {SetTrackGroove{box, GrooveAssignment::mainGroove(spare.id)}}, base);
  check("no groove", true, {SetTrackGroove{f.lead, GrooveAssignment::off()}}, base);
  check("the track's tuning", true, {SetTuningParam{f.t31, ParamKind::TuningReference, 300.0}}, base);
  check("a clip's own tuning", true, {SetTuningParam{f.tMos, ParamKind::MosGenerator, 701.0}}, base);
  check("a lane of the played tuning, on another track", true,
        {AddAutomationLane{f.mos, lane(ParamRef::tuning(ParamKind::TuningReference, f.t31), 300.0f)}}, base);
  check("the audition take", true, {AddTakeLane{f.lead, takeA}, SetAuditionTake{f.lead, takeA->id}}, base);
  check("a clip deleted", true, {RemoveClip{ClipRef{f.lead, second}}}, base);
  check("a device off", true, {SetDeviceActive{group, false}}, base);
  // The same through inheritance: the group's tuning, the project's default, the Master groove.
  {
    DocumentStore s(base);
    run(s, SetTrackTuning{f.lead, TuningAssignment::inherit()});
    const Snapshot top = s.current();
    check("the default tuning", true, {SetTuningParam{t12, ParamKind::TuningReference, 300.0}}, top);
    check("another default tuning, inherited", true, {AddTuning{fresh}, SetDefaultTuning{fresh.id}}, top);
    check("the group's tuning", true, {SetTrackTuning{box, TuningAssignment::mainTuning(f.tMos)}}, top);
    check("the tuning no longer used", false, {SetTuningParam{f.t31, ParamKind::TuningReference, 300.0}}, top);
    run(s, SetTrackGroove{box, GrooveAssignment::inherit()});
    const Snapshot master = s.current();
    GrooveSlot m = played;
    m.id = base->masterGroove;
    m.name = "Master";
    check("the Master groove", true, {SetGroove{m}}, master);
    check("the group's former groove", false, {SetGroove{swung(played, 0.45)}}, master);
  }
  // A feeder's groove and tuning count as the track's own do.
  {
    DocumentStore s(base);
    Wire w;
    w.id = ids.wire();
    w.from = findTrackPtr(*base, f.mos)->devices.front()->id;
    w.to = findTrackPtr(*base, f.lead)->devices.back()->id;
    run(s, AddWire{w});
    run(s, SetTrackTuning{f.mos, TuningAssignment::mainTuning(t12)});
    run(s, SetTrackGroove{f.mos, GrooveAssignment::mainGroove(spare.id)});
    const Snapshot fed = s.current();
    check("a feeder's groove", true, {SetGroove{swung(spare, 0.45)}}, fed);
    check("a feeder's tuning", true, {SetTuningParam{t12, ParamKind::TuningReference, 300.0}}, fed);
  }
}

TEST_CASE("AF.0: clearing what cannot be heard changes no lowered patch (every stock module, takes, plugins aside)") {
  playback_fixture::Fixture f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  for (const ModuleInfo& m : moduleInfos()) {
    const TrackId t = f.store.ids().track();
    REQUIRE(f.store.dispatch(playback_fixture::midiWithInstrument(f.store.ids(), t, std::string(m.key))).ok());
    playback_fixture::wireSeries(f.store);
    if (m.instrument) playback_fixture::clearHead(f.store, t);
    CAPTURE(std::string(m.key));
    if (m.instrument) (void)test_blocks::addModule(f.store, t, m.key);
    else (void)test_blocks::appendAfter(f.store, t, std::string(kModuleItemPrefix) + std::string(m.key));  // (on the path, whatever it gives)
  }
  const auto plan = app::planDocument(f.snap(), 48000.0);
  REQUIRE(plan.ok());
  bool names = false;
  forEachDevice(*plan->project, [&](const Device& d, const Track&) { names |= !d.name.empty() || d.hasPanel() || !d.module.empty(); });
  CHECK_FALSE(names);
  LowerOptions lo;
  lo.devices = &playback_fixture::unitsLibrary();
  lo.library = &lo.devices->library();
  lo.slotOf = [](TrackId t) { return t.value % 64; };
  lo.clipSlotOf = [](TrackId t) { return 64 + t.value % 64; };
  const auto a = lower(*f.snap(), lo);
  const auto b = lower(*plan->project, lo);
  REQUIRE(a.ok());
  REQUIRE(b.ok());
  REQUIRE(a->patches.size() == b->patches.size());
  for (size_t i = 0; i < a->patches.size(); ++i) {
    CAPTURE(findTrackPtr(*f.snap(), a->trackIds[i])->name);
    CHECK(a->patches[i]->hash == b->patches[i]->hash);
    CHECK(a->patches[i]->patch == b->patches[i]->patch);
  }
}

TEST_CASE("AF.0: the render document sounds as the project does: grooves and tunings through groups, clips and lanes") {
  playback_fixture::Fixture f;
  DocumentStore& st = f.store;
  IdSource& ids = st.ids();
  auto run = [&](const Command& c) {
    const Status r = st.dispatch(c);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  };
  const TrackId box = ids.track();
  run(AddTrack{playback_fixture::track(box, TrackKind::Group, "Box"), {}, kAppend});
  run(MoveTrack{f.lead, box, kAppend});
  run(SetTrackTuning{f.lead, TuningAssignment::inherit()});
  run(SetTrackTuning{box, TuningAssignment::mainTuning(f.t31)});
  GrooveSlot g;
  g.id = ids.groove();
  g.name = "Swing";
  g.sections = {GrooveSection{{0, 2 * kTicksPerWhole}, GrooveLayers{Groove{}, grooveSwing(grooveDivide(2 * kPpq, 2), 0.5)}}};
  run(AddGroove{g});
  run(SetTrackGroove{box, GrooveAssignment::mainGroove(g.id)});
  {  // a clip in 5L2s, whose reference another track's lane moves
    NoteClip c;
    c.id = ids.clip();
    c.start = 2 * kTicksPerWhole;
    c.notes = std::move(NoteSeq::fromNotes({playback_fixture::note(ids, 0, kPpq / 2, 2), playback_fixture::note(ids, kPpq, kPpq / 2, 4)})).value();
    c.tuning = TuningAssignment::mainTuning(f.tMos);
    run(AddClip{f.lead, std::make_shared<const NoteClip>(std::move(c))});
    AutomationLane l;
    l.id = ids.lane();
    l.param = ParamRef::tuning(ParamKind::TuningReference, f.tMos);
    l.points = {{2 * kTicksPerWhole, 250.0f, 0.0f, ids.breakpoint()}, {3 * kTicksPerWhole, 300.0f, 0.0f, ids.breakpoint()}};
    run(AddAutomationLane{f.muted, std::make_shared<const AutomationLane>(std::move(l))});
  }
  const fs::path dir = freshDir("heard");
  auto link = makeLink(f.snap(), dir);
  [[maybe_unused]] const ListenerId sub = st.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  const Ticks to = 3 * kTicksPerWhole;
  const Channels live = busOf(*link, *f.snap(), to, link->trackOutBus(f.lead));
  run(SetTrackFrozen{f.lead, true});
  link->flush();
  REQUIRE(link->waitForFreeze());
  REQUIRE_MESSAGE(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot, link->freezeStatus(f.lead).error);
  const double db = nullDb(live, busOf(*link, *f.snap(), to, link->trackOutBus(f.lead)));
  MESSAGE("frozen vs live: " << db << " dB");
  CHECK(db <= -100.0);
  link.reset();
  fs::remove_all(dir);
}

TEST_CASE("AF.2: the cost that decides ignores preemption, follows a real change and a part-time track's share") {
  auto feed = [](app::SteadyCost& c, double seconds, auto value) {
    for (int i = 0; i < static_cast<int>(seconds * 60.0); ++i) c.add(value(i), 1.0 / 60.0);
  };
  app::SteadyCost cheap, dear, part, step;
  // Every 6th reading the cheap track lost its core: its average is above the dear one's.
  float sum = 0.0f;
  auto spiky = [&](int i) {
    const float v = i % 6 == 0 ? 20.0f : 1.0f;
    sum += v;
    return v;
  };
  feed(cheap, 10.0, spiky);
  feed(dear, 10.0, [](int) { return 3.0f; });
  CHECK(sum / 600.0f > 3.0f);
  CHECK(cheap.value() == doctest::Approx(1.0f));
  CHECK(dear.value() == doctest::Approx(3.0f));
  feed(part, 40.0, [](int i) { return i / 120 % 2 == 0 ? 8.0f : 0.0f; });  // 2 s on, 2 s off
  CHECK(part.value() > 1.0f);
  feed(step, 5.0, [](int) { return 1.0f; });
  feed(step, 8.0, [](int) { return 9.0f; });
  CHECK(step.value() > 8.5f);
}

// AF.1: the link's costs per track.
TEST_CASE("AF.1: a track's cost: the dear track dearest, a frozen one its stream only, and the last values while asleep") {
  playback_fixture::Fixture f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const TrackId dear = f.store.ids().track();
  REQUIRE(f.store.dispatch(playback_fixture::midiWithInstrument(f.store.ids(), dear, "Dear")).ok());
  playback_fixture::wireSeries(f.store);  // (first: a device put on a track without cables takes the notes, and the instrument is beside it)
  for (int k = 0; k < 24; ++k) (void)test_blocks::addModule(f.store, dear, "saturator");
  std::vector<Note> notes;
  for (int n = 0; n < 64; ++n) notes.push_back(playback_fixture::note(f.store.ids(), n * kPpq / 4, kPpq / 8, n % 12, 0, 100.0f));
  REQUIRE(f.store.dispatch(AddClip{dear, playback_fixture::clip(f.store.ids(), 0, 16 * kPpq, std::move(notes), "c")}).ok());
  const fs::path dir = freshDir("cost");
  {  // It sounds: what hears nothing rests and costs nothing (CP.7).
    auto other = makeLink(f.snap(), dir, false);
    const Channels own = busOf(*other, *f.snap(), 4 * kPpq, other->trackOutBus(dear));
    float top = 0.0f;
    for (const float x : own.at(0)) top = std::max(top, std::fabs(x));
    MESSAGE("the dear track's peak: " << top);
    CHECK(top > 0.01f);
  }
  auto link = makeLink(f.snap(), dir);
  [[maybe_unused]] const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  std::vector<float> l(256), r(256);
  float* out[2] = {l.data(), r.data()};
  int64_t time = 0;
  float peak = 0.0f;
  const DenormalGuard dg;  // as on an audio thread
  auto play = [&](int blocks) {
    for (int i = 0; i < blocks; ++i, time += 256) {
      engine::AudioBlock b;
      b.out = out;
      b.numOut = 2;
      b.frames = 256;
      b.frameTime = time;
      link->engine().process(b);
      for (const float x : l) peak = std::max(peak, std::fabs(x));
      if (i % 32 == 0) (void)link->readTrackCosts();
    }
  };
  auto cost = [&](TrackId t) {
    for (const app::ProjectLink::TrackCost& c : link->readTrackCosts())
      if (c.track == t) {
        CHECK(c.members == 1);
        return c.steady;  // (the figure that decides; `percent` holds what other programs took)
      }
    return -1.0f;
  };
  auto settle = [&] {  // (the smoothing goes by the clock, 2 s: the first, cold blocks fade out of it)
    link->play(0);
    for (int i = 0; i < 40; ++i) {
      play(20);
      std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }
  };
  settle();
  CHECK(peak > 0.001f);
  const float live = cost(dear);
  CHECK(live > 0.0f);
  for (const app::ProjectLink::TrackCost& c : link->readTrackCosts())
    if (c.track != dear) CHECK(c.steady < live);
  CHECK(cost(dear) == live);  // (nothing ran since)
  REQUIRE(f.store.dispatch(SetTrackFrozen{dear, true}).ok());
  link->flush();
  REQUIRE(link->waitForFreeze());
  REQUIRE(link->frozenSlot(dear) != app::ProjectLink::kNoSlot);
  settle();
  MESSAGE("live " << live << " %, frozen " << cost(dear) << " %");
  CHECK(cost(dear) > 0.0f);
  CHECK(cost(dear) < 0.5f * live);
  link.reset();
  fs::remove_all(dir);
}

// AF.0 (AF.md finding 5): what the freeze service costs the UI thread per edit in a project with many frozen tracks.
TEST_CASE("AF.0: an edit that no frozen track hears compares no render document") {
  playback_fixture::Fixture f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  constexpr int kTracks = 12, kDevices = 8;  // (what is checked are counts; 40 for the figures of AF.md)
  std::vector<TrackId> tracks;
  std::vector<DeviceId> devices;
  for (int i = 0; i < kTracks; ++i) {
    const TrackId t = f.store.ids().track();
    REQUIRE(f.store.dispatch(playback_fixture::midiWithInstrument(f.store.ids(), t, "T" + std::to_string(i))).ok());
    for (int k = 0; k < kDevices; ++k) devices.push_back(test_blocks::addModule(f.store, t, "utility"));
    playback_fixture::wireSeries(f.store);
    std::vector<Note> notes;
    for (int n = 0; n < 64; ++n) notes.push_back(playback_fixture::note(f.store.ids(), n * kPpq / 4, kPpq / 8, n % 12, 0, 100.0f));
    REQUIRE(f.store.dispatch(AddClip{t, playback_fixture::clip(f.store.ids(), 0, 16 * kPpq, std::move(notes), "c")}).ok());
    tracks.push_back(t);
  }
  const TrackId other = tracks.back();  // stays live
  for (TrackId t : tracks)
    if (t != other) REQUIRE(f.store.dispatch(SetTrackFrozen{t, true}).ok());
  const fs::path dir = freshDir("percost");
  { std::ofstream(dir / "file") << "x"; }
  app::FreezeService svc(app::FreezeService::Options{});
  const std::string cache = (dir / "file").string();  // (not a folder: every render fails at once, only the compare is left)
  (void)svc.sync(f.snap(), cache, dir.string(), true);
  REQUIRE(svc.waitIdle(60.0));
  (void)svc.takeResults();
  auto cost = [&](const char* what, auto edit) {
    std::vector<double> us;
    for (int i = 1; i <= 21; ++i) {
      edit(i);
      const auto a = std::chrono::steady_clock::now();
      (void)svc.sync(f.snap(), cache, dir.string(), false);
      us.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - a).count());
    }
    std::sort(us.begin(), us.end());
    MESSAGE("sync with " << kTracks - 1 << " frozen tracks, " << std::string(what) << ": " << us[10] << " us (median of 21)");
  };
  const uint64_t synced = svc.stats().synced, compared = svc.stats().compared;
  const DeviceId knob = test_blocks::member(*f.snap(), devices.back(), "Gain");
  REQUIRE(knob.valid());
  cost("a knob of a live track", [&](int i) { REQUIRE(f.store.dispatch(SetDeviceParam{knob, std::string(kValueParam), 0.1 + 0.01 * i}).ok()); });
  cost("a clip edit on a live track", [&](int i) { REQUIRE(f.store.dispatch(RenameTrack{other, "x" + std::to_string(i)}).ok()); });

  WireId w{};
  for (const Wire& x : wiresOf(*f.snap()))
    if (x.from == knob) w = x.id;
  REQUIRE(w.valid());
  cost("a cable of a live track", [&](int i) { REQUIRE(f.store.dispatch(SetWireSignal{w, i % 2 == 0}).ok()); });
  cost("a fader of a frozen track", [&](int i) { REQUIRE(f.store.dispatch(SetTrackVolume{tracks[0], -1.0f * i}).ok()); });
  CHECK(svc.stats().compared == compared);  // (no render document was made for any of them)
  CHECK(svc.stats().synced == synced);  // (nothing re-planned by any of them)
  cost("the tempo: every render re-planned", [&](int i) { REQUIRE(f.store.dispatch(SetTempoMap{{TempoPoint{0, 100.0 + i}}}).ok()); });
  CHECK(svc.stats().synced == synced + 21 * (kTracks - 1));
  // What one frozen track hears re-plans that one: a cable into its blocks, then any knob of the track that feeds it.
  const DeviceId own = test_blocks::member(*f.snap(), devices.front(), "Gain");
  auto replans = [&](auto cmd) {
    const uint64_t before = svc.stats().synced;
    REQUIRE(f.store.dispatch(cmd).ok());
    (void)svc.sync(f.snap(), cache, dir.string(), false);
    return svc.stats().synced - before;
  };
  WireId mine{};
  for (const Wire& x : wiresOf(*f.snap()))
    if (x.from == own) mine = x.id;
  REQUIRE(mine.valid());
  Wire feed = *findWire(*f.snap(), mine);
  feed.id = f.store.ids().wire();
  feed.from = knob;
  CHECK(replans(AddWire{feed}) == 1);
  CHECK(replans(SetDeviceParam{knob, std::string(kValueParam), 0.66}) == 1);
  CHECK(replans(SetDeviceParam{test_blocks::member(*f.snap(), devices[devices.size() - 2], "Gain"),
                               std::string(kValueParam), 0.55}) == 1);  // (the live track is a feeder now, whole)
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// ---- AU.app (docs/reviews/RB-DY.md H2, H3, M2, M5, M6, L7) ----------------------------------------------------------

namespace {

std::string u8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}
fs::path ofU8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

}  // namespace

TEST_CASE("AU.app H2: a rate change re-renders a frozen track to a path of its own at the new rate, and it plays that") {
  playback_fixture::Fixture f;
  const fs::path dir = freshDir("rate");
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
  auto link = makeLink(f.snap(), dir);
  REQUIRE(link->waitForFreeze());
  const auto at48 = link->frozenRender(f.lead);
  REQUIRE(at48.has_value());
  CHECK(at48->rate == 48000);
  CHECK(u8(ofU8(at48->path).filename()).find("-48000-") != std::string::npos);
  pump(*link);

  REQUIRE(link->setSampleRate(44100.0).ok());
  CHECK(link->frozenSlot(f.lead) == app::ProjectLink::kNoSlot);  // stale at once: live
  REQUIRE(link->waitForFreeze());
  pump(*link);
  REQUIRE(link->waitForFreeze());
  const auto at44 = link->frozenRender(f.lead);
  REQUIRE_MESSAGE(at44.has_value(), link->freezeStatus(f.lead).error);
  CHECK(at44->rate == 44100);
  CHECK(at44->path != at48->path);  // never renamed onto the file the pool held
  CHECK(u8(ofU8(at44->path).filename()).find("-44100-") != std::string::npos);
  CHECK(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  CHECK(link->freezeStatus(f.lead).state == app::FreezeState::Ready);
  CHECK(link->freezeService()->stats().started == 2);
  CHECK(link->freezeService()->stats().failed == 0);
  link.reset();
  fs::remove_all(dir);
}

TEST_CASE("AU.app H3: a frozen track cabled from a group's sum keys on what reaches it; an unrelated edit neither "
          "re-plans nor flips it live; a feeder burst plans once, off the UI thread") {
  playback_fixture::Fixture f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const fs::path dir = freshDir("sum");
  // "Duck the frozen Lead from Grp": Grp's summed input (Mos) into the second input of a block on Lead's path.
  const DeviceId sub = test_blocks::appendAfter(f.store, f.lead, "atom:sub");
  Wire w;
  w.noteSource = f.grp;
  w.port = std::string(kMainPort);
  w.to = sub;
  w.param = "b";
  test_blocks::dispatchEdit(f.store, ops::connect(*f.snap(), f.store.ids(), w));
  {  // The render document: Lead, Grp (its blocks, no mixer, no volume lane) and Mos with its whole mixer; not Muted.
    const auto d = app::freezeDocument(*f.snap(), f.lead);
    REQUIRE(d.has_value());
    const Track* mos = findTrackPtr(*d, f.mos);
    const Track* grp = findTrackPtr(*d, f.grp);
    REQUIRE(mos != nullptr);
    REQUIRE(grp != nullptr);
    CHECK(mos->mixer.pan == doctest::Approx(0.5f));
    CHECK(grp->mixer == Mixer{});
    CHECK(grp->lanes.empty());
    CHECK(findTrackPtr(*d, f.muted) == nullptr);
    CHECK(d->returns.empty());
  }
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
  auto link = makeLink(f.snap(), dir);
  [[maybe_unused]] const ListenerId lsub = f.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  REQUIRE(link->waitForFreeze());
  REQUIRE_MESSAGE(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot, link->freezeStatus(f.lead).error);
  pump(*link);
  const app::FreezeService::Stats s0 = link->freezeService()->stats();

  // Unrelated: Muted's fader (a drag of 20 steps), Lead's own fader, Grp's fader (after the sum Lead hears).
  for (int i = 0; i < 20; ++i) {
    REQUIRE(f.store.dispatch(SetTrackVolume{f.muted, -1.0f - static_cast<float>(i)}).ok());
    link->flush();
    CHECK(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  }
  REQUIRE(f.store.dispatch(SetTrackVolume{f.lead, -9.0f}).ok());
  REQUIRE(f.store.dispatch(SetTrackVolume{f.grp, -6.0f}).ok());
  link->flush();
  {
    const app::FreezeService::Stats s = link->freezeService()->stats();
    CHECK(s.synced == s0.synced);    // each edit: one render-document compare, equal
    CHECK(s.planned == s0.planned);  // nothing serialised
    CHECK(s.started == s0.started);
  }
  CHECK(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  CHECK(link->freezeStatus(f.lead).state == app::FreezeState::Ready);

  // What reaches the sum: Mos's fader. Stale at once (live), and the burst is planned and rendered once.
  for (int i = 0; i < 5; ++i) REQUIRE(f.store.dispatch(SetTrackVolume{f.mos, -2.0f - static_cast<float>(i)}).ok());
  link->flush();
  CHECK(link->frozenSlot(f.lead) == app::ProjectLink::kNoSlot);
  CHECK(link->freezeService()->stats().synced == s0.synced + 5);
  REQUIRE(link->waitForFreeze());
  pump(*link);
  REQUIRE(link->waitForFreeze());
  const app::FreezeService::Stats s1 = link->freezeService()->stats();
  CHECK(s1.planned == s0.planned + 1);
  CHECK(s1.started == s0.started + 1);
  CHECK(link->frozenSlot(f.lead) != app::ProjectLink::kNoSlot);
  link.reset();
  fs::remove_all(dir);
}

TEST_CASE("AU.app M6, M5, L7: a new cache folder gets a copy of the playing render on the service thread (it keeps "
          "playing); the first job sweeps strays; another build's cache or a rewritten sample moves the key") {
  playback_fixture::Fixture f;
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.lead, true}).ok());
  const fs::path a = freshDir("copy_a"), b = freshDir("copy_b");
  const fs::path ca = a / "cache" / "freeze", cb = b / "cache" / "freeze";
  fs::create_directories(ca);
  std::ofstream(ca / "99-48000-0123456789abcdef.wav") << "stray";     // no .json names it
  std::ofstream(ca / "7-48000-0123456789abcdef.wav.part") << "half";  // an interrupted render
  // (Strays are an hour old, in a saved project: fresh ones may be another pqdaw's. tests/app/test_freeze_cache.cpp has what stays.)
  REQUIRE(saveProject(u8(a), *f.snap()).ok());
  for (const char* n : {"99-48000-0123456789abcdef.wav", "7-48000-0123456789abcdef.wav.part"})
    fs::last_write_time(ca / n, fs::file_time_type::clock::now() - std::chrono::hours(2));
  app::FreezeService::Options o;
  o.jit = false;
  o.unused.unsavedRoot = a / "Unsaved";
  o.unused.otherInstance = [] { return false; };
  auto svc = std::make_unique<app::FreezeService>(o);
  (void)svc->sync(f.snap(), u8(a), u8(a), true);
  REQUIRE(svc->waitIdle(120.0));
  CHECK(svc->takeResults());
  std::vector<app::FreezeService::Render> r = svc->renders();
  REQUIRE(r.size() == 1);
  CHECK(r[0].current);
  const fs::path inA = ofU8(r[0].path);
  CHECK(inA.parent_path() == ca);
  CHECK_FALSE(fs::exists(ca / "99-48000-0123456789abcdef.wav"));
  CHECK_FALSE(fs::exists(ca / "7-48000-0123456789abcdef.wav.part"));
  CHECK(svc->stats().swept == 2);
  CHECK(svc->stats().started == 1);

  // Save As: the folder moves, the document does not. The render keeps playing; the copy happens on the thread.
  CHECK_FALSE(svc->sync(f.snap(), u8(b), u8(b), false));
  CHECK(svc->renders().at(0).current);
  CHECK(svc->status(f.lead).state == app::FreezeState::Ready);
  REQUIRE(svc->waitIdle(120.0));
  CHECK(svc->takeResults());
  r = svc->renders();
  REQUIRE(r.size() == 1);
  CHECK(r[0].current);
  CHECK(ofU8(r[0].path).parent_path() == cb);
  CHECK(fs::exists(cb / (std::to_string(f.lead.value) + ".json")));
  CHECK(fs::exists(inA));  // the old folder's cache keeps its file
  CHECK(svc->stats().started == 1);
  CHECK(svc->stats().cacheHits == 1);
  svc.reset();

  // L7: the key names the executable: a `.json` another build wrote does not match.
  const auto plan = app::planFreeze(*f.snap(), f.lead, 48000.0);
  REQUIRE(plan.ok());
  CHECK(plan->key.engine == jit::binaryHash());
  CHECK(plan->key.engine != 0);
  {
    const fs::path meta = cb / (std::to_string(f.lead.value) + ".json");
    std::ifstream in(meta);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    const size_t at = text.find(app::hex64(plan->key.engine));
    REQUIRE(at != std::string::npos);
    text.replace(at, 16, "0000000000000001");
    std::ofstream(meta, std::ios::trunc) << text;
  }
  svc = std::make_unique<app::FreezeService>(o);
  (void)svc->sync(f.snap(), u8(b), u8(b), true);
  REQUIRE(svc->waitIdle(120.0));
  CHECK(svc->stats().cacheHits == 0);
  CHECK(svc->stats().started == 1);
  svc.reset();

  // L7: a sample overwritten in place moves the key (its size and write time), not the document's hash.
  {
    const fs::path wav = a / "x.wav";
    REQUIRE(media::writeWav(wav, {std::vector<float>(100, 0.1f)}, 48000).ok());
    SampleRef s;
    s.id = f.store.ids().sample();
    s.path = "x.wav";
    s.size = fs::file_size(wav);
    s.frames = 100;
    s.channels = 1;
    DocumentStore st(f.snap());
    REQUIRE(st.dispatch(AddSample{s}).ok());
    const auto k1 = app::planDocument(st.current(), 48000.0, u8(a));
    REQUIRE(k1.ok());
    REQUIRE(media::writeWav(wav, {std::vector<float>(200, 0.2f)}, 48000).ok());
    const auto k2 = app::planDocument(st.current(), 48000.0, u8(a));
    REQUIRE(k2.ok());
    CHECK(k1->key.content == k2->key.content);
    CHECK(k1->key.samples != k2->key.samples);
  }
  fs::remove_all(a);
  fs::remove_all(b);
}

// Audit 12-24 app-4: one thread renders for both. A held render of a sleeping track stood in it until the hold ended.
TEST_CASE("app-4 freeze: a held render of a sleeping track lets a frozen track's go first, and is made once nothing holds it") {
  playback_fixture::Fixture f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const fs::path dir = freshDir("held");
  std::atomic<app::FreezeService*> hold{nullptr};
  app::FreezeService::Options o;
  o.jit = false;
  // Asked on the service's thread right before a sleeping track's render: held from its first block on.
  o.freeBytes = [&](const fs::path&) {
    if (app::FreezeService* s = hold.exchange(nullptr)) s->holdSleepRenders(true);
    return 100ull << 30;
  };
  bool loop = true;
  SUBCASE("a loop") {}
  SUBCASE("the whole song") { loop = false; }
  {
    app::FreezeService s(o);
    const auto within = [](double seconds, const auto& done) {
      const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
      while (!done() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      return done();
    };
    app::FreezeService::SleepRequest rq;
    rq.track = f.lead;
    rq.document = std::make_shared<const Project>(*app::freezeDocument(*f.snap(), f.lead));
    rq.loop = loop;
    rq.to = loop ? kTicksPerWhole : 0;
    rq.dir = (dir / "sleep").string();
    hold = &s;
    s.requestSleepRender(rq);
    REQUIRE(within(60.0, [&] { return s.stats().started == 1 && hold.load() == nullptr; }));
    CHECK_FALSE(s.waitIdle(0.2));  // it stands still
    CHECK(s.stats().cancelled == 0);
    const auto goesOn = [&] {
      s.holdSleepRenders(false);
      REQUIRE(s.waitIdle(60.0));
      const auto got = s.takeSleepResults();
      REQUIRE(got.size() == 1);
      REQUIRE_MESSAGE(got[0].ok, got[0].error);
      CHECK_FALSE(got[0].cached);
      CHECK(fs::exists(got[0].file.path));
    };
    SUBCASE("a track is frozen while the hold is on") {
      REQUIRE(f.store.dispatch(SetTrackFrozen{f.mos, true}).ok());
      (void)s.sync(f.snap(), dir.string(), dir.string(), false);
      REQUIRE(within(60.0, [&] {
        (void)s.takeResults();
        return s.status(f.mos).state != app::FreezeState::Rendering;
      }));
      CHECK_MESSAGE(s.status(f.mos).state == app::FreezeState::Ready, s.status(f.mos).error);
      CHECK(s.stats().cancelled == 1);
      CHECK(s.takeSleepResults().empty());  // still asked for
      CHECK_FALSE(s.waitIdle(0.1));
      goesOn();
    }
    SUBCASE("the project goes behind another") {
      s.setBehind(true);
      REQUIRE(within(60.0, [&] { return s.stats().cancelled == 1; }));
      CHECK(s.takeSleepResults().empty());
      CHECK_FALSE(s.waitIdle(0.1));
      CHECK(s.stats().started == 1);  // (given up once, not again and again)
      s.setBehind(false);
      goesOn();
    }
    SUBCASE("the hold ends: it goes on where it was") {
      goesOn();
      CHECK(s.stats().started == 1);
      CHECK(s.stats().cancelled == 0);
    }
    SUBCASE("it is no longer wanted") {
      s.dropSleepRender(f.lead);
      CHECK(s.waitIdle(60.0));
      CHECK(s.takeSleepResults().empty());
      CHECK(fs::is_empty(dir / "sleep"));
    }
    SUBCASE("the service ends") {}
  }
  std::error_code ec;
  fs::remove_all(dir, ec);
}

TEST_CASE("AU.app M2: a freeze render and an export past the RIFF limit are RF64 and read back whole") {
  app::setLongWavLimitForTests(64 * 1024);  // stands for 4 GiB
  struct Restore {
    ~Restore() { app::setLongWavLimitForTests(0); }
  } restore;
  playback_fixture::Fixture f;
  const fs::path dir = freshDir("rf64");
  const auto plan = app::planFreeze(*f.snap(), f.lead, 48000.0);
  REQUIRE(plan.ok());
  app::OwnRenderRequest rq;
  rq.project = plan->project;
  rq.track = f.lead;
  rq.to = 2 * kTicksPerWhole;
  rq.tailMaxSeconds = 0.0;
  rq.file = dir / "own.wav";
  rq.jit = false;
  const auto own = app::renderTrackOwn(rq);
  REQUIRE_MESSAGE(own.ok(), (own.ok() ? std::string() : own.error().message));
  const auto info = media::probe(rq.file);
  REQUIRE(info.ok());
  CHECK(info->container == media::Container::Rf64);
  CHECK(info->frames == own->frames);
  const auto back = media::readWav(rq.file);
  REQUIRE(back.ok());
  CHECK(back->frames() == own->frames);

  // An export (32f, normalized: pass 2 reads the RF64 temp through the decoder and writes an RF64 file).
  app::ExportRequest e;
  e.snapshot = f.snap();
  e.to = 2 * kTicksPerWhole;
  e.bits = app::ExportBits::Float32;
  e.normalize = true;
  e.folder = dir;
  e.baseName = "Song";
  e.jit = false;
  const auto rep = app::runExport(e);
  REQUIRE_MESSAGE(rep.ok(), (rep.ok() ? std::string() : rep.error().message));
  REQUIRE(rep->files.size() == 1);
  const auto out = media::probe(rep->files[0].path);
  REQUIRE(out.ok());
  CHECK(out->container == media::Container::Rf64);
  const auto wav = media::readWav(rep->files[0].path);
  REQUIRE(wav.ok());
  CHECK(wav->frames() == rep->frames);
  fs::remove_all(dir);
}

// ---- FZ.5: sound that comes or goes without a cable between blocks ---------------------------------------------------

namespace {

// A Send X or Return X block naming return `bus`, at the end of `t`'s path.
DeviceId busBlock(DocumentStore& s, TrackId t, bool send, TrackId bus) {
  const DeviceId d = test_blocks::appendAfter(s, t, std::string(send ? kBusSendDevice : kBusReturnDevice));
  REQUIRE(s.dispatch(SetDeviceSetting{d, std::string(kBusSetting), static_cast<double>(bus.value)}).ok());
  return d;
}

// The Gain of Utility `util`, moved to -9 dB.
Command quieter(const Project& p, DeviceId util) {
  auto e = ops::setDeviceParamValue(p, playback_fixture::unitsLibrary(), test_blocks::member(p, util, "Gain"), std::string(kValueParam), -9.0);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  return e->command;
}

// An audio track that hears `source` (a cable's start) under Monitor In.
TrackId listener(DocumentStore& s, Wire source) {
  auto made = ops::createTrack(*s.current(), s.ids(), TrackKind::Audio, {}, "In");
  test_blocks::dispatchEdit(s, made);
  const TrackId in = made->tracks.at(0);
  source.id = s.ids().wire();
  source.recordInput = in;
  REQUIRE(s.dispatch(AddWire{source}).ok());
  REQUIRE(s.dispatch(SetTrackMonitor{in, MonitorMode::In}).ok());
  return in;
}

struct FreezeRig {
  playback_fixture::Fixture f;
  fs::path dir;
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub{};
  FreezeRig(const std::string& name, const std::function<void(playback_fixture::Fixture&)>& edit) : dir(freshDir(name)) {
    f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    edit(f);
    link = makeLink(f.snap(), dir);
    sub = f.store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
  }
  ~FreezeRig() {
    f.store.unsubscribe(sub);
    link.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  static constexpr Ticks kTo = 2 * kTicksPerWhole;
  Channels of(TrackId t) { return busOf(*link, *f.snap(), kTo, link->trackOutBus(t)); }
  Heard both(TrackId t) { return heard(*link, *f.snap(), kTo, link->trackOutBus(t)); }
  void run(const Command& c) {
    pump(*link);
    const Status s = f.store.dispatch(c);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
    link->flush();
  }
  void ready(TrackId t) {
    REQUIRE(link->waitForFreeze());
    pump(*link);
    REQUIRE_MESSAGE(link->frozenSlot(t) != app::ProjectLink::kNoSlot, link->freezeStatus(t).error);
    REQUIRE_MESSAGE(link->stats().compileErrors == 0, link->lastError());  // (the engine would play on what it had)
  }
  // Frozen, `t` and the master sound as live; what `move` moves makes the render stale, and the next one right again.
  void check(TrackId t, const Command& move) {
    const auto [own, all] = both(t);
    run(SetTrackFrozen{t, true});
    ready(t);
    const Heard frozen = both(t);
    const double db = nullDb(own, frozen.own), dbAll = nullDb(all, frozen.all);
    MESSAGE("frozen vs live: its out " << db << " dB, the master " << dbAll << " dB");
    CHECK(db <= -100.0);
    CHECK(dbAll <= -100.0);
    run(move);
    CHECK(link->frozenSlot(t) == app::ProjectLink::kNoSlot);  // stale at once: it plays live
    ready(t);
    const Channels again = of(t);
    CHECK(nullDb(own, again) > -40.0);  // (it was heard)
    run(SetTrackFrozen{t, false});
    CHECK(nullDb(of(t), again) <= -100.0);
  }
};

}  // namespace

TEST_CASE("VS.15: lanes behind a latent device wait for the sound, live and frozen: the track sounds the same whatever the latency") {
  for (const bool shown : {false, true}) {  // (a scope of the automated knob)
    CAPTURE(shown);
    test_blocks::LatentLanes on;
    FreezeRig r("latent_lanes", [&](playback_fixture::Fixture& f) { on = test_blocks::latentLanes(f.store, f.lead, 0.0, shown); });
    const Channels prompt = r.of(r.f.lead);
    app::FreezeKey was;
    for (const double frames : {4800.0, 9600.0}) {
      CAPTURE(frames);
      r.run(test_blocks::setLatency(r.f.store, on.latent, frames));
      const auto plan = app::planFreeze(*r.f.snap(), r.f.lead, 48000.0);
      REQUIRE(plan.ok());
      CHECK_FALSE(plan->key == was);
      was = plan->key;
      const Channels live = r.of(r.f.lead);
      r.run(SetTrackFrozen{r.f.lead, true});
      CHECK(r.link->frozenSlot(r.f.lead) == app::ProjectLink::kNoSlot);  // (no render of another latency)
      r.ready(r.f.lead);
      const double late = nullDb(prompt, live), frozen = nullDb(live, r.of(r.f.lead));
      MESSAGE("late vs prompt " << late << " dB, frozen vs live " << frozen << " dB");
      CHECK(late <= -100.0);
      CHECK(frozen <= -100.0);
      r.run(SetTrackFrozen{r.f.lead, false});
    }
  }
}

TEST_CASE("VS.15: a pad keyed by a late track, and a rack with a latent chain at a track's end: the same sound without the latency, frozen and exported") {
  const auto edit = [](playback_fixture::Fixture& f, const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(f.store.dispatch(e->command).ok());
    return *e;
  };
  DeviceId late, gain;
  const auto check = [&](FreezeRig& r, TrackId t) {
    r.run(test_blocks::setLatency(r.f.store, late, 0.0));
    const Channels prompt = r.of(t), promptAll = master(*r.link, *r.f.snap(), r.kTo);
    r.run(test_blocks::setLatency(r.f.store, late, 4800.0));
    CHECK(r.link->outputLatency() == 4800);
    const Channels live = r.of(t), all = master(*r.link, *r.f.snap(), r.kTo);
    const double aligned = nullDb(prompt, live), alignedAll = nullDb(promptAll, all);
    // The export of it, by a link of its own: the master, and the track's stem.
    app::ExportRequest q;
    q.snapshot = r.f.snap();
    q.from = 0, q.to = r.kTo;
    q.bits = app::ExportBits::Float32;
    q.folder = r.dir / "export";
    fs::create_directories(q.folder);
    q.jit = false;
    q.baseName = "Master";
    const auto written = [&] {
      const auto rep = app::runExport(q);
      REQUIRE_MESSAGE(rep.ok(), (rep.ok() ? std::string() : rep.error().message));
      const auto file = std::find_if(rep->files.begin(), rep->files.end(), [&](const app::ExportedFile& x) { return q.what != app::ExportWhat::Stems || x.track == t; });
      REQUIRE(file != rep->files.end());
      auto wav = media::readWav(file->path);
      REQUIRE(wav.ok());
      return std::move(wav->channels);
    };
    const double exported = nullDb(all, written());
    q.what = app::ExportWhat::Stems, q.baseName = "Stems";
    const double stem = nullDb(live, written());
    MESSAGE("late vs prompt: the track " << aligned << " dB, the master " << alignedAll << " dB; exported vs live: the master " << exported << " dB, the stem " << stem << " dB");
    CHECK(aligned <= -100.0);
    CHECK(alignedAll <= -100.0);
    CHECK(exported <= -100.0);
    CHECK(stem <= -100.0);
  };
  const auto frozen = [](FreezeRig& r, TrackId t) {
    const Channels own = r.of(t), all = master(*r.link, *r.f.snap(), r.kTo);
    r.run(SetTrackFrozen{t, true});
    r.ready(t);
    const double db = nullDb(own, r.of(t)), dbAll = nullDb(all, master(*r.link, *r.f.snap(), r.kTo));
    MESSAGE("frozen vs live: its out " << db << " dB, the master " << dbAll << " dB");
    CHECK(db <= -100.0);
    CHECK(dbAll <= -100.0);
    r.run(SetTrackFrozen{t, false});
  };
  for (const bool shared : {false, true}) {  // two instruments are never one unit; an audio track that keys the pad is one with it
    CAPTURE(shared);
    TrackId key;
    FreezeRig r(shared ? "late_key_shared" : "late_key", [&](playback_fixture::Fixture& f) {
      Wire from;
      from.mixerOut = f.mos;
      key = shared ? listener(f.store, from) : f.mos;
      late = test_blocks::appendAfter(f.store, key, "atom:latency");
      gain = test_blocks::appendAfter(f.store, key, "module:utility");
      const DeviceId comp = test_blocks::appendAfter(f.store, f.lead, "module:compressor");
      DeviceId on, sidechain;
      for (const Device* d : groupMembers(findTrackPtr(*f.snap(), f.lead)->devices, comp))
        if (d->name == "Sidechain") (isValueDevice(*d) ? on : sidechain) = d->id;
      REQUIRE(on.valid());
      REQUIRE(sidechain.valid());
      REQUIRE(f.store.dispatch(SetDeviceParam{on, std::string(kValueParam), 1.0}).ok());
      (void)edit(f, ops::connectWire(*f.snap(), f.store.ids(), gain, std::string(kMainPort), sidechain, std::string(kMainPort)));
    });
    check(r, r.f.lead);
    frozen(r, key);
    r.check(r.f.lead, quieter(*r.f.snap(), gain));
  }
  {
    FreezeRig r("late_chain", [&](playback_fixture::Fixture& f) {
      const DeviceId rack = edit(f, ops::addRack(*f.snap(), f.store.ids(), f.lead, false)).devices.at(0);
      (void)edit(f, ops::addChainWithDevice(*f.snap(), f.store.ids(), rack, "atom:latency", DeviceKind::AudioEffect));
      for (const DevicePtr& d : findTrackPtr(*f.snap(), f.lead)->devices)
        if (d->patch == "atom:latency") late = d->id;
      REQUIRE(late.valid());
    });
    check(r, r.f.lead);
    frozen(r, r.f.lead);
  }
}

TEST_CASE("FZ.5: a frozen track with a Return X block holds the return's sum: the mixers' sends and the Send X blocks") {
  SUBCASE("a mixer send") {
    FreezeRig r("return_send", [](playback_fixture::Fixture& f) { (void)busBlock(f.store, f.mos, false, f.echo); });
    r.check(r.f.mos, SetTrackVolume{r.f.lead, -9.0f});
  }
  SUBCASE("a Send X block, of a muted track") {
    DeviceId gain;
    FreezeRig r("return_node", [&](playback_fixture::Fixture& f) {
      REQUIRE(f.store.dispatch(SetSendLevel{f.lead, f.echo, kMinVolumeDb}).ok());
      gain = test_blocks::addModule(f.store, f.muted, "utility");
      (void)busBlock(f.store, f.muted, true, f.echo);
      (void)busBlock(f.store, f.mos, false, f.echo);
    });
    r.check(r.f.mos, quieter(*r.f.snap(), gain));
  }
  SUBCASE("a return that is off comes on") {
    FreezeRig r("return_off", [](playback_fixture::Fixture& f) {
      (void)busBlock(f.store, f.mos, false, f.echo);
      REQUIRE(f.store.dispatch(SetTrackActive{f.echo, false}).ok());
    });
    r.run(SetTrackFrozen{r.f.mos, true});
    REQUIRE(r.link->waitForFreeze());
    CHECK_MESSAGE(r.link->freezeStatus(r.f.mos).state == app::FreezeState::Ready, r.link->freezeStatus(r.f.mos).error);  // (silence)
    r.run(SetTrackActive{r.f.echo, true});
    CHECK(r.link->frozenSlot(r.f.mos) == app::ProjectLink::kNoSlot);
    r.ready(r.f.mos);
    const Channels frozen = r.of(r.f.mos);
    r.run(SetTrackFrozen{r.f.mos, false});
    CHECK(nullDb(r.of(r.f.mos), frozen) <= -100.0);
  }
}

TEST_CASE("FZ.5: a frozen track with a Send X block still feeds the return, before its own fader and mute") {
  for (const bool mute : {false, true}) {
    CAPTURE(mute);
    FreezeRig r("send_node", [&](playback_fixture::Fixture& f) {
      REQUIRE(f.store.dispatch(SetSendLevel{f.lead, f.echo, kMinVolumeDb}).ok());
      (void)busBlock(f.store, f.lead, true, f.echo);
      REQUIRE(f.store.dispatch(SetTrackMute{f.lead, mute}).ok());
    });
    const auto [echo, all] = r.both(r.f.echo);
    r.run(SetTrackFrozen{r.f.lead, true});
    r.ready(r.f.lead);
    const Heard frozen = r.both(r.f.echo);
    CHECK(nullDb(echo, frozen.own) <= -100.0);
    CHECK(nullDb(all, frozen.all) <= -100.0);
  }
}

TEST_CASE("VS.11: a frozen track with a dynamic band holds what its sidechain heard through an Audio In or a Send X") {
  // Mos's band turns 18 dB down with the sound of track `source`, which is Lead's by another way than a cable from it.
  const auto band = [](playback_fixture::Fixture& f, TrackId source) {
    DocumentStore& s = f.store;
    const auto run = [&](const ops::EditResult& e) {
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(s.dispatch(e->command).ok());
      return *e;
    };
    const DeviceId eq = test_blocks::addModule(s, f.mos, "eq");
    const DeviceId b = run(ops::addBand(*s.current(), s.ids(), eq, 0, 4, 300.0, -18.0)).devices.at(0);
    run(ops::setBandDynamic(*s.current(), s.ids(), b, true, -34.0));
    const DeviceId in = bandInfo(*s.current(), b)->sidechain;
    std::vector<ops::CableSource> from = ops::cableSources(*s.current(), f.mos, in);
    std::erase_if(from, [&](const ops::CableSource& c) { return c.track != source; });
    REQUIRE_FALSE(from.empty());
    run(ops::setCableSource(*s.current(), s.ids(), &playback_fixture::unitsLibrary(), in, std::string(kMainPort), from.front().ends));
  };
  SUBCASE("a track that hears Lead") {
    FreezeRig r("dynamic_in", [&](playback_fixture::Fixture& f) {
      Wire w;
      w.mixerOut = f.lead;
      band(f, listener(f.store, w));
    });
    r.check(r.f.mos, SetTrackVolume{r.f.lead, -15.0f});
  }
  SUBCASE("a return that Lead's Send X feeds") {
    DeviceId gain;
    FreezeRig r("dynamic_send", [&](playback_fixture::Fixture& f) {
      REQUIRE(f.store.dispatch(SetSendLevel{f.lead, f.echo, kMinVolumeDb}).ok());
      gain = test_blocks::addModule(f.store, f.lead, "utility");
      (void)busBlock(f.store, f.lead, true, f.echo);
      band(f, f.echo);
    });
    r.check(r.f.mos, quieter(*r.f.snap(), gain));
  }
}

TEST_CASE("FZ.5: a frozen audio track holds what its Audio In hears under Monitor In") {
  auto from = [](TrackId t) {
    Wire w;
    w.mixerOut = t;
    return w;
  };
  TrackId in;
  SUBCASE("a track after its mixer") {
    FreezeRig r("in_track", [&](playback_fixture::Fixture& f) { in = listener(f.store, from(f.lead)); });
    r.check(in, SetTrackVolume{r.f.lead, -9.0f});
  }
  SUBCASE("a group after its mixer") {
    FreezeRig r("in_group", [&](playback_fixture::Fixture& f) { in = listener(f.store, from(f.grp)); });
    r.check(in, SetTrackVolume{r.f.mos, -9.0f});
  }
  SUBCASE("the master (Resampling)") {
    FreezeRig r("in_master", [&](playback_fixture::Fixture& f) { in = listener(f.store, from(f.master)); });
    r.check(in, SetTrackVolume{r.f.master, -9.0f});
  }
  SUBCASE("a block") {
    DeviceId util;
    FreezeRig r("in_block", [&](playback_fixture::Fixture& f) {
      util = test_blocks::addModule(f.store, f.lead, "utility");
      Wire w;
      w.from = util;
      in = listener(f.store, w);
    });
    r.check(in, quieter(*r.f.snap(), util));
  }
  SUBCASE("not monitored: its clips only, and the source's fader is not in the render") {
    FreezeRig r("in_auto", [&](playback_fixture::Fixture& f) {
      in = listener(f.store, from(f.lead));
      REQUIRE(f.store.dispatch(SetTrackMonitor{in, MonitorMode::Auto}).ok());
    });
    const auto a = app::freezeDocument(*r.f.snap(), in);
    REQUIRE(a.has_value());
    CHECK(findTrackPtr(*a, r.f.lead) == nullptr);
    CHECK(wiresOf(*a).size() <= 1);  // (its main path)
  }
}

TEST_CASE("FZ.5: a track that hears a live input says so instead of holding silence") {
  TrackId in;
  FreezeRig r("in_ext", [&](playback_fixture::Fixture& f) {
    auto made = ops::createTrack(*f.snap(), f.store.ids(), TrackKind::Audio, {}, "In");
    test_blocks::dispatchEdit(f.store, made);
    in = made->tracks.at(0);
    REQUIRE(f.store.dispatch(SetTrackAudioInput{in, AudioInput{0, 2}}).ok());
    REQUIRE(f.store.dispatch(SetTrackMonitor{in, MonitorMode::In}).ok());
  });
  r.run(SetTrackFrozen{in, true});
  REQUIRE(r.link->waitForFreeze());
  CHECK(r.link->freezeStatus(in).state == app::FreezeState::Failed);
  CHECK(r.link->freezeStatus(in).error.find("live input") != std::string::npos);
  CHECK(r.link->frozenSlot(in) == app::ProjectLink::kNoSlot);  // it plays live
  r.run(SetTrackMonitor{in, MonitorMode::Off});
  REQUIRE(r.link->waitForFreeze());
  CHECK(r.link->freezeStatus(in).state == app::FreezeState::Ready);
}

// GR.15 (user 2026-12-22): a groove moves its tracks' automation only when asked. A held note whose gain jumps from -24 dB
// to 0 dB on the off-beat (P / 2: 12 000 frames at 120 BPM), under a groove that plays the off-beat at 2/3 (16 000).
TEST_CASE("GR.15: automation plays where it is written under a groove; with the section's switch on it moves; live, export and frozen") {
  for (const bool moves : {false, true}) {
    CAPTURE(moves);
    playback_fixture::Fixture f;
    f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    IdSource& ids = f.store.ids();
    const TrackId t = ids.track();
    REQUIRE(f.store.dispatch(playback_fixture::midiWithInstrument(ids, t, "Held")).ok());
    const DeviceId gain = test_blocks::member(*f.snap(), test_blocks::addModule(f.store, t, "utility"), "Gain");
    REQUIRE(gain.valid());
    playback_fixture::wireSeries(f.store);
    REQUIRE(f.store.dispatch(AddClip{t, playback_fixture::clip(ids, 0, 4 * kPpq, {playback_fixture::note(ids, 0, 4 * kPpq, 0)}, "c")}).ok());
    const fs::path dir = freshDir("automation_groove");
    auto link = makeLink(f.snap(), dir);
    [[maybe_unused]] const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
    const Ticks to = 2 * kPpq;
    const Channels plain = busOf(*link, *f.snap(), to, link->trackOutBus(t));  // without the lane
    // The frame from which the lane's gain is up: the first 5 ms window that is louder than half of `plain`'s.
    auto jumpOf = [&](const Channels& x) {
      constexpr size_t kWindow = 240;
      REQUIRE(x[0].size() == plain[0].size());
      for (size_t at = 4 * kWindow; at + kWindow <= x[0].size(); at += kWindow) {
        double a = 0.0, b = 0.0;
        for (size_t i = at; i < at + kWindow; ++i) {
          a += static_cast<double>(x[0][i]) * static_cast<double>(x[0][i]);
          b += static_cast<double>(plain[0][i]) * static_cast<double>(plain[0][i]);
        }
        REQUIRE(b > 1e-8);
        if (a > 0.25 * b) return static_cast<double>(at);
      }
      return -1.0;
    };
    AutomationLane l;
    l.id = ids.lane();
    l.param = ParamRef::device(gain, std::string(kValueParam));
    l.paramName = std::string(kValueParam);
    l.points = {{0, -24.0f, 0.0f, ids.breakpoint()}, {kPpq / 2, -24.0f, 0.0f, ids.breakpoint()}, {kPpq / 2, 0.0f, 0.0f, ids.breakpoint()}};
    std::vector<Breakpoint> pts(l.points.begin(), l.points.end());
    knob_positions::lanePositions(*f.snap(), l.param, l.paramName, pts, playback_fixture::unitsLibrary());
    l.points = std::move(pts);
    REQUIRE(f.store.dispatch(AddAutomationLane{t, std::make_shared<const AutomationLane>(std::move(l))}).ok());
    GrooveSlot g;
    g.id = ids.groove();
    g.name = "Swing";
    GrooveSection s{{0, 4 * kPpq}, GrooveLayers{Groove{}, grooveSwing(grooveDivide(kPpq, 2), 1.0 / 3.0)}};
    CHECK_FALSE(s.warpsAutomation);  // the default
    if (moves) s.warpsAutomation = true;
    g.sections = {s};
    REQUIRE(f.store.dispatch(AddGroove{g}).ok());
    REQUIRE(f.store.dispatch(SetTrackGroove{t, GrooveAssignment::mainGroove(g.id)}).ok());
    link->flush();
    const double expected = moves ? 16000.0 : 12000.0;
    const Channels live = busOf(*link, *f.snap(), to, link->trackOutBus(t));  // the export's pass (renderPass)
    MESSAGE("moves " << moves << ": the gain is up at frame " << jumpOf(live));
    CHECK(std::fabs(jumpOf(live) - expected) < 1500.0);  // (the gain's 20 ms smoothing)
    REQUIRE(f.store.dispatch(SetTrackFrozen{t, true}).ok());
    link->flush();
    REQUIRE(link->waitForFreeze());
    REQUIRE_MESSAGE(link->frozenSlot(t) != app::ProjectLink::kNoSlot, link->freezeStatus(t).error);
    CHECK(std::fabs(jumpOf(busOf(*link, *f.snap(), to, link->trackOutBus(t))) - expected) < 1500.0);
    link.reset();
    fs::remove_all(dir);
  }
}
