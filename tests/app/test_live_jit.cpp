// T1b.5 in the DAW: ProjectLink plays a project on interpreted units at once and swaps each unit to its JIT image when
// the background compile (one below-normal worker) delivers it. Played through a NullDevice (the device callback
// path) against a link that never uses the JIT: the output must be identical sample for sample, before, through and
// after the swaps — with the compile held back (a simulated slow compile) while the first second plays, and with an
// edit arriving while JIT images are still pending.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/lower.h"
#include "pq/engine/null_device.h"
#include "pq/jit/compiler.h"

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;

namespace {

struct Gate {  // the simulated compile delay: JIT builds wait here until the test opens it
  std::mutex m;
  std::condition_variable cv;
  bool open = false;
  int waiting = 0;
  static void wait(void* self) {
    Gate& g = *static_cast<Gate*>(self);
    std::unique_lock lock(g.m);
    ++g.waiting;
    g.cv.notify_all();
    g.cv.wait(lock, [&] { return g.open; });
  }
  void release() {
    {
      std::lock_guard lock(m);
      open = true;
    }
    cv.notify_all();
  }
};

std::unique_ptr<ProjectLink> link(const Snapshot& s, bool jit, Gate* gate) {
  LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = jit;
  if (gate != nullptr) {
    c.jitBeforeCompile = &Gate::wait;
    c.jitUser = gate;
  }
  auto l = ProjectLink::create(c, s);
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  return std::move(l.value());
}

struct Player {
  engine::NullDevice dev;
  std::vector<float> out;
  explicit Player(ProjectLink& l) {
    engine::StreamConfig sc;
    sc.sampleRate = 48000;
    sc.bufferFrames = 256;
    sc.outputChannels = 2;
    REQUIRE(dev.open(sc, l.callback()).ok());
  }
  ~Player() { dev.close(); }
  void run(uint32_t blocks) {
    for (uint32_t b = 0; b < blocks; ++b) {
      dev.processBlock();
      for (uint32_t c = 0; c < 2; ++c) out.insert(out.end(), dev.output(c), dev.output(c) + 256);
    }
  }
};

uint32_t unitsOn(ProjectLink& l, engine::ImageBackend b) {
  engine::ProjectProgram* p = l.engine().program();
  uint32_t n = 0;
  for (uint32_t u = 0; u < p->numUnits(); ++u) n += p->current(u) != nullptr && p->current(u)->io().backend == b;
  return n;
}

size_t firstDifference(const std::vector<float>& a, const std::vector<float>& b) {
  REQUIRE(a.size() == b.size());
  for (size_t i = 0; i < a.size(); ++i)
    if (std::memcmp(&a[i], &b[i], sizeof(float)) != 0) return i;
  return a.size();
}

}  // namespace

TEST_CASE("T1b.5: live playback (NullDevice) starts interpreted and swaps every unit to its background JIT image, sample-exact") {
  playback_fixture::Fixture fj, fi;
  Gate gate;
  auto lj = link(fj.snap(), true, &gate), li = link(fi.snap(), false, nullptr);
  [[maybe_unused]] const ListenerId sj = fj.store.subscribe([&](const StoreEvent& e) { lj->onDocumentChange(e); });
  [[maybe_unused]] const ListenerId si = fi.store.subscribe([&](const StoreEvent& e) { li->onDocumentChange(e); });
  const uint32_t units = lj->engine().program()->numUnits();
  REQUIRE(units >= 5);
  Player pj(*lj), pi(*li);
  lj->play(0);
  li->play(0);
  pj.run(188);  // 1 s: every unit plays interpreted while the JIT is held back
  pi.run(188);
  {
    std::unique_lock lock(gate.m);
    REQUIRE(gate.cv.wait_for(lock, std::chrono::seconds(30), [&] { return gate.waiting >= 1; }));
  }
  CHECK(lj->jitStats().wanted == units);
  CHECK(lj->jitStats().published == 0);
  CHECK(unitsOn(*lj, engine::ImageBackend::Interpreter) == units);
  // A structural edit meanwhile (a new track: a topology change compiling 3 units, interpreted, audible at once): the
  // JIT wants are renewed for the new schedules; the in-flight one may come back stale.
  REQUIRE(fj.store.dispatch(playback_fixture::midiWithInstrument(fj.store.ids(), fj.store.ids().track(), "New")).ok());
  playback_fixture::wireSeries(fj.store);  // TX.all-free: wired in series
  REQUIRE(fi.store.dispatch(playback_fixture::midiWithInstrument(fi.store.ids(), fi.store.ids().track(), "New")).ok());
  playback_fixture::wireSeries(fi.store);  // TX.all-free: wired in series
  lj->flush();
  li->flush();
  pj.run(94);
  pi.run(94);
  const uint32_t unitsAfter = lj->engine().program()->numUnits();
  CHECK(unitsAfter == units + 1);
  gate.release();
  REQUIRE(lj->waitForJit(120.0));
  const app::JitStats js = lj->jitStats();
  CHECK(js.errors == 0);
  CHECK(js.published == unitsAfter);
  CHECK(js.built == js.published + js.stale);
  pj.run(376);  // 2 s more: the JIT images become current at the first of these device blocks
  pi.run(376);
  CHECK(unitsOn(*lj, engine::ImageBackend::Jit) == unitsAfter);
  CHECK(unitsOn(*li, engine::ImageBackend::Interpreter) == unitsAfter);
  const size_t d = firstDifference(pj.out, pi.out);
  CHECK_MESSAGE(d == pj.out.size(), "first difference at device frame " << d / 512 * 256 + d % 256);
  float peak = 0.0f;
  for (float v : pj.out) peak = std::max(peak, std::fabs(v));
  CHECK(peak > 0.01f);
  MESSAGE("JIT: " << js.built << " images in " << lj->jitStats().totalCompileMs << " ms (background), " << js.stale
                  << " stale");
}

// T1b.x-perf (the T4.12-fix1 follow-up): a unit whose interpreted image would cost more than LinkConfig::
// interpretBudget keeps playing its JIT image through a structural edit until the edit's JIT image arrives; it never
// runs interpreted (here every unit counts as heavy: a budget of ~0). With the default budget this light project
// holds nothing. (Q111 option C rides along: ProjectLink's default backend builds quick first images, refined later.)
TEST_CASE("T1b.x-perf: units above the interpreter budget keep their JIT image through an edit, never run interpreted") {
  for (const float budget : {1e-9f, 0.25f}) {
    CAPTURE(budget);
    playback_fixture::Fixture f;
    LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = true;
    c.interpretBudget = budget;
    auto made = ProjectLink::create(c, f.snap());
    REQUIRE(made.ok());
    ProjectLink& l = *made.value();
    [[maybe_unused]] const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { l.onDocumentChange(e); });
    Player p(l);
    l.play(0);
    p.run(10);
    REQUIRE(l.waitForJit(120.0));
    p.run(20);
    const uint32_t units = l.engine().program()->numUnits();
    REQUIRE(unitsOn(l, engine::ImageBackend::Jit) == units);
    // A structural edit of one track (a unit update, not a topology change).
    (void)test_blocks::addModule(f.store, f.lead, "utility");  // GU.11: a module on Lead's path
    l.flush();
    uint32_t interpretedBlocks = 0;
    for (int b = 0; b < 400; ++b) {
      p.run(1);
      interpretedBlocks += unitsOn(l, engine::ImageBackend::Interpreter) > 0 ? 1u : 0u;
      if (b == 200) REQUIRE(l.waitForJit(120.0));
    }
    CHECK(unitsOn(l, engine::ImageBackend::Jit) == units);
    const app::JitStats js = l.jitStats();
    CHECK(js.errors == 0);
    CHECK(js.refineErrors == 0);
    if (budget < 1e-6f) {
      CHECK(l.stats().heldForJit >= 1);
      CHECK(interpretedBlocks == 0);  // the edited unit went from its old JIT image straight to the new one
    } else {
      CHECK(l.stats().heldForJit == 0);  // the default budget: the edit plays interpreted at once, as before
      CHECK(interpretedBlocks > 0);
    }
  }
}

// Was (T1b.5): a track whose generated patch text changed (a new return added a send to every main track) was
// re-parsed with its previous parse to keep its NodeIds. Since T3.17-fix2 the lowering builds IR with NodeIds from
// document ids and a new return does not change any track's patch: this checks that instead.
TEST_CASE("lowering: a new return leaves every track patch as it was; NodeIds come from document ids") {
  auto lib = app::loadDeviceLibrary();
  REQUIRE(lib.ok());
  playback_fixture::Fixture f;
  LowerOptions lo;
  lo.library = &(*lib)->library();
  uint32_t nextSlot = 0;
  lo.slotOf = [&](TrackId) { return nextSlot++; };
  auto a = lower(*f.snap(), lo);
  REQUIRE(a.ok());
  REQUIRE(f.store.dispatch(AddTrack{playback_fixture::track(f.store.ids().track(), TrackKind::Return, "Verb"), {}, kAppend}).ok());
  playback_fixture::wireSeries(f.store);  // TX.all-free: wired in series
  auto b = lower(*f.snap(), lo, &a.value());
  REQUIRE(b.ok());
  auto patchOf = [&](const LoweredProject& lp, TrackId id) -> const graph::Patch& {
    for (size_t i = 0; i < lp.trackIds.size(); ++i)
      if (lp.trackIds[i] == id) return lp.patches[i]->patch;
    FAIL("no track");
    return lp.patches[0]->patch;
  };
  // T3.17-fix2 (M3 review H2): the return set is not part of a track's patch, so a new return changes no track patch
  // at all (shared, so not recompiled); the old return's sends keep their nodes.
  for (const TrackId t : {f.lead, f.grp, f.mos, f.muted}) CHECK(&patchOf(a.value(), t) == &patchOf(b.value(), t));
  CHECK(&patchOf(a.value(), f.echo) == &patchOf(b.value(), f.echo));
  // The master's patch too (its unit composes one more input wire: that unit recompiles, not the patch).
  CHECK(&patchOf(a.value(), f.master) == &patchOf(b.value(), f.master));
  // NodeIds come from document ids: the same node of the same entity has the same id in every lowering, whatever
  // was lowered before (here: lowered without a previous project).
  auto c = lower(*f.snap(), lo);
  REQUIRE(c.ok());
  const graph::Patch& fresh = patchOf(c.value(), f.lead);
  const graph::Patch& kept = patchOf(b.value(), f.lead);
  REQUIRE(fresh.nodeCount() == kept.nodeCount());
  for (graph::NodeIndex n = 0; n < fresh.nodeCount(); ++n) CHECK(fresh.node(n).id == kept.node(n).id);
  // A send's nodes in the return carry the sender's id.
  const graph::Patch& echo = patchOf(b.value(), f.echo);
  bool found = false;
  for (graph::NodeIndex n = 0; n < echo.nodeCount(); ++n)
    if (echo.nodeName(n) == "s" + std::to_string(f.lead.value))
      found = echo.node(n).id.value == nodeIdFor(NodeRole::SendInput, f.lead.value, 0);
  CHECK(found);
}

// ---- M4 review M1–M3: JIT delivery ----------------------------------------------------------------------------------

namespace {

// Drives the engine block by block on the test thread (the audio thread), sleeping between blocks so the compile
// worker and the JIT worker run; checks of what the units play happen between blocks, on this thread.
struct Stepper {
  ProjectLink& link;
  bool flushEach = false;  // compileThread = false: flush() publishes deferred / parked work
  std::string watch;       // a unit (by name) whose interpreted blocks are counted
  uint32_t interpretedBlocks = 0;
  int64_t time = 0;
  std::vector<float> l = std::vector<float>(64), r = std::vector<float>(64);
  void step() {
    float* ch[2] = {l.data(), r.data()};
    link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, 64, time});
    time += 64;
    if (!watch.empty()) {
      engine::ProjectProgram& p = *link.engine().program();
      for (uint32_t u = 0; u < p.numUnits(); ++u)
        if (p.layout().units[u].name == watch && p.current(u) != nullptr &&
            p.current(u)->io().backend == engine::ImageBackend::Interpreter)
          ++interpretedBlocks;
    }
  }
  template <class F>
  bool until(F&& f, double seconds) {
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
      step();
      if (flushEach) link.flush();
      if (f()) return true;
      if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() > seconds) return false;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
};

// What identifies the program a unit runs (by unit name): its params, inputs and outputs.
struct Shape {
  size_t params = 0, in = 0, out = 0;
  bool jit = false;
  friend bool operator==(const Shape& a, const Shape& b) { return a.params == b.params && a.in == b.in && a.out == b.out; }
};
std::map<std::string, Shape> shapes(engine::ProjectProgram& p) {
  std::map<std::string, Shape> m;
  for (uint32_t u = 0; u < p.numUnits(); ++u) {
    const engine::ProgramImage* img = p.current(u);
    if (img == nullptr) continue;
    m[p.layout().units[u].name] = {img->io().params.size(), img->io().globalIn.size(), img->io().globalOut.size(),
                                   img->io().backend == engine::ImageBackend::Jit};
  }
  return m;
}

// The shapes a fresh interpreted link plays for `s` (the newest schedules of every unit).
std::map<std::string, Shape> reference(const Snapshot& s) {
  auto ref = link(s, false, nullptr);
  std::vector<float> l(64), r(64);
  float* ch[2] = {l.data(), r.data()};
  ref->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, 64, 0});
  return shapes(*ref->engine().program());
}

bool allOnJit(ProjectLink& l, const std::map<std::string, Shape>& want) {
  const std::map<std::string, Shape> have = shapes(*l.engine().program());
  if (have.size() != want.size()) return false;
  for (const auto& [name, sh] : want) {
    const auto it = have.find(name);
    if (it == have.end() || !(it->second == sh) || !it->second.jit) return false;
  }
  return true;
}

// M2: a JIT backend that fails on demand.
struct FailingJit {
  engine::UnitBackend inner = compile::jitUnitBackend();
  std::atomic<bool> fail{false};
  static Result<std::unique_ptr<engine::ProgramImage>> build(void* self, const graph::Schedule& s, uint32_t maxBlock,
                                                             uint32_t groups, const engine::Resources* res) {
    auto& b = *static_cast<FailingJit*>(self);
    if (b.fail.load()) return Error{ErrorCode::Unknown, "simulated JIT failure", {}};
    return b.inner.fn(b.inner.user, s, maxBlock, groups, res);
  }
};

}  // namespace

// M1: a JIT image that could not be published at once (the output stopped, a topology waiting for the audio thread)
// was retried for 5 s and dropped; a held edit then kept playing its pre-edit image, and other units stayed
// interpreted. Now it is parked and published when audio resumes.
TEST_CASE("M1: with the output stopped, a topology change and a held edit end on every unit's newest JIT image") {
  playback_fixture::Fixture f;
  LinkConfig c;
  c.compileThread = true;
  c.sleepAfterMs = 0.0f;
  c.jit = true;
  c.interpretBudget = 1e-9f;  // every unit counts as heavy: an edit holds its JIT image
  auto made = ProjectLink::create(c, f.snap());
  REQUIRE(made.ok());
  ProjectLink& l = *made.value();
  [[maybe_unused]] const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { l.onDocumentChange(e); });
  Stepper d{l};
  l.engine().audioOnline();
  const std::map<std::string, Shape> before = reference(f.snap());
  REQUIRE(d.until([&] { return allOnJit(l, before); }, 60.0));
  l.engine().audioOffline();  // the output stops
  // A held edit (a device added to Lead: its unit keeps its JIT image until the new one arrives), then a topology change
  // (a track removed: the master's unit recompiles; held too, M3, until its JIT image is in; then published to the
  // program, where it waits for the audio thread).
  const uint64_t held0 = l.stats().heldForJit;
  (void)test_blocks::addModule(f.store, f.lead, "utility");  // GU.11: a module on Lead's path
  l.flush();
  CHECK(l.stats().heldForJit == held0 + 1);
  REQUIRE(f.store.dispatch(RemoveTrack{f.muted}).ok());
  l.flush();
  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(l.waitForJit(120.0));  // the images arrive with nobody to take them: parked at once, not retried for 5 s
  const double waited = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  for (int i = 0; i < 5000 && !l.engine().program()->topologyPending(); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  CHECK(l.engine().program()->topologyPending());
  MESSAGE("JIT while stopped: " << waited << " s, " << l.stats().parkedJit << " parked, " << l.stats().heldTopologies
                                << " held topologies");
  CHECK(l.stats().parkedJit >= 1);
  // The output comes back: every unit ends on its newest schedule's JIT image.
  const std::map<std::string, Shape> want = reference(f.snap());
  l.engine().audioOnline();
  CHECK(d.until([&] { return allOnJit(l, want); }, 30.0));
  const app::JitStats js = l.jitStats();
  CHECK(js.errors == 0);
  CHECK(js.stale == 0);
  CHECK(l.stats().compileErrors == 0);
}

// M2: a held edit whose JIT compile fails plays its interpreted image (through the deferred queue, the publish
// checked), instead of the pre-edit image forever.
// AQ.21 (audit session-growth-4): a held edit publishes nothing until its JIT image is there, and the delay compensation was
// planned only with what a compile published.
TEST_CASE("AQ.21: a held edit that adds latency moves the delay compensation when its image plays, built or not") {
  for (const bool fails : {false, true}) {
    CAPTURE(fails);
    playback_fixture::Fixture f;
    FailingJit backend;
    LinkConfig c;
    c.compileThread = true;
    c.sleepAfterMs = 0.0f;
    c.jit = true;
    c.interpretBudget = 1e-9f;
    c.jitBackend = engine::UnitBackend{&FailingJit::build, &backend, nullptr};
    auto made = ProjectLink::create(c, f.snap());
    REQUIRE(made.ok());
    ProjectLink& l = *made.value();
    [[maybe_unused]] const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { l.onDocumentChange(e); });
    Stepper d{l};
    const std::map<std::string, Shape> before = reference(f.snap());
    REQUIRE(d.until([&] { return allOnJit(l, before); }, 60.0));
    REQUIRE(l.outputLatency() == 0);
    backend.fail = fails;
    const uint64_t held0 = l.stats().heldForJit;
    (void)test_blocks::addModule(f.store, f.lead, "limiter");
    l.flush();
    REQUIRE(l.stats().heldForJit == held0 + 1);
    LinkConfig plain;  // the same document compiled from nothing
    plain.compileThread = false;
    plain.jit = false;
    auto fresh = ProjectLink::create(plain, f.snap());
    REQUIRE(fresh.ok());
    Stepper(*fresh.value()).step();
    REQUIRE(fresh.value()->outputLatency() > 0);
    CHECK(d.until([&] { return l.outputLatency() == fresh.value()->outputLatency(); }, 60.0));
    CHECK(l.trackLatencyMs(f.lead.value) == doctest::Approx(fresh.value()->trackLatencyMs(f.lead.value)));
  }
}

TEST_CASE("M2: a held edit whose JIT compile fails plays interpreted, not the pre-edit image") {
  playback_fixture::Fixture f;
  FailingJit backend;
  LinkConfig c;
  c.compileThread = true;
  c.sleepAfterMs = 0.0f;
  c.jit = true;
  c.interpretBudget = 1e-9f;
  c.jitBackend = engine::UnitBackend{&FailingJit::build, &backend, nullptr};
  auto made = ProjectLink::create(c, f.snap());
  REQUIRE(made.ok());
  ProjectLink& l = *made.value();
  [[maybe_unused]] const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { l.onDocumentChange(e); });
  Stepper d{l};
  const std::map<std::string, Shape> before = reference(f.snap());
  REQUIRE(d.until([&] { return allOnJit(l, before); }, 60.0));
  backend.fail = true;
  const uint64_t held0 = l.stats().heldForJit;
  (void)test_blocks::addModule(f.store, f.lead, "utility");  // GU.11: a module on Lead's path
  l.flush();
  CHECK(l.stats().heldForJit == held0 + 1);
  const std::map<std::string, Shape> want = reference(f.snap());
  CHECK(d.until([&] {
    const std::map<std::string, Shape> have = shapes(*l.engine().program());
    return have.count("Lead") != 0 && have.at("Lead") == want.at("Lead") && !have.at("Lead").jit;
  }, 30.0));
  CHECK(l.jitStats().errors >= 1);
  CHECK(l.stats().compileErrors == 0);
  CHECK(l.lastError() == "JIT ('Lead'): simulated JIT failure");  // AQ.21: the F12 report says so, and which track it is
  const std::string jit = l.jitStateText(false);
  CAPTURE(jit);
  CHECK(jit.find("held edits 0 (of " + std::to_string(held0 + 1) + " so far)") != std::string::npos);
  CHECK(jit.find("a compile is running") == std::string::npos);
}

// M3: a topology rebuild that continues a unit playing a JIT image (the Operator group's `voices` makes a new unit for
// the same track) holds like a unit edit: the old JIT image plays until the new unit's JIT image arrives; the track
// never runs interpreted.
TEST_CASE("M3: a polyphony change (a topology rebuild) keeps the JIT image playing until the new unit's JIT image") {
  DocumentStore store;
  IdSource& ids = store.ids();
  const TrackId op = ids.track();
  DeviceId opDev;
  {
    Batch b{"op", {}};
    Track t = makeTrack(op, TrackKind::Midi, "Op");
    b.commands.push_back(AddTrack{std::make_shared<const Track>(std::move(t)), {}, kAppend});
    std::vector<Note> chord;
    for (int32_t k = 0; k < 4; ++k) chord.push_back(playback_fixture::note(ids, 0, 16 * pq::kPpq, 3 * k));
    b.commands.push_back(AddClip{op, playback_fixture::clip(ids, 0, 16 * pq::kPpq, chord, "chord")});
    REQUIRE(store.dispatch(b).ok());
    playback_fixture::wireSeries(store);  // TX.all-free: wired in series
    opDev = test_blocks::addModule(store, op, "operator", 0);  // GU.11: the Operator module (an instrument group)
  }
  LinkConfig c;
  c.compileThread = false;  // topologies are published on this thread (flush), between blocks
  c.sleepAfterMs = 0.0f;
  c.jit = true;
  c.interpretBudget = 1e-9f;
  auto made = ProjectLink::create(c, store.current());
  REQUIRE(made.ok());
  ProjectLink& l = *made.value();
  [[maybe_unused]] const ListenerId sub = store.subscribe([&](const StoreEvent& e) { l.onDocumentChange(e); });
  Stepper d{l};
  d.flushEach = true;
  l.play(0);
  const std::map<std::string, Shape> before = reference(store.current());
  REQUIRE(d.until([&] { return allOnJit(l, before); }, 60.0));
  d.watch = "Op";
  {
    auto e = ops::setDeviceSetting(*store.current(), opDev, std::string(kGroupVoices), 12.0);  // its polyphony
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
  }
  l.flush();
  CHECK(l.stats().heldTopologies == 1);
  auto opVoices = [&] {
    engine::ProjectProgram& p = *l.engine().program();
    for (uint32_t u = 0; u < p.numUnits(); ++u)
      if (p.layout().units[u].name == "Op") return p.layout().units[u].voice.maxVoices;
    return 0u;
  };
  const std::map<std::string, Shape> after = reference(store.current());
  CHECK(d.until([&] { return opVoices() == 12 && allOnJit(l, after); }, 60.0));
  CHECK(d.interpretedBlocks == 0);  // from the old unit's JIT image straight to the new unit's
  CHECK(l.stats().compileErrors == 0);
  CHECK(l.jitStats().errors == 0);
}

// BR22.P (the engine fuzz's "the JIT did not settle"): a unit's quick-tier image was parked (the output stopped, a new
// topology not taken yet); the output came back and the final image was published at once by its worker, before anything
// drained the parked one, which then replaced the final image: the unit stayed in the quick tier for good. The order is
// forced here: parked, room again, final published, parked drained.
TEST_CASE("BR22.P: a parked quick-tier image never replaces the final image published before it") {
  struct Tiers {  // the tiered JIT, each tier behind a gate
    engine::UnitBackend inner;
    Gate quickGate, finalGate;
    std::atomic<uint32_t> firsts{0}, finals{0};
    static Result<std::unique_ptr<engine::ProgramImage>> quick(void* self, const graph::Schedule& s, uint32_t maxBlock,
                                                               uint32_t groups, const engine::Resources* res, bool* refine) {
      auto& t = *static_cast<Tiers*>(self);
      Gate::wait(&t.quickGate);
      auto r = t.inner.quick(t.inner.user, s, maxBlock, groups, res, refine);
      if (*refine) ++t.firsts;
      return r;
    }
    static Result<std::unique_ptr<engine::ProgramImage>> final(void* self, const graph::Schedule& s, uint32_t maxBlock,
                                                               uint32_t groups, const engine::Resources* res) {
      auto& t = *static_cast<Tiers*>(self);
      ++t.finals;
      Gate::wait(&t.finalGate);
      return t.inner.fn(t.inner.user, s, maxBlock, groups, res);
    }
  };
  playback_fixture::Fixture f;
  jit::CompilerConfig jc;
  jc.tierInstructions = 1;  // every unit has a quick tier
  auto compiler = jit::Compiler::create(jc);
  REQUIRE(compiler.ok());
  Tiers tiers;
  tiers.inner = compile::jitUnitBackend(compiler.value().get(), true);
  LinkConfig c;
  c.compileThread = false;  // nothing drains but flush() / waitForJit()
  c.sleepAfterMs = 0.0f;
  c.jit = true;
  c.jitThreads = 1;  // every first image, then every final one
  c.interpretBudget = 0.0f;
  c.jitBackend = engine::UnitBackend{&Tiers::final, &tiers, &Tiers::quick};
  auto made = ProjectLink::create(c, f.snap());
  REQUIRE(made.ok());
  ProjectLink& l = *made.value();
  const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { l.onDocumentChange(e); });
  Player p(l);
  p.run(4);
  l.engine().audioOffline();
  REQUIRE(f.store.dispatch(RemoveTrack{f.muted}).ok());  // a new topology, which the stopped output does not take
  l.flush();
  REQUIRE(l.engine().program()->topologyPending());
  tiers.quickGate.release();
  {
    std::unique_lock lock(tiers.finalGate.m);
    REQUIRE(tiers.finalGate.cv.wait_for(lock, std::chrono::seconds(120), [&] { return tiers.finalGate.waiting >= 1; }));
  }
  CHECK(l.stats().parkedJit >= 1);
  l.engine().audioOnline();
  p.run(8);  // the topology plays: every unit has room
  REQUIRE_FALSE(l.engine().program()->topologyPending());
  tiers.finalGate.release();
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(120);
  auto finalsIn = [&] {
    const app::JitStats js = l.jitStats();
    return js.refined + js.refineStale + js.refineErrors >= tiers.firsts.load();
  };
  while (!finalsIn() && std::chrono::steady_clock::now() < end) {
    p.run(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  REQUIRE(finalsIn());
  REQUIRE(l.waitForJit(120.0));  // drains what is parked
  p.run(8);
  CHECK(l.waitForJit(120.0));
  CHECK(l.quickTierUnits() == 0);
  const app::JitStats js = l.jitStats();
  CHECK(js.refined >= 1);
  CHECK(js.superseded >= 1);  // the order this test is about happened
  CHECK(js.errors == 0);
  CHECK(js.refineErrors == 0);
  MESSAGE(l.stats().parkedJit << " parked, " << js.firstImages << " first images published, " << js.refined << " refined, "
                              << js.superseded << " superseded, " << l.quickTierUnits() << " units in the quick tier");
  f.store.unsubscribe(sub);
}

// BIGSET-5 (T1b.4's "opening a stock device" failed in 1 of 10 runs under load): the master's JIT image lands after the
// last block before an edit, so it is still queued when the topology with the new track arrives. The switch used to wait a
// block for it, and the track's first note, which starts in that block, was lost whole.
TEST_CASE("BIGSET-5: a topology behind a queued JIT image switches in its first block: a new track's first note plays, sample-exact") {
  DocumentStore sj, si;  // a new project each (master only)
  Gate gate;
  auto lj = link(sj.current(), true, &gate), li = link(si.current(), false, nullptr);
  [[maybe_unused]] const ListenerId subj = sj.subscribe([&](const StoreEvent& e) { lj->onDocumentChange(e); });
  [[maybe_unused]] const ListenerId subi = si.subscribe([&](const StoreEvent& e) { li->onDocumentChange(e); });
  Player pj(*lj), pi(*li);
  pj.run(20);
  pi.run(20);
  gate.release();
  REQUIRE(lj->waitForJit(120.0));
  REQUIRE(lj->engine().program()->queued(0) >= 1);  // the order this test is about: no block has taken it
  auto addTrack = [](DocumentStore& store) {
    auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi);
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    const TrackId t = e->tracks.at(0);
    IdSource& ids = store.ids();
    std::vector<Note> notes;
    for (int i = 0; i < 2; ++i) notes.push_back(playback_fixture::note(ids, i * kPpq, kPpq / 2, 4 * i, 0, 100.0f));
    REQUIRE(store.dispatch(AddClip{t, playback_fixture::clip(ids, 0, kTicksPerWhole, notes, "clip")}).ok());
  };
  addTrack(sj);
  addTrack(si);
  lj->flush();
  li->flush();
  REQUIRE(lj->engine().program()->topologyPending());
  lj->play(0);
  li->play(0);
  pj.run(1);
  pi.run(1);
  CHECK_FALSE(lj->engine().program()->topologyPending());
  CHECK(lj->engine().program()->stats().topologyWaitBlocks == 0);
  pj.run(20);
  pi.run(20);
  float peak = 0.0f;
  for (float x : pi.out) peak = std::max(peak, std::fabs(x));
  CHECK(peak > 0.01f);  // the first note sounds by now
  REQUIRE(lj->waitForJit(120.0));
  pj.run(150);
  pi.run(150);
  CHECK(unitsOn(*lj, engine::ImageBackend::Jit) == lj->engine().program()->numUnits());
  CHECK(firstDifference(pj.out, pi.out) == pi.out.size());
}
