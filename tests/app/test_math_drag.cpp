// PF.9 (bug 2026-12-08_20-53-17): the ticket's project (tests/app/fixtures/mx16_bandpass: a 16-voice Basic Synth —
// Wavetable in Shape mode — into a Math module holding a hand-built band-pass) while a knob upstream of the Math
// circuit is dragged through the panel's own target (what the knob element calls), the engine rendering between the
// steps: nothing compiles (no structural compile, no JIT image), the Fold drag's tables arrive from the builder
// thread, every block runs under RtScope, and the output never stops (no silent block between sounding ones, nothing
// non-finite).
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
#include "pq/document/commands.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr uint32_t kBlock = 64;
constexpr TrackId kTrack{7063};
constexpr DeviceId kWavetableGroup{7091}, kWavetable{7092};

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

struct Rig {
  views::FakeTransport port;
  views::ViewContext ctx{port};
  std::unique_ptr<app::ProjectLink> link;
  views::ViewContext::Subscription sub;
  int64_t time = 0;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock), out;

  explicit Rig(bool jit) {
    ctx.setDeviceLibrary(&library());
    REQUIRE(openProject((std::filesystem::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / "mx16_bandpass").string(), ctx.store()).ok());
    NoteClip c;
    c.id = ctx.store().ids().clip();
    c.start = 0;
    c.length = 1000 * kPpq;
    std::vector<Note> notes;
    for (uint32_t v = 0; v < 16; ++v) {
      Note n;
      n.id = ctx.store().ids().note();
      n.start = 0;
      n.length = 1000 * kPpq;
      n.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>((v * 5) % 36) - 12, 0);
      n.velocity = 90.0f;
      notes.push_back(n);
    }
    c.notes = NoteSeq::fromNotes(std::move(notes)).value();
    REQUIRE(ctx.store().dispatch(AddClip{kTrack, std::make_shared<const NoteClip>(std::move(c))}).ok());
    app::LinkConfig cfg;
    cfg.compileThread = false;
    cfg.sleepAfterMs = 0.0f;
    cfg.jit = jit;
    auto made = app::ProjectLink::create(cfg, ctx.doc());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    sub = ctx.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    link->flush();
    REQUIRE(link->waitForMetaTables());
    link->play(0);
    if (jit) {
      for (int i = 0; i < 200000; ++i) {
        const app::JitStats js = link->jitStats();
        if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages) break;
        run(1, false);
      }
      REQUIRE(link->jitStats().errors == 0);
    }
    run(200, false);
  }
  void run(uint32_t blocks, bool keep = true) {
    for (uint32_t b = 0; b < blocks; ++b) {
      float* ch[2] = {l.data(), r.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
      }
      time += kBlock;
      if (keep) out.insert(out.end(), l.begin(), l.end());
    }
  }
};

float blockPeak(const std::vector<float>& x, size_t b) {
  float m = 0.0f;
  for (uint32_t i = 0; i < kBlock; ++i) m = std::max(m, std::fabs(x[b * kBlock + i]));
  return m;
}

}  // namespace

TEST_CASE("PF.9 (bug 2026-12-08_20-53-17): dragging the Wavetable's Fold knob upstream of the Math band-pass compiles "
          "nothing and never interrupts the audio — interpreter and JIT, every block under RtScope") {
  for (const bool jit : {false, true}) {
    CAPTURE(jit);
    Rig r(jit);
    const std::unique_ptr<views::panel::PanelTarget> target = views::panel::makeDocPanelTarget(r.ctx, kWavetableGroup, [] { return nullptr; });
    const Binding fold = controlBinding(kWavetable, "fold");
    REQUIRE(target->info(fold).valid);
    const uint64_t compiles0 = r.link->stats().compiles, published0 = r.link->compilesPublished();
    const app::JitStats j0 = r.link->jitStats();
    const uint64_t tables0 = r.link->metaTableStats().built;
    target->begin(fold, "Panel Knob");
    constexpr int kSteps = 120;  // 1.2 s at 100 Hz: up, down and across the unfolded position
    for (int i = 0; i < kSteps; ++i) {
      const double ph = std::fmod(i / 60.0, 1.0);
      target->setPosition(fold, 0.6 * (ph < 0.5 ? 2.0 * ph : 2.0 - 2.0 * ph));
      r.run(8);  // ≈ 10.7 ms of audio per step; the tables arrive whenever the builder thread has them
    }
    target->end();
    r.run(64);
    r.link->flush();
    // (The builder thread runs below normal: on a loaded machine none of the drag's tables was done by its end.)
    REQUIRE(r.link->waitForMetaTables());
    CHECK(r.link->stats().compiles == compiles0);
    CHECK(r.link->compilesPublished() == published0);
    CHECK(r.link->jitStats().wanted == j0.wanted);
    CHECK(r.link->metaTableStats().built > tables0);  // (the drag did reach the tables)
    const size_t blocks = r.out.size() / kBlock;
    uint32_t silent = 0, bad = 0;
    float quietest = 1e9f, loudest = 0.0f;
    for (size_t b = 0; b < blocks; ++b) {
      const float p = blockPeak(r.out, b);
      if (!std::isfinite(p)) ++bad;
      if (p < 1e-4f) ++silent;
      quietest = std::min(quietest, p);
      loudest = std::max(loudest, p);
    }
    CHECK(bad == 0);
    CHECK(silent == 0);
    // 16 held notes through the band-pass: every 1.3 ms block carries signal; a block at a small fraction of the
    // loudest would be a gap.
    CHECK(quietest > 0.02f * loudest);
    MESSAGE("blocks " << blocks << ", peak per block " << quietest << " … " << loudest << ", tables built "
                      << r.link->metaTableStats().built - tables0);
  }
}
