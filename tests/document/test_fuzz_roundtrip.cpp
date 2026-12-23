// SW.B2: a seeded fuzz of the document's edit → undo → redo → save → load round trips. Random valid (and some invalid)
// edits through the same edit builders the views call — tracks of every kind (add / remove / move / group / ungroup),
// every stock module (add, remove, move along / off the path, params, group / ungroup in the circuit, dissolve,
// duplicate), cables (connect, delete, amount, law), clips and notes, mixer values, gestures (commit and cancel) —
// over an empty project and over each of the user's projects (bug_reports/*/project.pqd, git-ignored: skipped when
// absent). After every step:
//   - a refused edit leaves the document as it was (the same snapshot);
//   - an applied one is one history entry, re-applying its command to the snapshot before gives an equal document
//     (commands are deterministic), undo gives back the document before (deep equality) and redo the one after;
// and periodically: several undos then as many redos walk the stored snapshots exactly, save → load gives an equal
// document (the loader re-validates everything the commands guarantee: the strongest invariant check we have), and the
// lowering runs (an error is allowed; a crash or assert is not). Deterministic: fixed seeds, a fixed generator.

#include <doctest/doctest.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/lower.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "../user_projects.h"
#include "fuzz_edits.h"

using namespace pq;
using namespace pq::doc;
using namespace pq::test::fuzz;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

void fuzzEmpty(uint64_t seed, uint32_t steps, uint32_t saveEvery = 25, bool wide = false) {
  DocumentStore store;
  FuzzOptions options{saveEvery, 14};
  options.wide = wide;
  Fuzzer f(seed, store, library(), options);
  f.go(steps);
  MESSAGE("seed " << seed << ": " << f.applied << " applied, " << f.refused << " refused, " << f.saves << " saves");
  CHECK(f.applied > steps / 3);  // the fuzz must exercise the document, not mostly bounce off refusals
}

// A save -> load of the store's document gives it back (the loader's checks pass).
void requireRoundTrip(const DocumentStore& store) {
  auto text = serializeProject(*store.current(), store.view());
  REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
  auto loaded = parseProject(*text);
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  REQUIRE(*loaded->project == *store.current());
}

}  // namespace

// SW.B2 (found by the fuzz, seed 1002): grouping a block of a group's series (Ctrl+G inside a capsule) left the series'
// chain links crossing the new group's edge, which the loader refuses (a chain link joins ONE group's terminals and
// members): the project saved but did not load. Now the links are split at the new group's edge (main input -> In,
// Out -> main output) and Ctrl+Shift+G joins them again: ungrouping gives back the very document.
TEST_CASE("SW.B2: grouping blocks inside a group's series keeps its chain links valid; ungrouping restores it") {
  DocumentStore store;
  store.setDeviceLibrary(&library());
  auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  };
  const TrackId t = run(ops::createTrack(*store.current(), store.ids(), TrackKind::Audio)).tracks.at(0);
  const DeviceId a = run(ops::addDevice(*store.current(), store.ids(), t, "module:saturator", DeviceKind::AudioEffect)).devices.at(0);
  const DeviceId b = run(ops::addDevice(*store.current(), store.ids(), t, "module:utility", DeviceKind::AudioEffect)).devices.at(0);
  const DeviceId c = run(ops::addDevice(*store.current(), store.ids(), t, "module:saturator", DeviceKind::AudioEffect)).devices.at(0);
  const DeviceId abc[3] = {a, b, c};
  const DeviceId outer = run(ops::groupInCircuit(store.current(), store.ids(), library(), abc)).devices.at(0);
  requireRoundTrip(store);
  const Snapshot before = store.current();
  // The middle block of the series, then the first (the group's In terminal feeds it), then the last (into Out).
  for (const DeviceId pick : {b, a, c}) {
    INFO("grouping block " << pick.value);
    const DeviceId inner = run(ops::groupInCircuit(store.current(), store.ids(), library(), std::span<const DeviceId>(&pick, 1))).devices.at(0);
    CHECK(findDevice(*store.current(), inner).device->group == outer);
    CHECK(findDevice(*store.current(), pick).device->group == inner);
    requireRoundTrip(store);  // was: "$.wires[…].chain: a chain link joins a group's terminals and its members …"
    (void)run(ops::ungroupInCircuit(store.current(), store.ids(), library(), inner));
    CHECK(*store.current() == *before);
    requireRoundTrip(store);
  }
  // Two blocks of the series together: one stretch, one link in and one out.
  const DeviceId ab[2] = {a, b};
  const DeviceId inner = run(ops::groupInCircuit(store.current(), store.ids(), library(), ab)).devices.at(0);
  requireRoundTrip(store);
  (void)run(ops::ungroupInCircuit(store.current(), store.ids(), library(), inner));
  CHECK(*store.current() == *before);
  // Two blocks that are not one stretch (a and c, b between them): two links in, refused with the reason.
  const DeviceId ac[2] = {a, c};
  const auto refused = ops::groupInCircuit(store.current(), store.ids(), library(), ac);
  REQUIRE_FALSE(refused.ok());
  CHECK(refused.error().message.find("several links") != std::string::npos);
}

TEST_CASE("SW.B2 fuzz: edit -> undo -> redo -> save -> load over an empty project (short)") {
  fuzzEmpty(1, 300);
}

TEST_CASE("SW.B2 fuzz: edit -> undo -> redo -> save -> load over an empty project, several seeds" * doctest::test_suite("slow")) {
  if (const char* one = std::getenv("PQ_FUZZ_SEED")) {  // PQ_FUZZ_SEED=n: only that seed, saved after every step
    fuzzEmpty(std::strtoull(one, nullptr, 10), 1500, 1);
    return;
  }
  for (const uint64_t seed : {2ull, 3ull, 4ull, 5ull}) fuzzEmpty(seed, 1500);
  // PQ_FUZZ_EXTRA=n: n more seeds (a hunt, not the regular run).
  if (const char* extra = std::getenv("PQ_FUZZ_EXTRA"))
    for (uint64_t seed = 1000, n = std::strtoull(extra, nullptr, 10); seed < 1000 + n; ++seed) fuzzEmpty(seed, 1500);
}

// AQ.4: with the edits behind the projects that saved and did not load (fuzz_edits.h, "wide"), saved after every fifth.
TEST_CASE("AQ.4 fuzz: racks, groups, paste, plugins, mappings, curves, grooves and tunings: what saves loads (short)") {
  fuzzEmpty(11, 300, 5, true);
}

TEST_CASE("AQ.4 fuzz: racks, groups, paste, plugins, mappings, curves, grooves and tunings: what saves loads, several seeds" *
          doctest::test_suite("slow")) {
  if (const char* one = std::getenv("PQ_FUZZ_SEED")) {
    fuzzEmpty(std::strtoull(one, nullptr, 10), 1000, 1, true);
    return;
  }
  for (const uint64_t seed : {12ull, 13ull, 14ull, 15ull}) fuzzEmpty(seed, 1000, 5, true);
  if (const char* extra = std::getenv("PQ_FUZZ_EXTRA"))
    for (uint64_t seed = 2000, n = std::strtoull(extra, nullptr, 10); seed < 2000 + n; ++seed) fuzzEmpty(seed, 1000, 5, true);
}

TEST_CASE("SW.B2 fuzz: edit -> undo -> redo -> save -> load over each of the user's projects" * doctest::test_suite("slow")) {
  const std::vector<std::string> dirs = pq::test::userProjectDirs();
  if (dirs.empty()) {
    MESSAGE("no user projects (bug_reports/*/project.pqd): skipped");
    return;
  }
  uint32_t fuzzed = 0, unloadable = 0;
  uint64_t seed = 100;
  for (const std::string& dir : dirs) {
    INFO("project " << dir);
    auto loaded = loadProject(dir);
    if (!loaded.ok()) {  // an older format (no compatibility, CLAUDE.md rule 6): not this test's subject
      ++unloadable;
      continue;
    }
    DocumentStore store(loaded->project);
    store.view() = loaded->view;
    FuzzOptions options{20, 64};
    options.wide = true;  // AQ.4
    Fuzzer f(++seed, store, library(), options);
    f.go(120);
    ++fuzzed;
  }
  MESSAGE(fuzzed << " user projects fuzzed, " << unloadable << " not loadable (an older format: schema < 23 or keys since removed)");
  CHECK(fuzzed > 0);
}
