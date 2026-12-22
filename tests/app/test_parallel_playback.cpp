// MT.1: the determinism oracle over the project fixtures (ARCHITECTURE "2. Threads", the integration contract):
// every committed project (tests/app, tests/document, tests/views fixtures) rendered through the playback link at 1
// thread, then on 2 and every-core offline pools with a randomised ready order and injected delays, with the
// parallel threshold at 0 (every block on the pool): bit for bit the same. MT.5: the same with JIT images (the app's
// default backend; compiled and published before the render starts). The engine-level scenarios (hot swap, topology
// swap, PDC, idle units, capture) are tests/engine/test_parallel.cpp; every other render test of the suite runs on a
// 2-thread chaos pool too (pq/core/parallel_test.h).
#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "clip_project_fixture.h"
#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/parallel_test.h"
#include "pq/document/serialize.h"
#include "pq/engine/offline_render.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"

using namespace pq;
using pq::app::LinkConfig;
using pq::app::ProjectLink;

namespace {

namespace fs = std::filesystem;

constexpr double kRate = 48000.0;

struct Render {
  std::vector<std::vector<float>> channels;
  uint64_t parallelBlocks = 0;
  uint32_t tasks = 0;  // the graph's tasks at the end
  uint64_t stretchCells = 0, stretchFallbacks = 0;  // MT.6: the clip player's vocoder chunks, Complex voices as Tones
  uint64_t jitPublished = 0;
  bool ok = false;
};

// jit: JIT images (no quick first images: no refinement can arrive during the render), all compiled and published
// before it starts; otherwise interpreted images only (which image plays when must not depend on a compile).
Render render(const fs::path& dir, const doc::Snapshot& snap, uint32_t threads, uint64_t seed, double seconds,
              bool jit = false) {
  LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = jit;
  if (jit) c.jitBackend = compile::jitUnitBackend(false);
  c.projectDir = dir.string();
  c.offlineWorkers.threads = threads;
  c.offlineWorkers.chaosSeed = seed;
  c.offlineWorkers.chaosMaxDelayMicros = seed != 0 ? 20 : 0;
  c.parallelMinMicros = 0;
  Render out;
  auto link = ProjectLink::create(c, snap);
  REQUIRE_MESSAGE(link.ok(), (link.ok() ? std::string() : link.error().message));
  if (jit) {
    REQUIRE((*link)->waitForJit(180.0));
    out.jitPublished = (*link)->jitStats().published;
  }
  engine::BufferSink sink;
  const uint64_t before = alloc_trap::violationCount();
  auto st = (*link)->renderOffline(0, static_cast<uint64_t>(seconds * kRate), sink);
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  CHECK(alloc_trap::violationCount() == before);  // no thread of the render allocated
  out.channels = std::move(sink.channels);
  if (const engine::ProjectProgram* p = (*link)->engine().program()) {
    out.parallelBlocks = p->stats().parallelBlocks;
    out.tasks = p->numTasks();
  }
  const engine::ClipPlayerStats& cs = (*link)->engine().timeline().clipPlayer().stats();
  out.stretchCells = cs.stretchCells;
  out.stretchFallbacks = cs.stretchFallbacks;
  out.ok = true;
  return out;
}

bool same(const Render& a, const Render& b) {
  if (a.channels.size() != b.channels.size()) return false;
  for (size_t c = 0; c < a.channels.size(); ++c)
    if (a.channels[c].size() != b.channels[c].size() ||
        std::memcmp(a.channels[c].data(), b.channels[c].data(), sizeof(float) * a.channels[c].size()) != 0)
      return false;
  return true;
}

// The oracle for one project directory. Returns false when the fixture does not load (reported, not failed: a
// fixture of another module's error paths).
bool oracle(const fs::path& dir, double seconds) {
  auto loaded = doc::loadProject(dir.string());
  if (!loaded.ok()) {
    MESSAGE("not a loadable project: " << dir.string() << ": " << loaded.error().message);
    return false;
  }
  CAPTURE(dir.string());
  const Render ref = render(dir, loaded->project, 1, 0, seconds);
  CHECK(ref.parallelBlocks == 0);
  bool parallel = false;
  uint32_t tasks = 0;
  for (const uint32_t threads : {2u, 0u}) {  // 0: every logical core
    for (const uint64_t seed : {uint64_t{5}, uint64_t{77}}) {
      CAPTURE(threads);
      CAPTURE(seed);
      const Render r = render(dir, loaded->project, threads, seed, seconds);
      CHECK(same(r, ref));
      parallel = parallel || r.parallelBlocks > 0;
      tasks = std::max(tasks, r.tasks);
    }
  }
  // A graph of one task has nothing to run on the pool (MT.6: a project of one unit, whose events it now gathers
  // itself and which reads no clip slot: the minimal / empty fixtures); every other one must have used it.
  CAPTURE(tasks);
  if (tasks > 1) CHECK_MESSAGE(parallel, "no block ran on the pool");
  return true;
}

}  // namespace

TEST_CASE("MT.1 oracle: every project fixture renders bit-identically at 1, 2 and every-core threads") {
  std::vector<fs::path> dirs;
  for (const char* root : {"app", "document", "views"})
    for (const auto& e : fs::recursive_directory_iterator(fs::path(PQ_TEST_DATA_DIR) / root))
      if (e.is_regular_file() && e.path().filename() == "project.pqd") dirs.push_back(e.path().parent_path());
  std::sort(dirs.begin(), dirs.end());
  REQUIRE(dirs.size() >= 30);
  uint32_t rendered = 0;
  for (const fs::path& d : dirs) rendered += oracle(d, 1.0) ? 1u : 0u;
  MESSAGE(rendered << " of " << dirs.size() << " project fixtures rendered through the oracle");
  CHECK(rendered >= 25);
}

// MT.6 (review M3): the clip slots render in the graph (a slot whose only reader waits for nothing else: at the start
// of that unit's task; any other: a task of its own with edges to its readers), the Complex vocoder included: 8 audio tracks of Complex clips transposed 1 … 5 semitones, each with Utility + Saturator,
// 2.5 s (the clips' look-ahead start, priming, the stretch, their streams past the resident head) at 1 thread, then
// on 2 and every-core chaos pools: bit for bit the same.
TEST_CASE("MT.6 oracle: Complex clips on 8 tracks render bit-identically with the clip slots as tasks") {
  const fs::path dir = fs::temp_directory_path() / "pq_mt6_clips";
  std::error_code ec;
  fs::remove_all(dir, ec);
  std::string err;
  auto proj = clip_fixture::make(dir, 8, doc::AudioWarp::Complex, 4.0, &err);
  REQUIRE_MESSAGE(proj != nullptr, err);
  const Render ref = render(dir, proj->store.current(), 1, 0, 2.5);
  CHECK(ref.parallelBlocks == 0);
  CHECK(ref.stretchCells > 0);
  CHECK(ref.stretchFallbacks == 0);
  CHECK(ref.tasks >= 8);  // a task per unit (each audio track's clip slot renders at the start of its own task)
  double rms = 0.0;
  for (const float x : ref.channels.at(0)) rms += static_cast<double>(x) * x;
  CHECK(rms > 0.0);
  for (const uint32_t threads : {2u, 0u}) {
    for (const uint64_t seed : {uint64_t{9}, uint64_t{4242}}) {
      CAPTURE(threads);
      CAPTURE(seed);
      const Render r = render(dir, proj->store.current(), threads, seed, 2.5);
      CHECK(r.parallelBlocks > 0);
      CHECK(r.stretchCells == ref.stretchCells);
      CHECK(r.stretchFallbacks == 0);
      CHECK(same(r, ref));
    }
  }
  proj.reset();
  fs::remove_all(dir, ec);
}

// GR.13: audio clips under their tracks' grooves (8th swing over the first 4 bars) through the link: ProjectLink publishes every
// clip's warp (the groove through the clip's own points: here warp markers on written offbeats, which the swing
// moves) with the audio image (the render differs from the same project without the groove), and the warped clips
// render bit for bit the same at 1 thread and on 2-thread chaos pools (Re-Pitch: rate per piece of the clip warp;
// Beats: slices at Rc of their written times; Complex: the vocoder's law through Rc⁻¹).
TEST_CASE("GR.13 oracle: audio clips under a groove render bit-identically on the pool (Re-Pitch, Beats, Complex)") {
  for (const doc::AudioWarp warp : {doc::AudioWarp::RePitch, doc::AudioWarp::Beats, doc::AudioWarp::Complex}) {
    CAPTURE(static_cast<int>(warp));
    const fs::path dir = fs::temp_directory_path() / "pq_gr9_clips";
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::string err;
    auto proj = clip_fixture::make(dir, 3, warp, 3.0, &err);
    REQUIRE_MESSAGE(proj != nullptr, err);
    for (const doc::TrackId t : proj->tracks) {  // markers on the offbeats of beats 0, 2 and 3 (and a beat: unmoved)
      const doc::Track* tr = doc::findTrackPtr(*proj->store.current(), t);
      REQUIRE(tr != nullptr);
      const doc::ClipRef clip{t, tr->clips.at(0).id};
      for (const Ticks at : {kPpq / 2, 2 * kPpq, 2 * kPpq + kPpq / 2, 3 * kPpq + kPpq / 2}) {
        auto m = doc::ops::addWarpMarker(*proj->store.current(), clip, at);
        REQUIRE(m.ok());
        REQUIRE(proj->store.dispatch(m->command).ok());
      }
    }
    const doc::Snapshot plain = proj->store.current();
    {  // GL.5: the Master groove on, every track inheriting it (one compiled table shared by all)
      doc::GrooveSection r;
      r.range = {0, 16 * kPpq};
      r.groove.beat = doc::grooveSwing(doc::grooveDivide(kPpq, 2), 1.0 / 3.0);  // kPpq / 2 plays at 2 kPpq / 3
      const doc::GrooveId m = proj->store.current()->masterGroove;
      auto e = doc::ops::addGrooveSection(*proj->store.current(), m, r);
      REQUIRE(e.ok());
      REQUIRE(proj->store.dispatch(e->command).ok());
      auto on = doc::ops::setGrooveEnabled(*proj->store.current(), m, true);
      REQUIRE(on.ok());
      REQUIRE(proj->store.dispatch(on->command).ok());
    }
    const doc::Snapshot swung = proj->store.current();
    const Render ref = render(dir, swung, 1, 0, 2.0);
    REQUIRE(ref.ok);
    CHECK(ref.parallelBlocks == 0);
    const Render straight = render(dir, plain, 1, 0, 2.0);
    CHECK(!same(straight, ref));  // the groove moved the audio
    double rms = 0.0;
    for (const float x : ref.channels.at(0)) rms += static_cast<double>(x) * x;
    CHECK(rms > 0.0);
    for (const uint64_t seed : {uint64_t{7}, uint64_t{3131}}) {
      CAPTURE(seed);
      const Render rr = render(dir, swung, 2, seed, 2.0);
      CHECK(rr.parallelBlocks > 0);
      CHECK(same(rr, ref));
    }
    proj.reset();
    fs::remove_all(dir, ec);
  }
}

// GL.3: the same clips WITHOUT markers under the swing: the groove's divisions inside each clip are its anchors, so
// the groove moves the audio (GR.13 left these clips unwarped), and the render is bit-identical on chaos pools.
TEST_CASE("GL.3 oracle: clips with no markers follow the groove's divisions; bit-identical on the pool (Re-Pitch, Beats)") {
  for (const doc::AudioWarp warp : {doc::AudioWarp::RePitch, doc::AudioWarp::Beats}) {
    CAPTURE(static_cast<int>(warp));
    const fs::path dir = fs::temp_directory_path() / "pq_gl3_clips";
    std::error_code ec;
    fs::remove_all(dir, ec);
    std::string err;
    auto proj = clip_fixture::make(dir, 2, warp, 3.0, &err);
    REQUIRE_MESSAGE(proj != nullptr, err);
    const doc::Snapshot plain = proj->store.current();
    {
      doc::GrooveSection r;
      r.range = {0, 16 * kPpq};
      r.groove.beat = doc::grooveSwing(doc::grooveDivide(kPpq, 4), 1.0 / 3.0);  // 16th swing
      const doc::GrooveId m = proj->store.current()->masterGroove;
      auto e = doc::ops::addGrooveSection(*proj->store.current(), m, r);
      REQUIRE(e.ok());
      REQUIRE(proj->store.dispatch(e->command).ok());
      auto on = doc::ops::setGrooveEnabled(*proj->store.current(), m, true);
      REQUIRE(on.ok());
      REQUIRE(proj->store.dispatch(on->command).ok());
    }
    const doc::Snapshot swung = proj->store.current();
    const Render ref = render(dir, swung, 1, 0, 2.0);
    REQUIRE(ref.ok);
    CHECK(!same(render(dir, plain, 1, 0, 2.0), ref));  // the divisions moved the audio
    const Render rr = render(dir, swung, 2, 4242, 2.0);
    CHECK(rr.parallelBlocks > 0);
    CHECK(same(rr, ref));
    proj.reset();
    fs::remove_all(dir, ec);
  }
}

// MT.5 (review H2): the JIT images and their runtime helpers on the pool. One chaos seed at 2 threads per fixture.
TEST_CASE("MT.5 oracle: every project fixture's JIT images render bit-identically on a chaos pool" * doctest::test_suite("slow")) {
  std::vector<fs::path> dirs;
  for (const char* root : {"app", "document", "views"})
    for (const auto& e : fs::recursive_directory_iterator(fs::path(PQ_TEST_DATA_DIR) / root))
      if (e.is_regular_file() && e.path().filename() == "project.pqd") dirs.push_back(e.path().parent_path());
  std::sort(dirs.begin(), dirs.end());
  REQUIRE(dirs.size() >= 30);
  uint32_t rendered = 0, jitted = 0;
  for (const fs::path& d : dirs) {
    auto loaded = doc::loadProject(d.string());
    if (!loaded.ok()) continue;
    CAPTURE(d.string());
    const Render ref = render(d, loaded->project, 1, 0, 0.5, true);
    CHECK(ref.parallelBlocks == 0);
    const Render r = render(d, loaded->project, 2, 31, 0.5, true);
    CHECK(r.jitPublished == ref.jitPublished);
    CHECK(same(r, ref));
    CAPTURE(r.tasks);
    if (r.tasks > 1) CHECK(r.parallelBlocks > 0);  // (MT.6: a one-task graph has nothing to run on the pool)
    ++rendered;
    jitted += ref.jitPublished > 0 ? 1u : 0u;
  }
  MESSAGE(rendered << " project fixtures rendered with JIT images, " << jitted << " with at least one published");
  CHECK(rendered >= 25);
  CHECK(jitted * 10 >= rendered * 9);
}

// MT.5: the test builds' default (pq/core/parallel_test.h) reaches a link made with the ship config: its offline
// renders and its device-less blocks run on the pool, so every other render test of the suite is an oracle too.
TEST_CASE("MT.5 test default: a link with the ship config renders and plays every block on a chaos pool") {
  REQUIRE(parallelTestDefault() != nullptr);
  std::vector<fs::path> dirs;
  for (const auto& e : fs::recursive_directory_iterator(fs::path(PQ_TEST_DATA_DIR) / "app"))
    if (e.is_regular_file() && e.path().filename() == "project.pqd") dirs.push_back(e.path().parent_path());
  std::sort(dirs.begin(), dirs.end());
  bool tested = false;
  for (const fs::path& dir : dirs) {
    auto loaded = doc::loadProject(dir.string());
    if (!loaded.ok()) continue;
    LinkConfig c;  // the ship defaults, but synchronous compiles, interpreted images, no sleep
    c.sleepAfterMs = 0.0f;
    c.compileThread = false;
    c.jit = false;
    c.projectDir = dir.string();
    auto link = ProjectLink::create(c, loaded->project);
    REQUIRE(link.ok());
    engine::BufferSink sink;
    REQUIRE((*link)->renderOffline(0, 9600, sink).ok());
    const engine::ProjectProgram* p = (*link)->engine().program();
    if (p == nullptr || p->numTasks() < 2) continue;  // (nothing to run in parallel)
    CAPTURE(dir.string());
    CHECK(p->stats().blocks > 0);
    CHECK(p->stats().parallelBlocks == p->stats().blocks);
    REQUIRE((*link)->engine().workers() != nullptr);  // the device stand-in
    CHECK((*link)->engine().workers()->config().chaosSeed != 0);
    std::vector<float> l(256), r(256);
    float* ch[2] = {l.data(), r.data()};
    const uint64_t before = p->stats().parallelBlocks;
    for (int b = 0; b < 8; ++b) (*link)->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, 256, b * 256});
    CHECK(p->stats().parallelBlocks > before);
    tested = true;
    break;
  }
  CHECK(tested);
}
