// MT.1: the determinism oracle over the project fixtures (ARCHITECTURE "2. Threads", the integration contract):
// every committed project (tests/app, tests/document, tests/views fixtures) rendered through the playback link at 1
// thread, then on 2 and every-core offline pools with a randomised ready order and injected delays, with the
// parallel threshold at 0 (every block on the pool): bit for bit the same. The engine-level scenarios (hot swap,
// topology swap, PDC, idle units, capture) are tests/engine/test_parallel.cpp.
#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/core/alloc_trap.h"
#include "pq/document/serialize.h"
#include "pq/engine/offline_render.h"

using namespace pq;
using pq::app::LinkConfig;
using pq::app::ProjectLink;

namespace {

namespace fs = std::filesystem;

constexpr double kRate = 48000.0;

struct Render {
  std::vector<std::vector<float>> channels;
  uint64_t parallelBlocks = 0;
  bool ok = false;
};

Render render(const fs::path& dir, const doc::Snapshot& snap, uint32_t threads, uint64_t seed, double seconds) {
  LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;  // interpreted images only: which image plays when must not depend on a background compile
  c.projectDir = dir.string();
  c.offlineWorkers.threads = threads;
  c.offlineWorkers.chaosSeed = seed;
  c.offlineWorkers.chaosMaxDelayMicros = seed != 0 ? 20 : 0;
  c.parallelMinMicros = 0;
  Render out;
  auto link = ProjectLink::create(c, snap);
  REQUIRE_MESSAGE(link.ok(), (link.ok() ? std::string() : link.error().message));
  engine::BufferSink sink;
  const uint64_t before = alloc_trap::violationCount();
  auto st = (*link)->renderOffline(0, static_cast<uint64_t>(seconds * kRate), sink);
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  CHECK(alloc_trap::violationCount() == before);  // no thread of the render allocated
  out.channels = std::move(sink.channels);
  if (const engine::ProjectProgram* p = (*link)->engine().program()) out.parallelBlocks = p->stats().parallelBlocks;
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
  for (const uint32_t threads : {2u, 0u}) {  // 0: every logical core
    for (const uint64_t seed : {uint64_t{5}, uint64_t{77}}) {
      CAPTURE(threads);
      CAPTURE(seed);
      const Render r = render(dir, loaded->project, threads, seed, seconds);
      CHECK(same(r, ref));
      parallel = parallel || r.parallelBlocks > 0;
    }
  }
  // (a project of one unit has nothing to run in parallel: its graph is the events task and that unit, in a chain)
  CHECK_MESSAGE(parallel, "no block ran on the pool");  // (every fixture has more than one unit)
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
