// BR17.I (ticket 2026-12-17_22-06-36): the ticket's patch — a Basic Synth whose Envelope Amount takes the note's
// velocity by a Depth cable, its notes repeating pitches inside the release — played offline; its output has no
// clicks. The cause was the same-note retake (a released voice was taken over by the next note of its pitch): its velocity
// is a param-rate value read from the block's frame 0, so the Amount stepped while the voice sounded. BR22.E removed
// the retake: every note is a voice of its own (voices.h "Repeated notes").
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/core/time.h"
#include "pq/document/serialize.h"

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kRate = 48000.0;

struct Click {
  size_t at;
  double size;  // |second difference| over the local level of it
};

// Clicks: samples whose second difference stands out from its neighbourhood (±256 samples, the sample itself left
// out) by more than `ratio`, and is above `floor` (a step a tone's own curvature never makes).
std::vector<Click> clicks(const std::vector<float>& x, double ratio, double floor) {
  const size_t n = x.size();
  std::vector<double> d2(n, 0.0);
  for (size_t i = 2; i < n; ++i) d2[i] = std::fabs(static_cast<double>(x[i]) - 2.0 * x[i - 1] + x[i - 2]);
  std::vector<double> pre(n + 1, 0.0);
  for (size_t i = 0; i < n; ++i) pre[i + 1] = pre[i] + d2[i] * d2[i];
  std::vector<Click> out;
  constexpr size_t kW = 256;
  for (size_t i = kW; i + kW < n; ++i) {
    if (d2[i] < floor) continue;
    const double e = pre[i + kW] - pre[i - kW] - d2[i] * d2[i];
    const double rms = std::sqrt(e / static_cast<double>(2 * kW - 1));
    if (d2[i] > ratio * std::max(rms, 1e-9)) out.push_back({i, d2[i] / std::max(rms, 1e-9)});
  }
  return out;
}

}  // namespace

TEST_CASE("BR17.I (ticket 2026-12-17_22-06-36): the velocity-scaled envelope plays its notes without clicks") {
  LoadOptions lo;
  auto r = loadProject((fs::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / "br17i_note_clicks").string(), lo);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.sampleRate = kRate;
  auto made = app::ProjectLink::create(c, r->project);
  REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
  app::ProjectLink& link = **made;
  REQUIRE(link.waitForMetaTables());
  link.play(0);
  std::vector<float> L(kBlock), R(kBlock), out;
  int64_t t = 0;
  const uint32_t blocks = static_cast<uint32_t>(6.0 * kRate / kBlock);
  for (uint32_t b = 0; b < blocks; ++b) {
    float* ch[2] = {L.data(), R.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
    }
    t += kBlock;
    link.collect();
    out.insert(out.end(), L.begin(), L.end());
  }
  float peak = 0.0f;
  for (const float v : out) peak = std::max(peak, std::fabs(v));
  REQUIRE(peak > 0.01f);
  // The note-ons, in samples (120 BPM).
  std::vector<double> ons;
  for (const auto& tr : r->project->tracks)
    for (const ClipSlot& cl : tr->clips)
      if (cl.clip)
        for (const Note& n : cl.clip->notes)
          ons.push_back(static_cast<double>(cl.clip->start + n.start - cl.clip->contentStart) / static_cast<double>(kPpq) * 0.5 * kRate);
  std::sort(ons.begin(), ons.end());
  // Measured: a note's own onset stands out ≤ 8× (the same patch without the velocity cable: ≤ 8×); the clicks were
  // 13 … 20× at frame 0 of the block a released voice was retaken in (its new velocity stepping the Amount).
  std::vector<Click> cs = clicks(out, 12.0, 1e-4);
  std::sort(cs.begin(), cs.end(), [](const Click& a, const Click& b) { return a.size > b.size; });
  for (size_t i = 0; i < std::min<size_t>(cs.size(), 8); ++i) {
    const auto it = std::lower_bound(ons.begin(), ons.end(), static_cast<double>(cs[i].at));
    const double next = it != ons.end() ? *it - cs[i].at : -1.0, prev = it != ons.begin() ? cs[i].at - *(it - 1) : -1.0;
    MESSAGE("click at " << cs[i].at << " (" << cs[i].at / kRate << " s), " << cs[i].size << " x its neighbourhood; "
                        << prev << " samples after a note-on, " << next << " before the next");
  }
  CHECK(cs.empty());
}
