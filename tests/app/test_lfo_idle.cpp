// LF.2 (TASKS "LF.2"): an LFO wired to nothing costs nothing — every op of its circuit only feeds its face's display tap,
// so the schedule WATCHES them all (pq/graph/schedule.h "Watched taps": stateful ones pause while unwatched).
#include <doctest/doctest.h>

#include <string>

#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/dsp/atoms.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

TEST_CASE("LF.2: an unwired LFO's ops are all watched (its face's tap alone reads them); wired, they run") {
  for (const bool wired : {false, true}) {
    CAPTURE(wired);
    DocumentStore store;
    store.setDeviceLibrary(&library());
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A");
    REQUIRE(t.ok());
    REQUIRE(store.dispatch(t->command).ok());
    const TrackId track = t->tracks.at(0);
    const DeviceId lfo = test_blocks::addModule(store, track, "lfo", ops::kOffPath);
    if (wired) {
      const DeviceId util = test_blocks::addModule(store, track, "utility");
      const DeviceId gain = test_blocks::member(*store.current(), util, "Gain");
      auto w = ops::connectWire(*store.current(), store.ids(), lfo, "y", gain, std::string(kValueParam));
      REQUIRE(w.ok());
      REQUIRE(store.dispatch(w->command).ok());
    }
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.slotOf = [](TrackId) { return 0u; };
    lo.metaSlotOf = [](DeviceId, std::string_view, uint32_t) { return 1u; };  // (as the app: the faces' taps lowered)
    auto low = lower(*store.current(), lo);
    REQUIRE(low.ok());
    engine::ProjectCompileOptions co;
    co.sampleRate = kRate;
    co.maxBlockFrames = kBlock;
    engine::ProjectCompiler compiler(co);
    auto build = compiler.build(low->graph);
    REQUIRE_MESSAGE(build.ok(), (build.ok() ? std::string() : build.error().message));
    // The LFO's state: its phasor (every LFO has one). Watched unwired; running wired.
    uint32_t phasors = 0, watchedPhasors = 0;
    for (uint32_t u = 0; u < compiler.numUnits(); ++u) {
      const graph::Schedule& s = *compiler.unit(u).schedule;
      for (uint32_t i = 0; i < s.ops.size(); ++i) {
        const graph::Op& op = s.ops[i];
        if (op.kind != graph::OpKind::Kernel || op.kernel != dsp::Atom::Phasor) continue;
        ++phasors;
        if (!s.watchOf.empty() && s.watchOf[i] != 0) ++watchedPhasors;
      }
    }
    REQUIRE(phasors >= 1);
    if (wired) CHECK(watchedPhasors == 0);
    else CHECK(watchedPhasors == phasors);
  }
}
