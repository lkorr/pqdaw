// BR17.G (ticket 2026-12-17_18-42-38): no hidden latency. Every stock effect module, as the node menu places it, gets
// an impulse (a source before it: a 24 Hz phasor's wraps) on an Audio track; where its output starts is
// measured and set against the latency the compiler reports for the track. A module may only delay its output by the
// latency it reports, and only the modules that genuinely need a lookahead report any.
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/imager.h"
#include "pq/document/commands.h"
#include "pq/document/serialize.h"
#include "pq/meta/imager.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr int64_t kAt = 2000;  // the impulse's frame (past the track's fade-in)

struct Measured {
  bool sounds = false;
  int64_t onset = 0;     // frames from the impulse to the first output sample that is not 0 (a delay's are exact zeros)
  double reported = 0;   // the reported output latency, frames (the project's: this one track)
};

Measured measure(std::string_view key) {
  DocumentStore st;
  st.setDeviceLibrary(&dynamics_fixture::library());
  auto t = ops::createTrack(*st.current(), st.ids(), TrackKind::Audio);
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  const TrackId track = t->tracks.at(0);
  {  // The impulses: min(φ − z⁻¹φ, 0) of a 24 Hz phasor — its wraps, every 2000 frames, the first at kAt.
    dynamics_fixture::SourceKit k(st.ids());
    const auto ph = k.op("phasor", {{"hz", k.V(24.0)}});
    const auto d = k.op("sub", {{"a", ph}, {"b", k.op("z1", {{"x", ph}})}});
    const auto x = k.op("min", {{"a", d}, {"b", k.V(0.0)}});
    auto e = ops::pasteBlocks(*st.current(), st.ids(), track, k.finish(x, x));
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    auto on = ops::insertOnPath(*st.current(), st.ids(), e->devices.at(0), 0);
    REQUIRE(on.ok());
    REQUIRE(st.dispatch(on->command).ok());
  }
  if (!key.empty()) (void)test_blocks::appendAfter(st, track, std::string(kModuleItemPrefix) + std::string(key));  // (whatever it gives)
  uint32_t latency = 0;
  const golden::Channels ch = dynamics_fixture::render(st.current(), 16384, false, &latency);
  std::vector<float> out(ch[0].size());
  for (size_t i = 0; i < out.size(); ++i) out[i] = std::max(std::fabs(ch[0][i]), std::fabs(ch[1][i]));
  Measured m;
  m.reported = static_cast<double>(latency);
  const float peak = *std::max_element(out.begin(), out.end());
  if (!(peak > 1e-4f)) return m;
  m.sounds = true;
  for (size_t i = 0; i < out.size(); ++i)
    if (out[i] > 1e-5f) {
      m.onset = static_cast<int64_t>(i) - kAt;
      break;
    }
  return m;
}

}  // namespace

TEST_CASE("BR17.G every stock effect module: its output starts when its input does, or as late as the latency it "
          "reports; only a genuine lookahead reports latency (impulse through each module)" * doctest::test_suite("slow")) {
  const Measured base = measure("");
  REQUIRE(base.sounds);
  // What genuinely looks ahead (and reports it): the Limiter (its Lookahead, 3 ms by default, and its detector's).
  const std::set<std::string_view> lookahead = {"Limiter"};
  // Sources: their output is their own signal, not their input passed on (a phase, an LFO, noise).
  const std::set<std::string_view> sources = {"Phase Accumulator", "LFO", "Noise"};
  std::ostringstream table;
  for (const ModuleInfo& mi : moduleInfos()) {
    if (mi.instrument || mi.key == "math") continue;
    CAPTURE(mi.name);
    const Measured m = measure(mi.key);
    const int64_t onset = m.onset - base.onset;
    table << "\n  " << mi.name << ": " << (m.sounds ? std::to_string(onset) + " frames" : std::string("silent")) << ", reports "
          << m.reported << " frames";
    if (!m.sounds || sources.count(mi.name) != 0) continue;  // (nothing through it, or its own signal)
    if (lookahead.count(mi.name) == 0) CHECK_MESSAGE(m.reported == 0.0, mi.name << " reports latency");
    // No hidden latency: the output never starts later than the reported latency (a wet effect may start earlier).
    CHECK_MESSAGE(static_cast<double>(onset) <= m.reported + 0.5, mi.name << " starts " << onset << " frames late, reports " << m.reported);
  }
  MESSAGE("latency per module (onset after the impulse; reported):" << table.str());
}

// BR17.G (ticket 2026-12-17_18-42-38): the ticket's return-track loop (Matrix → Delay Tap → Stereo Imager → Math → VCA →
// Matrix), an impulse sent into it: each pass round the loop repeats the impulse one loop length later. The Stereo
// Imager adds nothing to that length (Minimum, the default); in Linear it adds exactly its reported 1023 frames.
TEST_CASE("BR17.G the ticket's feedback loop: the Stereo Imager adds no length to it (Linear: its latency)" *
          doctest::test_suite("slow")) {
  auto loopRender = [](bool linear) {
    DocumentStore st;
    st.setDeviceLibrary(&dynamics_fixture::library());
    REQUIRE(openProject((std::filesystem::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / "br17g_imager_loop").string(), st).ok());
    st.setDeviceLibrary(&dynamics_fixture::library());
    const TrackId track{16029};
    dynamics_fixture::SourceKit k(st.ids());
    // One impulse at 50 ms (past the tracks' fade-in): a step there (a delayed constant) minus itself a sample later.
    const auto step = k.op("delay", {{"x", k.V(1.0)}, {"time", k.V(0.05)}});
    const auto x = k.op("sub", {{"a", step}, {"b", k.op("z1", {{"x", step}})}});
    auto e = ops::pasteBlocks(*st.current(), st.ids(), track, k.finish(x, x));
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    auto on = ops::insertOnPath(*st.current(), st.ids(), e->devices.at(0), 0);
    REQUIRE(on.ok());
    REQUIRE(st.dispatch(on->command).ok());
    if (linear) {
      const std::optional<StereoImagerInfo> si = stereoImagerInfo(*st.current(), DeviceId{20328});
      REQUIRE(si.has_value());
      REQUIRE(st.dispatch(SetDeviceSetting{si->roles.eq, std::string(meta::kImagerModeSetting), 0.0}).ok());
    }
    return dynamics_fixture::render(st.current(), 48000 * 2);
  };
  const golden::Channels a = loopRender(false), b = loopRender(true);
  // The impulse reaches the output at 2400 (the dry path); its first pass round the loop is the largest sample after
  // it (Linear's FIR rings before its centre: its peak, not its first sample, is the pass).
  auto firstPass = [](const std::vector<float>& x) {
    size_t dry = 0;
    while (dry < x.size() && std::fabs(x[dry]) < 1e-4f) ++dry;
    size_t best = dry + 200;
    for (size_t i = dry + 200; i < std::min(x.size(), dry + 6000); ++i)
      if (std::fabs(x[i]) > std::fabs(x[best])) best = i;
    return std::make_pair(dry, best);
  };
  const auto [dryA, passA] = firstPass(a[0]);
  const auto [dryB, passB] = firstPass(b[0]);
  const int64_t loopA = static_cast<int64_t>(passA) - static_cast<int64_t>(dryA);
  const int64_t loopB = static_cast<int64_t>(passB) - static_cast<int64_t>(dryB);
  MESSAGE("dry at " << dryA << " / " << dryB << "; loop length: default " << loopA << " frames, Linear " << loopB);
  CHECK(dryA == dryB);  // (the dry path does not go through the Imager)
  // Minimum adds nothing: the pass is the loop's own delay (the Delay Tap's synced time) within the filters' own few
  // samples of group delay; Linear adds its 1023 frames, no more.
  CHECK(std::llabs(loopB - loopA - static_cast<int64_t>(dsp::imagerLatencyFrames(48000.0))) <= 8);
}
