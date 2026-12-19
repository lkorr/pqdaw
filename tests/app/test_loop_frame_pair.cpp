// CP.4 (pq/dsp/atoms.h "KernelFramePair"; ticket 2026-12-17_23-52-58): the default instrument's Wavetable fed back into
// its own phase distortion and the Phase Accumulator's Frequency (a Depth cable from its output: the ticket's loop shape,
// BR.B runs it inside the Wavetable's region one inner frame a step). Rendered through the real lowering and link on
// the test main's 2-thread chaos pool (MT.5): the JIT, whose per-sample loop calls the live Wavetable's and the value
// curve's per-frame pairs, plays the interpreter's samples (the kernels), and the loop is heard.
#include <doctest/doctest.h>

#include <cmath>
#include <vector>

#include "dynamics_fixture.h"
#include "pq/document/edit_ops.h"
#include "pq/document/store.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

TEST_CASE("CP.4: a feedback loop through the Wavetable's region — JIT (per-frame pairs) == interpreter, the loop heard") {
  NoteRig r("utility", {{0, 2 * kPpq}, {3 * kPpq, kPpq}}, ops::kOffPath);
  const Snapshot plain = r.store.current();
  // The default instrument's Wavetable engine and the Phase Accumulator's Frequency control.
  DeviceId wavetable, frequency;
  for (const DevicePtr& d : findTrackPtr(*plain, r.track)->devices) {
    if (isMetaDevice(*d) && metaDeviceType(*d) == "wavetable") wavetable = d->id;
    if (isValueDevice(*d) && d->name == "Frequency") frequency = d->id;
  }
  REQUIRE(wavetable.valid());
  auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(r.store.dispatch(e->command).ok());
  };
  run(ops::connectDepthWire(*r.store.current(), r.store.ids(), wavetable, "", wavetable, "pd", 0.6));
  if (frequency.valid()) run(ops::connectDepthWire(*r.store.current(), r.store.ids(), wavetable, "", frequency, std::string(kValueParam), 0.05));
  const uint32_t frames = static_cast<uint32_t>(5 * kBeat);
  const golden::Channels interp = render(r.store.current(), frames, false);
  const golden::Channels jit = render(r.store.current(), frames, true);
  const golden::Channels without = render(plain, frames, true);
  double most = 0.0, peak = 0.0, apart = 0.0;
  for (size_t c = 0; c < interp.size(); ++c)
    for (size_t n = 0; n < interp[c].size(); ++n) {
      most = std::max(most, std::fabs(static_cast<double>(interp[c][n]) - jit[c][n]));
      peak = std::max(peak, std::fabs(static_cast<double>(jit[c][n])));
      apart = std::max(apart, std::fabs(static_cast<double>(jit[c][n]) - without[c][n]));
      REQUIRE(std::isfinite(jit[c][n]));
    }
  MESSAGE("|interpreter - JIT| <= " << most << ", peak " << peak << ", the loop moves it by up to " << apart);
  CHECK(most < 1e-5);
  CHECK(peak > 0.01);
  CHECK(apart > 0.01);  // the loop plays
}
