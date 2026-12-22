// TMM.7: the Wavetable face — its display model (dense frames by the builder's rules at display resolution, the bake
// through the shared formulas, keyframe harmonics, the source cycle a new keyframe takes), goldens at zoom 0.1 / 0.5 /
// 1 / 2 and 1x / 2x (and with eight synthetic voices spread over the frames), the same primitives at every zoom, tiles
// equal to direct drawing, voice fades, taps → dots within one displayed frame, every gesture through the project patch
// view as one undo step (position, phase, knobs, warp mode, keyframe select / move / snap / add / delete, gap mode,
// the Phase / Shape switch and the oversampling cell), WT.7's table selector (step, menu, Save to User, overwrite,
// delete), and the live layer's paint cost.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <array>
#include <memory>
#include <numbers>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "../../src/views/src/meta/faces.h"
#include "../../src/views/src/meta/wavetable_model.h"
#include "../ui/golden_check.h"
#include "../ui/thread_cpu.h"
#include "../support/blocks.h"
#include "pq/document/edit_meta.h"
#include "pq/document/meta.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/dsp/wave_live.h"
#include "pq/dsp/wave_warp.h"
#include "pq/meta/registry.h"
#include "pq/meta/table_builder.h"
#include "pq/meta/wavetable.h"
#include "pq/meta/wavetable_factory.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/overlay.h"
#include "pq/ui/image.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/renderer.h"
#include "pq/ui/scene_textures.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/views/circuit/circuit_canvas.h"
#include "pq/views/circuit/circuit_viewer.h"
#include "pq/views/fake_transport.h"
#include "pq/views/meta/face_targets.h"
#include "pq/views/browser/library.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
namespace fs = std::filesystem;

namespace {

const meta::Type& wtType() { return meta::wavetableType(); }

const doc::DeviceLibrary& devLibrary() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

std::vector<float> basic(dsp::BasicCycle c) {
  const AlignedBuffer<float> b = dsp::basicCycle(c);
  return {b.span().begin(), b.span().end()};
}

// Fixed state (the goldens): phase 0.3, position 0.4, warp 0.25 (bend), the demo table.
class WtTarget final : public MetaTarget {
public:
  double v[8] = {0.3, 0.4, 0.0, 0.25, 0.0, 0.0, 0.0, 0.0};  // (WT.3: pd, drive, bias)
  double s[2] = {0.0, 0.0};
  meta::DataPtr d = project_patch::demoWavetableData();
  double value(size_t p) const override { return p < 8 ? v[p] : 0.0; }
  void begin(const char*) override {}
  void set(size_t p, double x) override {
    if (p < 8) v[p] = x;
  }
  void end() override {}
  void cancel() override {}
  void reset(size_t p) override {
    if (p < 8) v[p] = wtType().params[p].def;
  }
  double setting(size_t i) const override { return i < 2 ? s[i] : 0.0; }
  void setSetting(size_t i, double x) override {
    if (i < 2) s[i] = x;
  }
  meta::DataPtr data() const override { return d; }
  void setData(meta::DataPtr x) override { d = std::move(x); }
  const meta::Type* targetType() const noexcept override { return &wtType(); }
};

// A patch whose one meta call is a Wavetable: its phase input wired (and its position input when `posWired`).
std::shared_ptr<const circuit::CircuitScene> wtScene(bool posWired) {
  const std::string text = std::string("patch WtDemo {\n  in    ph  : audio\n") + (posWired ? "  in    pm  : audio\n" : "") +
                           "  out   y   : audio\n  wt1 = meta_wavetable(ph" + (posWired ? ", pm" : "") + ")\n  y = wt1\n}\n";
  auto doc = circuit::loadPatchDocument((fs::temp_directory_path() / "pq_meta_wt_face_test.pqp").string(), text);
  REQUIRE_MESSAGE(doc.ok(), (doc.ok() ? "" : doc.error().message));
  const graph::Patch* p = (*doc)->find("WtDemo");
  REQUIRE(p != nullptr);
  return circuit::buildScene(*p);
}

// Eight voices: phases spread, each at its own position (the pos input modulated) when `spread`.
std::vector<SyntheticVoices::Voice> eightVoices(bool spread) {
  std::vector<SyntheticVoices::Voice> v;
  for (uint32_t k = 0; k < 8; ++k)
    v.push_back({k, 3.0 + 1.3 * k, 0.06 + 0.117 * k, spread ? 0.08 + 0.12 * k : 0.4});
  return v;
}

struct WtRig {
  std::unique_ptr<GpuContext> gpu;
  std::unique_ptr<Renderer> renderer;
  SceneTextures tex;
  PaintResources res, resNoTiles;
  UiTree tree;
  circuit::CircuitCanvas* canvas = nullptr;
  std::unique_ptr<OffscreenTarget> target;
  DrawList dl;
  uint32_t w = 0, h = 0;
  double now = 0.0;
  SyntheticVoices voices;
  float scale = 1.0f;
  WtTarget* bound = nullptr;

  WtRig(uint32_t lw, uint32_t lh, float sc, bool withVoices, bool posWired = false) : scale(sc) {
    GpuOptions o;
    o.validation = true;
    auto g = GpuContext::create(o);
    REQUIRE_MESSAGE(g.ok(), (g.ok() ? "" : g.error().message));
    gpu = std::move(*g);
    auto r = Renderer::create(*gpu, OffscreenTarget::kFormat, 1);
    REQUIRE(r.ok());
    renderer = std::move(*r);
    auto t = createSceneTextures(*renderer, UiScale(sc));
    REQUIRE(t.ok());
    tex = std::move(*t);
    res = paintResources(tex);
    resNoTiles = res;
    resNoTiles.tiles = nullptr;
    const UiScale s(sc);
    w = static_cast<uint32_t>(s.px(static_cast<float>(lw)));
    h = static_cast<uint32_t>(s.px(static_cast<float>(lh)));
    tree.setViewport(w, h, s);
    tree.setResources(&res);
    canvas = &tree.emplaceRoot<circuit::CircuitCanvas>("circuit");
    if (withVoices) {
      voices.setVoices(eightVoices(posWired));
      voices.advance(1.0 / 60.0);
      voices.freeze();
    }
    canvas->faceBinder = [this, withVoices](const circuit::SceneFace&) {
      circuit::CircuitCanvas::FaceBinding b;
      auto t = std::make_unique<WtTarget>();
      bound = t.get();
      b.target = std::move(t);
      b.voices = withVoices ? &voices : nullptr;
      return b;
    };
    canvas->setScene(wtScene(posWired), false);
    auto tg = OffscreenTarget::create(*gpu, w, h, 1);
    REQUIRE(tg.ok());
    target = std::move(*tg);
    tree.layoutNow();
  }
  void centre(double zoom) {
    REQUIRE(canvas->faceCount() == 1);
    const circuit::SceneNode& n = canvas->scene()->nodes[canvas->faceNode(0)];
    circuit::CircuitCanvas::View v;
    v.zoom = zoom;
    const double lw = canvas->rect().w / static_cast<double>(scale), lh = canvas->rect().h / static_cast<double>(scale);
    v.x = n.x + 102.0 - lw / zoom * 0.5;
    v.y = n.y + 143.0 - lh / zoom * 0.5;
    canvas->setView(v);
  }
  void settle() {
    for (int i = 0; i < 400 && (tree.needsFrame() || tree.nextWakeTime() <= now + 1.0); ++i) {
      now = std::max(now + 1.0 / 144.0, std::min(tree.nextWakeTime(), now + 1.0));
      tree.update(now);
      tex.text->beginFrame();
      dl.reset(w, h);
      tree.paint(dl, res, now);
      if (res.tiles) res.tiles->beginFrame();
    }
  }
  Image draw(const PaintResources& r) {
    tex.text->beginFrame();
    dl.reset(w, h);
    tree.paint(dl, r, now);
    REQUIRE(target->draw(*renderer, dl, kSceneClearColor).ok());
    auto img = target->read();
    REQUIRE(img.ok());
    return std::move(*img);
  }
};

void checkImage(const std::string& name, const Image& img) {
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
  if (!ref) {
    (void)writePng(name + ".actual.png", img);
    FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
    return;
  }
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, img, *ref, true, &d));
  MESSAGE(name << ": " << pq::ui::test::describe(d));
}

std::string zoomName(double z) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%g", z);
  return buf;
}

uint32_t rigW(double zoom) { return static_cast<uint32_t>(std::max(96.0, std::ceil(204.0 * zoom + 48.0))); }
uint32_t rigH(double zoom) { return static_cast<uint32_t>(std::max(96.0, std::ceil(286.0 * zoom + 48.0))); }

}  // namespace

// ---- the display model ----------------------------------------------------------------------------------------------

TEST_CASE("wavetable face model: dense frames follow the builder's rules; the bake uses the shared formulas") {
  meta::WavetableData d;
  d.keyframes.push_back({0.0f, basic(dsp::BasicCycle::Sine)});
  d.keyframes.push_back({1.0f, basic(dsp::BasicCycle::Square)});
  d.frames = 5;
  wt::Model m;
  REQUIRE(m.update(meta::wavetableData(d), {}));
  REQUIRE(m.ok());
  CHECK(m.frames() == 5u);
  // Frame 0 is the sine (display-smoothed: within 1 % of the exact value), sampled at kPoints phases.
  const auto f0 = m.frame(0);
  REQUIRE(f0.size() == wt::kPoints + 1);
  for (uint32_t i = 0; i < wt::kPoints; i += 16)
    CHECK(f0[i] == doctest::Approx(std::sin(2.0 * std::numbers::pi * i / wt::kPoints)).epsilon(0.01).scale(1.0));
  CHECK(f0[wt::kPoints] == f0[0]);
  // Spectral morph: the middle frame's fundamental magnitude is the average of the two keyframes'.
  float amp0[wt::kBars], amp1[wt::kBars], ph[wt::kBars];
  m.harmonics(0, amp0, ph);
  CHECK(amp0[0] == doctest::Approx(1.0));
  CHECK(amp0[2] < 1e-4f);
  CHECK(ph[0] == doctest::Approx(0.0).scale(1.0));  // a sine sits at phase 0
  m.harmonics(1, amp1, ph);
  CHECK(amp1[2] == doctest::Approx(1.0 / 3.0).epsilon(0.02));  // a square: odd harmonics, 1/h
  CHECK(amp1[1] < 1e-3f);
  // Same pointer: nothing to do.
  CHECK_FALSE(m.update(m.dataPtr(), {}));
  // The bake: fold through dsp::foldValue at every displayed phase of the sine frame (one keyframe).
  meta::WavetableData one;
  one.keyframes.push_back({0.0f, basic(dsp::BasicCycle::Sine)});
  wt::Model f;
  wt::Bake b;
  b.fold = 0.4f;
  REQUIRE(f.update(meta::wavetableData(one), b));
  CHECK(f.frames() == 1u);
  wt::Model plain;
  REQUIRE(plain.update(meta::wavetableData(one), {}));
  for (uint32_t i = 0; i < wt::kPoints; i += 8)
    CHECK(f.frame(0)[i] == doctest::Approx(dsp::foldValue(static_cast<double>(plain.frame(0)[i]), 0.4)).epsilon(1e-5).scale(1.0));
  // bug-wavetable: at the knob's top (θ = 12π) too — the face's bake reads the same formula the table's bake does.
  wt::Model top;
  wt::Bake bt;
  bt.fold = 1.0f;
  REQUIRE(top.update(meta::wavetableData(one), bt));
  for (uint32_t i = 0; i < wt::kPoints; i += 4)
    CHECK(top.frame(0)[i] == doctest::Approx(std::sin(12.0 * std::numbers::pi * plain.frame(0)[i])).epsilon(1e-5).scale(1.0));
  // A louder-than-full-scale bake is drawn to fit.
  CHECK(f.gain() <= 1.0f);
}

// BR.J (bug 2026-11-27_17-57-03: "after ~10 minutes the wavetable visuals stop updating when knobs move"): every knob
// move publishes a new table of one size, so once the allocator recycles blocks (minutes into a session) a new table
// lands where an old one lay. The heard key (the canvas's tile key) must still be new: fast-forwarded here by
// placing table after table at the same few addresses, as a long session's allocator does.
TEST_CASE("wavetable face model (BR.J): a heard table at a recycled address still has a new key — no stale tiles") {
  const dsp::FrameTableLayout L = dsp::frameTableLayout(48000.0).value();
  std::array<std::optional<dsp::FrameTable>, 3> blocks;  // three "heap blocks", reused in turn
  auto place = [&](size_t block, float level) {
    blocks[block] = dsp::FrameTable::allocate(L, 1).value();
    float* row = blocks[block]->mutableRow(0, 0);
    const int32_t n = static_cast<int32_t>(L.length[0]), g = static_cast<int32_t>(dsp::kFrameTableGuard);
    for (int32_t i = -g; i < n + g; ++i)  // the row and its wrapped guards
      row[i] = level * static_cast<float>(std::sin(2.0 * std::numbers::pi * ((i + n) % n) / n));
    // The aliasing constructor: a pointer to the block that owns nothing (the block outlives the Heard's use).
    return std::shared_ptr<const dsp::FrameTable>(std::shared_ptr<void>{}, &*blocks[block]);
  };
  wt::Heard h;
  std::set<uint64_t> seen;
  float prev = 0.0f;
  for (uint32_t step = 0; step < 600; ++step) {  // a long drag: 600 tables over 3 addresses
    const size_t block = step % blocks.size();
    std::shared_ptr<const dsp::FrameTable> t = place(block, 0.1f + 0.001f * static_cast<float>(step));
    REQUIRE(t.get() == &*blocks[block]);
    CHECK(h.update(std::move(t), 0, {}));
    CHECK(seen.insert(h.key()).second);  // never a key an earlier table had
    // What is drawn is this table's frame (a new key drops the thumbnails): louder every step.
    const float peak = h.frame(0)[wt::kPoints / 4];
    CHECK(peak > prev);
    prev = peak;
  }
  // The same table, level and controls again: nothing changed, the key stays.
  const uint64_t k = h.key();
  std::shared_ptr<const dsp::FrameTable> same(std::shared_ptr<void>{}, h.table());
  CHECK_FALSE(h.update(same, 0, {}));
  CHECK(h.key() == k);
}

// AQ.6: at every table level a note crossed (one in six semitones), and at every pause (level 0), the stack was read again
// under a new key: a tile, and a repaint of the whole circuit view with it.
TEST_CASE("wavetable face model (AQ.6): a level heard before is found again; with no shape in the table the levels that hold "
          "all the stack shows share one") {
  const AlignedBuffer<float> saw = dsp::basicCycle(dsp::BasicCycle::Saw), sq = dsp::basicCycle(dsp::BasicCycle::Square);
  const dsp::Keyframe keys[] = {{0.0f, saw.span()}, {0.6f, sq.span()}};
  dsp::FrameTableSpec spec;
  spec.keyframes = keys;
  spec.denseFrames = 16;
  dsp::FrameTableBuilder b;
  auto t = b.build(spec);
  REQUIRE(t.ok());
  const auto table = std::make_shared<const dsp::FrameTable>(std::move(t.value()));
  const std::vector<uint32_t>& top = table->layout().top;
  uint32_t last = 0;  // the last level with the thumbnails' 127 harmonics
  while (last + 1 < top.size() && top[last + 1] >= wt::kPoints / 2 - 1) ++last;
  REQUIRE(last >= 2);
  REQUIRE(last + 3 < top.size());
  const uint32_t high = last + 3;
  auto rowOf = [](const wt::Heard& h, uint32_t f) { return std::vector<float>(h.frame(f).begin(), h.frame(f).end()); };
  wt::Heard h;
  CHECK(h.update(table, 0, {}, false));
  const uint64_t stack = h.key(), sound = h.soundKey();
  const std::vector<float> row = rowOf(h, 5);
  const float gain = h.gain();
  CHECK(h.update(table, 1, {}, false));  // the sounding frame is another, the stack is not
  CHECK(h.level() == 1u);
  CHECK(h.key() == stack);
  CHECK(h.soundKey() != sound);
  CHECK(h.update(table, high, {}, false));
  const uint64_t highStack = h.key(), highSound = h.soundKey();
  CHECK(highStack != stack);
  const std::vector<float> highRow = rowOf(h, 5);
  CHECK(highRow != row);
  for (int i = 0; i < 3; ++i) {  // to and fro: what each had
    CHECK(h.update(table, 0, {}, false));
    CHECK(h.key() == stack);
    CHECK(h.soundKey() == sound);
    CHECK(rowOf(h, 5) == row);
    CHECK(h.gain() == gain);
    CHECK(h.update(table, high, {}, false));
    CHECK(h.key() == highStack);
    CHECK(h.soundKey() == highSound);
    CHECK(rowOf(h, 5) == highRow);
  }
  CHECK_FALSE(h.update(table, high, {}, false));
  // The shared stack is each of those levels' own first 127 harmonics to under a pixel (7e-3 of full scale on a 300 px
  // display). (The level's own 512 reads folded a saw's harmonics back beside its jump: a point 0.24 off.)
  (void)h.update(table, 0, {}, false);
  constexpr uint32_t kReads = 4096, kShown = wt::kPoints / 2 - 1;
  std::vector<double> phase(kReads), x(kReads), c(kReads), s(kReads);
  for (uint32_t i = 0; i < kReads; ++i) {
    phase[i] = static_cast<double>(i) / kReads;
    c[i] = std::cos(2.0 * std::numbers::pi * phase[i]);
    s[i] = std::sin(2.0 * std::numbers::pi * phase[i]);
  }
  for (uint32_t level = 0; level <= last; ++level) {
    double worst = 0.0;
    for (const uint32_t f : {0u, 5u, 15u}) {
      dsp::readFrameTableReferenceMany(table->view(), phase.data(), kReads, f / 15.0, level, x.data());
      std::vector<double> want(wt::kPoints, std::accumulate(x.begin(), x.end(), 0.0) / kReads);
      for (uint32_t k = 1; k <= kShown; ++k) {
        double re = 0.0, im = 0.0;
        for (uint32_t i = 0; i < kReads; ++i) {
          re += x[i] * c[i * k % kReads];
          im += x[i] * s[i * k % kReads];
        }
        const double a = std::numbers::pi * k / (kShown + 1), taper = std::sin(a) / a;  // (the picture's own Lanczos taper)
        for (uint32_t i = 0; i < wt::kPoints; ++i)
          want[i] += 2.0 * taper / kReads * (re * c[i * (kReads / wt::kPoints) * k % kReads] + im * s[i * (kReads / wt::kPoints) * k % kReads]);
      }
      for (uint32_t i = 0; i < wt::kPoints; ++i) worst = std::max(worst, std::fabs(want[i] - static_cast<double>(h.frame(f)[i])));
    }
    CHECK_MESSAGE(worst < 4e-3, level << ": " << worst);
  }
  // A shape in the table, or a control on top of it, makes each level's picture its own; those are kept too.
  wt::Bake live;
  live.fold = 0.2f;
  const std::pair<wt::Bake, bool> own[] = {{wt::Bake{}, true}, {live, false}, {live, true}};
  for (const auto& [controls, baked] : own) {
    (void)h.update(table, 0, controls, baked);
    const uint64_t k0 = h.key();
    CHECK(h.update(table, 1, controls, baked));
    CHECK(h.key() != k0);
    CHECK(h.update(table, 0, controls, baked));
    CHECK(h.key() == k0);
  }
  // Another value of the control: everything anew.
  (void)h.update(table, 0, live, false);
  const uint64_t k = h.key();
  live.fold = 0.21f;
  CHECK(h.update(table, 0, live, false));
  CHECK(h.key() != k);
  CHECK(h.update(nullptr, 0, {}, false));
  CHECK_FALSE(h.active());
  CHECK(h.frame(0).empty());
}

TEST_CASE("wavetable face model: the source cycle at a keyframe is that keyframe; between, the reader's frame blend") {
  meta::WavetableData d;
  d.keyframes.push_back({0.0f, basic(dsp::BasicCycle::Saw)});
  d.keyframes.push_back({1.0f, basic(dsp::BasicCycle::Sine)});
  d.gaps = {dsp::GapMode::Crossfade};
  d.frames = 3;
  wt::Model m;
  REQUIRE(m.update(meta::wavetableData(d), {}));
  // At the last keyframe: the sine (band-limited reconstruction: exact for a sine).
  const std::vector<float> c1 = m.sourceCycle(1.0f);
  const std::vector<float> s = basic(dsp::BasicCycle::Sine);
  REQUIRE(c1.size() == s.size());
  double worst = 0.0;
  for (size_t i = 0; i < s.size(); ++i) worst = std::max(worst, std::fabs(double(c1[i]) - s[i]));
  CHECK(worst < 1e-5);
  // Crossfade gap, position 0.5 = dense frame 1 exactly: the average of the saw (band-limited) and the sine.
  const std::vector<float> c = m.sourceCycle(0.5f);
  const std::vector<float> c0 = m.sourceCycle(0.0f);
  for (size_t i = 0; i < s.size(); i += 64) CHECK(c[i] == doctest::Approx(0.5 * (c0[i] + c1[i])).epsilon(1e-4).scale(1.0));
}

TEST_CASE("wavetable face model: a data change and a baked knob step cost little (UI thread)" *
          doctest::test_suite("perf")) {  // wall-clock bounds: load-sensitive
  wt::Model m;
  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(m.update(project_patch::demoWavetableData(), {}));
  (void)m.gain();  // TMM.16: the frames are rendered when first needed
  const auto t1 = std::chrono::steady_clock::now();
  double bakeMs = 0.0;
  for (int i = 1; i <= 10; ++i) {
    wt::Bake b;
    b.fold = 0.05f * static_cast<float>(i);
    const auto a = std::chrono::steady_clock::now();
    REQUIRE(m.update(m.dataPtr(), b));
    (void)m.gain();
    bakeMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
  }
  const double dataMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
  MESSAGE("model: data change (3 keyframes, 64 frames) " << dataMs << " ms; baked fold step " << bakeMs / 10.0 << " ms");
#if PQ_OPTIMIZED
  CHECK(dataMs < 20.0);
  CHECK(bakeMs / 10.0 < 5.0);
#endif
}

TEST_CASE("wavetable face (WT.1): a new heard table (a knob step) is drawn within a frame's budget (UI thread)" *
          doctest::test_suite("perf")) {  // wall-clock bounds: load-sensitive
  // The ticket's table (2026-12-09_17-16-07): saw at 0, square at 0.6, 64 frames, a baked fold. Per knob step the
  // face gets a new table: every thumbnail of the stack, the gain and the highlighted frame are read again.
  const AlignedBuffer<float> saw = dsp::basicCycle(dsp::BasicCycle::Saw), sq = dsp::basicCycle(dsp::BasicCycle::Square);
  const dsp::Keyframe keys[] = {{0.0f, saw.span()}, {0.6f, sq.span()}};
  dsp::FrameTableSpec spec;
  spec.keyframes = keys;
  spec.denseFrames = 64;
  dsp::FrameTableBuilder b;
  wt::Heard h;
  double worst = 0.0, total = 0.0;
  std::vector<float> sound(wt::kSoundPoints + 1);
  for (int i = 1; i <= 8; ++i) {
    spec.bake.fold = 0.03f * static_cast<float>(i);
    auto t = b.build(spec);
    REQUIRE(t.ok());
    auto table = std::make_shared<const dsp::FrameTable>(std::move(t.value()));
    const auto a = std::chrono::steady_clock::now();
    REQUIRE(h.update(table, 0, {}));
    for (uint32_t f = 0; f < 64; ++f) (void)h.frame(f);
    (void)h.gain();
    h.sounding(0.37f, sound);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - a).count();
    worst = std::max(worst, ms);
    total += ms;
  }
  MESSAGE("heard table step (64 thumbnails, gain, the sounding frame): mean " << total / 8 << " ms, worst " << worst << " ms");
#if PQ_OPTIMIZED
  CHECK(total / 8 < 8.0);
#endif
}

// BR.AM (ticket 2026-12-16_16-38-42): an envelope on fold and pd moves the live controls every displayed frame; each
// move reshaped the stack, the gain and the highlighted frame from scratch (≈ 70 ms a frame in the app: 10 fps).
double liveStepMs(uint32_t level, double* worstOut) {
  const AlignedBuffer<float> saw = dsp::basicCycle(dsp::BasicCycle::Saw), sq = dsp::basicCycle(dsp::BasicCycle::Square);
  const dsp::Keyframe keys[] = {{0.0f, saw.span()}, {0.6f, sq.span()}};
  dsp::FrameTableSpec spec;
  spec.keyframes = keys;
  spec.denseFrames = 256;  // (the ticket's table: 256 dense frames; the stack draws every 4th)
  dsp::FrameTableBuilder b;
  auto t = b.build(spec);
  REQUIRE(t.ok());
  auto table = std::make_shared<const dsp::FrameTable>(std::move(t.value()));
  wt::Heard h;
  std::vector<float> sound(wt::kSoundPoints + 1);
  double worst = 0.0, total = 0.0;
  for (int i = 0; i <= 8; ++i) {
    wt::Bake live;  // the ticket's Wavetable: Bend 0.88, bias 0.41; fold and pd on the envelope
    live.warp = 0.88f;
    live.bias = 0.41f;
    live.fold = 0.02f * static_cast<float>(i + 1);
    live.pd = 0.12f + 0.01f * static_cast<float>(i);
    const double a = pq::test::threadCpuUs();  // SW.P4: the thread's own CPU time (not time preempted)
    REQUIRE(h.update(table, level, live));
    for (uint32_t f = 0; f < 256; f += 4) (void)h.frame(f);
    (void)h.gain();
    h.sounding(0.37f, sound);
    for (int v = 0; v < 400; ++v) (void)h.soundAt(0.37f, static_cast<float>(v) / 400.0f);  // a voice's glow
    const double ms = (pq::test::threadCpuUs() - a) / 1000.0;
    if (i == 0) continue;  // (the first step also reads the table's cycles once)
    worst = std::max(worst, ms);
    total += ms;
  }
  *worstOut = worst;
  return total / 8;
}

TEST_CASE("wavetable face model (BR.AM): live controls on the kept cycles draw what the reference reads draw") {
  // The float transform's smoothing equals the double one's.
  std::vector<double> x(1024);
  for (size_t i = 0; i < x.size(); ++i) x[i] = std::sin(0.37 * i) + 0.3 * std::cos(2.1 * i + 0.4) - 0.1;
  std::vector<float> a(wt::kPoints + 1), c(wt::kPoints + 1), xf, fre, fim, sigma;
  std::vector<double> re, im;
  dsp::RealFft fft(1024), inv(wt::kPoints);
  wt::smoothFrame(x, 100, a, re, im);
  for (const uint32_t top : {100u, 100u, 40u}) {  // (the σ factors kept, then rebuilt for another top)
    if (top != 100u) wt::smoothFrame(x, top, a, re, im);
    wt::smoothFrameFast(x, top, c, fft, inv, xf, fre, fim, sigma);
    for (size_t i = 0; i < a.size(); ++i) CHECK(c[i] == doctest::Approx(a[i]).epsilon(2e-5).scale(1.0));
  }
  // The sounding frame and a thumbnail under live controls (the ticket's: Bend 0.88, bias 0.41, fold, pd) against
  // the reference reads with the shared formulas in double, smoothed alike, at the richest level and a high one.
  const AlignedBuffer<float> saw = dsp::basicCycle(dsp::BasicCycle::Saw), sq = dsp::basicCycle(dsp::BasicCycle::Square);
  const dsp::Keyframe keys[] = {{0.0f, saw.span()}, {0.6f, sq.span()}};
  dsp::FrameTableSpec spec;
  spec.keyframes = keys;
  spec.denseFrames = 64;
  dsp::FrameTableBuilder b;
  auto t = b.build(spec);
  REQUIRE(t.ok());
  auto table = std::make_shared<const dsp::FrameTable>(std::move(t.value()));
  wt::Bake live;
  live.warp = 0.88f;
  live.bias = 0.41f;
  live.fold = 0.12f;
  live.pd = 0.3f;
  for (const uint32_t level : {0u, 6u}) {
    CAPTURE(level);
    wt::Heard h;
    REQUIRE(h.update(table, level, live));
    std::vector<float> sound(wt::kSoundPoints + 1), want(wt::kSoundPoints + 1), thumb(wt::kPoints + 1);
    h.sounding(0.37f, sound);
    const dsp::Shaping sh = live.shaping();
    const dsp::ValueShape vs = dsp::valueShape(sh.fold, sh.drive, sh.bias);
    auto refRead = [&](double u, uint32_t n) {
      std::vector<double> r(n);
      for (uint32_t i = 0; i < n; ++i) {
        const dsp::WarpTaps<double> tp = dsp::shapedTaps(sh, static_cast<double>(i) / n);
        r[i] = dsp::shapeValue(dsp::readFrameTableReference(table->view(), tp.a, u, level), vs);
      }
      return r;
    };
    wt::smoothFrame(refRead(0.37f, 2048), table->layout().top[level], want, re, im);
    double worst = 0.0;
    for (size_t i = 0; i < sound.size(); ++i) worst = std::max(worst, std::fabs(double(sound[i]) - want[i]));
    MESSAGE("sounding frame vs the reference reads: " << worst);
    CHECK(worst < 2e-3);  // (a pixel of a 300 px tall display is 7e-3 of full scale)
    const uint32_t f = 21;
    wt::smoothFrame(refRead(static_cast<double>(f) / 63.0, 4 * wt::kPoints), table->layout().top[level], thumb, re, im);
    const auto got = h.frame(f);
    worst = 0.0;
    for (size_t i = 0; i < thumb.size(); ++i) worst = std::max(worst, std::fabs(double(got[i]) - thumb[i]));
    MESSAGE("thumbnail vs the reference reads: " << worst);
    CHECK(worst < 2e-3);
    // A voice's dot on the drawn curve.
    CHECK(h.soundAt(0.37f, 0.25f) == doctest::Approx(sound[wt::kSoundPoints / 4]).epsilon(1e-6));
  }
}

// SW.P4: 3.2 … 4.6 ms on a shared machine before the reads went 4 to an AVX2 vector (dsp::readFrameTableReferenceMany)
// and the smoothing's inverse transform to PFFFT (wt::smoothFrameFast); ~1.8 ms after, in the thread's CPU time.
TEST_CASE("wavetable face (BR.AM): a modulated control's step is drawn well within a frame (UI thread)" *
          doctest::test_suite("perf")) {  // CPU-time bounds
  for (const uint32_t level : {0u, 7u}) {
    double worst = 0.0;
    const double mean = liveStepMs(level, &worst);
    MESSAGE("live control step at level " << level << " (256 frames: 64 thumbnails drawn, gain, the sounding frame, 400 glow reads): mean "
                                          << mean << " ms, worst " << worst << " ms");
#if PQ_OPTIMIZED
    CHECK(mean < 3.0);
#endif
  }
}

// ---- goldens and the canvas -------------------------------------------------------------------------------------

TEST_CASE("wavetable face: golden at zoom 0.1 / 0.5 / 1 / 2, 1x and 2x") {
  for (const float scale : {1.0f, 2.0f})
    for (const double zoom : {0.1, 0.5, 1.0, 2.0}) {
      WtRig rig(rigW(zoom), rigH(zoom), scale, false);
      rig.centre(zoom);
      rig.settle();
      const std::string name = "meta-wavetable-z" + zoomName(zoom) + "-" + zoomName(scale) + "x";
      CAPTURE(name);
      CHECK(rig.canvas->stats().facesPainted == 1u);
      // settled: body, tracks, frame, the stacked frames, the harmonic bars (2), their slots, the glyphs (TMM.13-fix2);
      // WT.6: at 4 device px per unit the face (204 × 286) is taller than an atlas page: its whole-face layers draw
      // directly
      if (zoom * scale < 4.0) CHECK(rig.canvas->stats().faceLayersFromTiles == 8u);
      else CHECK(rig.canvas->stats().faceLayersFromTiles + rig.canvas->stats().faceLayersDirect == 8u);
      checkImage(name, rig.draw(rig.res));
    }
}

TEST_CASE("wavetable face: golden with eight voices, each on its own frame (the pos input modulated), zoom 2") {
  for (const float scale : {1.0f, 2.0f}) {
    WtRig rig(rigW(2.0), rigH(2.0), scale, true, true);
    rig.centre(2.0);
    rig.settle();
    REQUIRE(rig.canvas->faceAt(0).sounding().size() == 8u);
    const std::string name = "meta-wavetable-poly-z2-" + zoomName(scale) + "x";
    checkImage(name, rig.draw(rig.res));
  }
}

TEST_CASE("wavetable face (WT.6): goldens — the second knob row in use, the tilted stack, a reorder's drop line, zoom 2") {
  for (const float scale : {1.0f, 2.0f}) {
    WtRig rig(rigW(2.0), rigH(2.0), scale, false);
    rig.centre(2.0);
    rig.settle();
    REQUIRE(rig.bound != nullptr);
    rig.bound->v[meta::kWtFold] = 0.15;
    rig.bound->v[meta::kWtPd] = 0.5;
    rig.bound->v[meta::kWtDrive] = 0.25;
    rig.bound->v[meta::kWtBias] = -0.3;
    MetaFace& f = rig.canvas->faceAt(0);
    rig.tree.invalidateAll();
    rig.canvas->markDirty();
    rig.settle();
    checkImage("meta-wavetable-knobs2-z2-" + zoomName(scale) + "x", rig.draw(rig.res));
    if (scale != 1.0f) continue;
    auto press = [&](FacePointer::Kind k, Vec2 l, Vec2 dev, uint8_t clicks = 1) {
      FacePointer e;
      e.kind = k;
      e.local = l;
      e.device = dev;
      e.clicks = clicks;
      e.pxPerUnit = 2.0f;
      e.uiScale = 1.0f;
      return f.onPointer(e);
    };
    // The tilt: a drag down the display's middle (all of it: the full 45 degrees).
    REQUIRE(press(FacePointer::Kind::Down, {90.0f, 120.0f}, {0.0f, 0.0f}));
    (void)press(FacePointer::Kind::Move, {90.0f, 160.0f}, {0.0f, 400.0f});
    (void)press(FacePointer::Kind::Up, {90.0f, 160.0f}, {0.0f, 400.0f});
    rig.tree.invalidateAll();
    rig.canvas->markDirty();
    rig.settle();
    checkImage("meta-wavetable-tilt-z2-1x", rig.draw(rig.res));
    REQUIRE(press(FacePointer::Kind::Down, {90.0f, 120.0f}, {0.0f, 0.0f}, 2));  // double-click: back to the default
    (void)press(FacePointer::Kind::Up, {90.0f, 120.0f}, {0.0f, 0.0f});
    // A reorder in progress: the middle keyframe (0.5) held above the top one — the drop line past the top marker.
    REQUIRE(press(FacePointer::Kind::Down, {171.5f, 125.0f}, {0.0f, 0.0f}));  // (posY(0.5))
    (void)press(FacePointer::Kind::Move, {171.5f, 72.0f}, {0.0f, -200.0f});
    rig.tree.invalidateAll();
    rig.canvas->markDirty();
    rig.settle();
    WavetableShown sh;
    REQUIRE(wavetableShown(f, sh));
    CHECK(sh.reordering);
    checkImage("meta-wavetable-reorder-z2-1x", rig.draw(rig.res));
    f.cancelDrag();
  }
}

TEST_CASE("wavetable face: the same primitives at every zoom; tiles equal direct drawing") {
  WtRig rig(500, 560, 1.0f, true, true);
  uint32_t prims[4] = {};
  const double zooms[4] = {0.1, 0.5, 1.0, 2.0};
  for (int k = 0; k < 4; ++k) {
    rig.centre(zooms[k]);
    rig.settle();
    (void)rig.draw(rig.res);
    CHECK(rig.canvas->stats().facesPainted == 1u);
    prims[k] = rig.canvas->stats().facePrimitives;
  }
  CHECK(prims[0] == prims[1]);
  CHECK(prims[1] == prims[2]);
  CHECK(prims[2] == prims[3]);
  CHECK(prims[0] > 150u);  // cells, sliders, markers, knobs, the highlighted frame, 8 voices with their reads
  for (const float scale : {1.0f, 2.0f})
    for (const double zoom : {0.5, 1.0, 2.0}) {
      WtRig r(rigW(zoom), rigH(zoom), scale, false);
      r.centre(zoom);
      r.settle();
      const Image tiled = r.draw(r.res);
      if (zoom * scale < 4.0) CHECK(r.canvas->stats().faceLayersFromTiles == 8u);  // (WT.6: see the goldens above)
      const Image direct = r.draw(r.resNoTiles);
      CHECK(r.canvas->stats().faceLayersDirect == 8u);
      const std::string name = "meta-wavetable-tiles-z" + zoomName(zoom) + "-" + zoomName(scale) + "x";
      CAPTURE(name);
      CHECK(pq::ui::test::matchesGolden(name, tiled, direct));
    }
}

namespace {
double gClock = 100.0;
double testClock() { return gClock; }
}  // namespace

TEST_CASE("wavetable face: taps reach the dots within one displayed frame; voices fade in and out over 80 ms") {
  MetaFace::setClock(&testClock);
  TestDriver d(800, 700);
  auto& canvas = d.setRoot<circuit::CircuitCanvas>("circuit");
  SyntheticVoices voices;
  canvas.faceBinder = [&](const circuit::SceneFace&) {
    circuit::CircuitCanvas::FaceBinding b;
    b.target = std::make_unique<WtTarget>();
    b.voices = &voices;
    return b;
  };
  canvas.setScene(wtScene(false), false);
  d.tree().layoutNow();
  REQUIRE(canvas.faceCount() == 1);
  const circuit::SceneNode& n = canvas.scene()->nodes[canvas.faceNode(0)];
  canvas.setView({n.x - 20.0, n.y - 20.0, 1.5});
  for (int i = 0; i < 10; ++i) d.step();
  MetaFace& f = canvas.faceAt(0);
  CHECK_FALSE(canvas.animatingFaces());
  // A voice starts: the next readout tick (OP.2: one displayed readout frame; it was a 1/60 s timer) shows its newest
  // phase.
  voices.setVoices({{3, 2.0, 0.25, 0.4}});
  canvas.wakeFaces();
  double t = d.now();
  const double tick = d.tree().nextReadoutTick() - t;
  CHECK(tick > 0.0);
  CHECK(tick <= 1.0 / 30.0);
  voices.advance(tick);
  const float expect = static_cast<float>(voices.voicesNow()[0].phase);
  t += tick + 1e-4;
  gClock += tick;
  d.tree().update(t);
  REQUIRE(f.sounding().size() == 1u);
  CHECK(f.sounding()[0].phase == doctest::Approx(expect));
  CHECK(f.sounding()[0].position == doctest::Approx(0.4));
  CHECK(f.animating());
  // Silent: it keeps animating (the fade) for 80 ms, then the timer stops.
  voices.setVoices({});
  for (int k = 0; k < 4; ++k) {
    t += 1.0 / 60.0 + 1e-4;
    gClock += 1.0 / 60.0;
    d.tree().update(t);
    d.step();
  }
  CHECK(f.sounding().empty());
  CHECK(f.animating());  // ≈ 67 ms into the fade
  for (int k = 0; k < 4; ++k) {
    t += 1.0 / 60.0 + 1e-4;
    gClock += 1.0 / 60.0;
    d.tree().update(t);
    d.step();
  }
  CHECK_FALSE(f.animating());
  CHECK_FALSE(canvas.animatingFaces());
  MetaFace::setClock(nullptr);
}

// ---- gestures through the project patch view -------------------------------------------------------------------

namespace {

struct WtUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  doc::DeviceId wave, pair;

  WtUi() {
    ctx.setDeviceLibrary(&devLibrary());
    REQUIRE(project_patch::buildMetaWavetableProject(ctx.store(), &pair).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setShown(true, false);
    d.tree().layoutNow();
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.name == "Wave") wave = t.devices.at(0)->id;
    });
    REQUIRE(wave.valid());
  }
  ~WtUi() { d.tree().setRoot(std::make_unique<Widget>()); }

  project_patch::ProjectPatchView& view() const {
    project_patch::ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  size_t history() const { return ctx.store().history().cursor(); }
  const doc::Device& dev() const {
    const doc::Device* dv = doc::findDevice(*ctx.doc(), wave).device;
    REQUIRE(dv != nullptr);
    return *dv;
  }
  double value(const char* param) const {
    return doc::metaParamValue(dev(), "", wtType(), static_cast<size_t>(wtType().paramIndex(param)));
  }
  double setting(const char* name) const {
    return doc::metaSettings(dev(), "", wtType())[static_cast<size_t>(wtType().settingIndex(name))];
  }
  meta::WavetableData data() const {
    const doc::MetaInstance* inst = dev().metaAt("");
    REQUIRE(inst != nullptr);
    REQUIRE(inst->data);
    auto r = meta::parseWavetableData(*inst->data);
    REQUIRE(r.ok());
    return std::move(*r);
  }
  const project_patch::Node& node() const { return view().patch().nodes[view().patch().nodeOf(wave)]; }
  void frame(double zoom) {
    const project_patch::Node& n = node();
    project_patch::ProjectCanvas& c = view().canvas();
    const double us = d.tree().scale();
    circuit::CircuitCanvas::View v;
    v.zoom = zoom;
    v.x = n.x + 102.0 - c.rect().w / (zoom * us) * 0.5;
    v.y = n.y + 143.0 - c.rect().h / (zoom * us) * 0.5;
    c.setView(v);
    for (int i = 0; i < 4; ++i) d.step();
  }
  // A face-local point (world units) in device px.
  Vec2 at(float x, float y) const {
    const project_patch::Node& n = node();
    return view().canvas().toDevice({n.x + x, n.y + y});
  }
};

float posY(float u) { return 172.0f - 94.0f * u; }

}  // namespace

TEST_CASE("wavetable face: a chain Wavetable is its face in the project patch view, bound to its state") {
  WtUi u;
  CHECK(u.node().face == &wtType());
  CHECK(u.node().w == 204.0f);
  REQUIRE(u.d.enableGpu().ok());
  project_patch::ProjectCanvas& c = u.view().canvas();
  const uint32_t sn = u.view().scene().sceneNode[u.view().patch().nodeOf(u.wave)];
  MetaFace* f = c.faceOn(sn);
  REQUIRE(f != nullptr);
  CHECK(f->target().editable());
  CHECK(f->target().value(meta::kWtPosition) == doctest::Approx(0.35));
  CHECK(f->target().data() == u.dev().metaAt("")->data);
  // The Pair instrument opened in place: the Phase accumulator and the Wavetable it drives, both faces, the
  // Wavetable's bound to the nested instance "wt1".
  u.view().setDeviceExpanded(u.pair, true);
  for (int i = 0; i < 4; ++i) u.d.step();
  REQUIRE(u.view().deviceExpanded(u.pair));
  {
    const doc::Device* pd = doc::findDevice(*u.ctx.doc(), u.pair).device;
    REQUIRE(pd != nullptr);
    CHECK(doc::isGroupDevice(*pd));  // GU.11: the Wavetable Synth module (a group: it opens in place)
  }
  {  // its oscillator is a Wavetable module (a group, closed: its panel) — opened too, its engine is a face
    const doc::DeviceId osc = test_blocks::member(*u.ctx.doc(), u.pair, "Wavetable");
    REQUIRE(osc.valid());
    u.view().setDeviceExpanded(osc, true);
    for (int i = 0; i < 4; ++i) u.d.step();
  }
  size_t wts = 0, accs = 0, nested = 0;
  for (size_t i = 0; i < c.faceCount(); ++i) {
    if (&c.faceAt(i).type() == &wtType()) {
      ++wts;
      if (c.faceAt(i).target().value(meta::kWtPosition) == doctest::Approx(0.7) && c.faceAt(i).target().editable()) ++nested;
    }
    if (c.faceAt(i).type().id == std::string_view("phase_acc")) ++accs;
  }
  CHECK(wts == 2u);
  CHECK(accs == 0u);  // GU.4: the Pair synth's phase is a phasor (the Phase accumulator is a group preset, not a call)
  CHECK(nested == 1u);
}

TEST_CASE("wavetable face: position, phase and knob drags at zoom 0.1 and 1.5 — one undo step each, no rebuild") {
  for (const double zoom : {0.1, 1.5}) {
    CAPTURE(zoom);
    WtUi u;
    u.frame(zoom);
    const double us = u.d.tree().scale();
    const auto span = [&](float extent) { return std::max(extent * zoom * us, 150.0 * us); };
    const uint64_t rebuilds = u.view().stats().rebuilds;
    const size_t subs = u.view().subLanes().size();
    // Position: up the track (between the markers), 40 px.
    size_t h0 = u.history();
    Vec2 a = u.at(178.0f, posY(0.2f));
    u.d.drag(a, {a.x, a.y - 40.0f}, 6);
    CHECK(u.history() == h0 + 1);
    CHECK(u.value("position") == doctest::Approx(0.35 + 40.0 / span(94.0f)).epsilon(1e-4));
    // Phase: right along its slider, 30 px.
    h0 = u.history();
    a = u.at(60.0f, 182.0f);
    u.d.drag(a, {a.x + 30.0f, a.y}, 6);
    CHECK(u.history() == h0 + 1);
    CHECK(u.value("phase") == doctest::Approx(30.0 / span(146.0f)).epsilon(1e-4));
    // Fold: up, 30 px; warp: down from 0.3, 20 px (bipolar); sync with Shift (a tenth).
    h0 = u.history();
    a = u.at(38.0f, 212.0f);
    u.d.drag(a, {a.x, a.y - 30.0f}, 6);
    CHECK(u.history() == h0 + 1);
    // (bug-wavetable: fold's knob is exponential — half the travel is fold 1/3: the knob moved 30 px of travel)
    CHECK(u.value("fold") ==
          doctest::Approx(meta::travelToValue(meta::wavetableType().params[meta::kWtFold], 30.0 / span(60.0f))).epsilon(1e-4));
    a = u.at(89.0f, 212.0f);
    u.d.drag(a, {a.x, a.y + 20.0f}, 6);
    CHECK(u.value("warp") == doctest::Approx(0.3 - 2.0 * 20.0 / span(60.0f)).epsilon(1e-4));
    a = u.at(140.0f, 212.0f);
    u.d.drag(a, {a.x, a.y - 30.0f}, 6, mod::kShift);
    CHECK(u.value("sync") == doctest::Approx(3.0 / span(60.0f)).epsilon(1e-4));
    // Param writes: nothing re-lowers. TL.2: a press on a control shows its automation sub-lane — one re-layout (the
    // lowering kept) per sub-lane it opened, nothing else.
    CHECK(u.view().stats().rebuilds - rebuilds == u.view().subLanes().size() - subs);
    // Double-click a knob: reset (one step).
    h0 = u.history();
    u.d.doubleClick(u.at(38.0f, 212.0f));
    CHECK(u.history() == h0 + 1);
    CHECK(u.value("fold") == 0.0);
    // Undo takes back the reset.
    REQUIRE(u.ctx.undo());
    CHECK(u.value("fold") > 0.0);
  }
}

TEST_CASE("wavetable face (WT.4): Print bakes only the frame the position reads — a sine at both ends, warp up, position "
          "at the far end: the far end holds the warped sine, the near end stays a sine; one undo step — real dispatch") {
  WtUi u;
  u.frame(1.5);
  // The user's table: a sine at both ends; the position at the far end (document edits), then warp up (a knob drag).
  meta::WavetableData sines;
  sines.keyframes.push_back({0.0f, basic(dsp::BasicCycle::Sine)});
  sines.keyframes.push_back({1.0f, basic(dsp::BasicCycle::Sine)});
  sines.gaps = {dsp::GapMode::Spectral};
  const meta::DataPtr sineData = meta::wavetableData(sines);
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
  };
  run(doc::ops::setMetaData(*u.ctx.doc(), u.wave, "", "wavetable", sineData));
  run(doc::ops::setMetaParamValue(*u.ctx.doc(), u.wave, "", "wavetable", "position", 1.0));
  for (int i = 0; i < 3; ++i) u.d.step();
  const Vec2 a = u.at(89.0f, 212.0f);
  u.d.drag(a, {a.x, a.y - 25.0f}, 6);
  const double warp = u.value("warp");
  REQUIRE(warp > 0.2);
  // Print: a click on the button (the top of the stack right of the knobs) — one undo step.
  const size_t h0 = u.history();
  u.d.click(u.at(180.0f, 202.5f));
  CHECK(u.history() == h0 + 1);
  CHECK(u.value("warp") == 0.0);
  CHECK(u.value("position") == 1.0);
  // Data: two keyframes; the near one bit for bit the sine, the far one the warped sine.
  const meta::WavetableData after = u.data();
  REQUIRE(after.keyframes.size() == 2u);
  CHECK(after.keyframes[0].cycle == sines.keyframes[0].cycle);
  CHECK(after.keyframes[1].cycle != sines.keyframes[1].cycle);
  CHECK(after.keyframes[1].position == 1.0f);
  // Rendered: the face's own preview (the sounding frames, what it draws with no engine) and the table the audio side
  // builds from the state.
  wt::Model shaped, printed, plain;
  wt::Bake bent;
  bent.warp = static_cast<float>(warp);
  REQUIRE(shaped.update(sineData, bent));
  REQUIRE(printed.update(u.dev().metaAt("")->data, {}));
  REQUIRE(plain.update(sineData, {}));
  const uint32_t last = printed.frames() - 1;
  REQUIRE(last == shaped.frames() - 1);
  auto worst = [](std::span<const float> x, std::span<const float> y) {
    double w = 0.0;
    for (size_t i = 0; i < x.size(); ++i) w = std::max(w, static_cast<double>(std::fabs(x[i] - y[i])));
    return w;
  };
  const std::vector<float> s0(printed.soundFrame(0).begin(), printed.soundFrame(0).end());
  const std::vector<float> sl(printed.soundFrame(last).begin(), printed.soundFrame(last).end());
  const std::vector<float> p0(plain.soundFrame(0).begin(), plain.soundFrame(0).end());
  const std::vector<float> pl(plain.soundFrame(last).begin(), plain.soundFrame(last).end());
  const std::vector<float> bl(shaped.soundFrame(last).begin(), shaped.soundFrame(last).end());
  MESSAGE("preview: near end vs sine " << worst(s0, p0) << ", far end vs warped " << worst(sl, bl) << ", far end vs sine "
                                       << worst(sl, pl));
  CHECK(worst(s0, p0) <= 1e-5);   // the near end: still the sine
  CHECK(worst(sl, bl) <= 1e-3);   // the far end: the warped sine (the preview bakes the shaping at display resolution)
  CHECK(worst(sl, pl) > 0.05);    // ... which is not a sine
  // The engine's table from the state (the type's own job): frame 0 is the sine table's, the last the shaped one's.
  auto tableOf = [&](const meta::DataPtr& data, double w) {
    std::vector<double> params(wtType().params.size());
    for (size_t i = 0; i < params.size(); ++i) params[i] = doc::metaParamValue(u.dev(), "", wtType(), i);
    params[meta::kWtWarp] = w;
    const std::vector<double> settings = doc::metaSettings(u.dev(), "", wtType());
    meta::TableSource src;
    src.data = data;
    src.dataHash = meta::dataHash(*data);
    src.params = params;
    src.settings = settings;
    meta::TableJob j;
    REQUIRE(wtType().frameTable(src, 0, j).ok());
    dsp::FrameTableBuilder b;
    auto t = b.build(j.spec);
    REQUIRE(t.ok());
    return std::move(t.value());
  };
  const dsp::FrameTable tNow = tableOf(u.dev().metaAt("")->data, 0.0), tShaped = tableOf(sineData, warp),
                        tSine = tableOf(sineData, 0.0);
  const uint32_t tl = tNow.frames() - 1;
  CHECK(worst(tNow.row(0, 0), tSine.row(0, 0)) <= 2e-6);
  CHECK(worst(tNow.row(tl, 0), tShaped.row(tl, 0)) <= 2e-5);
  // Undo: the warp and the sines back.
  REQUIRE(u.ctx.undo());
  CHECK(u.value("warp") == warp);
  CHECK(u.data().keyframes[1].cycle == sines.keyframes[1].cycle);
  // Nothing to print at the defaults: no step.
  u.d.doubleClick(u.at(89.0f, 212.0f));
  const size_t h1 = u.history();
  u.d.click(u.at(180.0f, 202.5f));
  CHECK(u.history() == h1);
}

TEST_CASE("wavetable face (WT.6): pd / drive / bias are a second knob row — drag / reset in one step each, Print "
          "includes them; no Shape button, no popup — real dispatch") {
  WtUi u;
  u.frame(1.5);
  project_patch::ProjectCanvas& c = u.view().canvas();
  constexpr float knobY = 256.0f;
  u.d.move(u.at(89.0f, knobY));
  for (int i = 0; i < 3; ++i) u.d.step();
  CHECK(std::string(c.info().title) == "Drive");
  CHECK(c.cursorAt(u.at(89.0f, knobY)) == Cursor::ResizeNS);
  // Drive: up 30 px — one step; pd: down 20 px (bipolar, from 0); bias: up with Shift.
  const size_t h0 = u.history();
  Vec2 a = u.at(89.0f, knobY);
  u.d.drag(a, {a.x, a.y - 30.0f}, 6);
  CHECK(u.history() == h0 + 1);
  CHECK(u.value("drive") > 0.0);
  a = u.at(38.0f, knobY);
  u.d.drag(a, {a.x, a.y + 20.0f}, 6);
  CHECK(u.value("pd") < 0.0);
  a = u.at(140.0f, knobY);
  u.d.drag(a, {a.x, a.y - 30.0f}, 6, mod::kShift);
  CHECK(u.value("bias") > 0.0);
  CHECK(u.history() == h0 + 3);
  // Double-click resets one (one step).
  u.d.doubleClick(u.at(140.0f, knobY));
  CHECK(u.history() == h0 + 4);
  CHECK(u.value("bias") == 0.0);
  // Print bakes pd and drive too and resets them.
  u.d.click(u.at(180.0f, 202.5f));
  CHECK(u.history() == h0 + 5);
  CHECK(u.value("pd") == 0.0);
  CHECK(u.value("drive") == 0.0);
  // Where the Shape button was (under the oversampling cell): nothing of the face's, and no popup anywhere.
  u.d.move(u.at(180.0f, 233.5f));
  CHECK(std::string(c.info().title) != "Shaping");
  u.d.click(u.at(180.0f, 233.5f));
  for (size_t i = 0; i < c.faceCount(); ++i) CHECK_FALSE(c.faceAt(i).popupRect().has_value());
  CHECK(u.history() == h0 + 5);
}

TEST_CASE("wavetable face (WT.6): markers — double-click deletes (never the last), a drag past a neighbour reorders; one "
          "undo step each — real dispatch") {
  WtUi u;
  REQUIRE(u.d.enableGpu().ok());  // (wavetableShown reads what the face last painted)
  u.frame(1.5);
  meta::WavetableData d0 = u.data();
  REQUIRE(d0.keyframes.size() == 3u);
  const std::vector<float> c0 = d0.keyframes[0].cycle, c1 = d0.keyframes[1].cycle, c2 = d0.keyframes[2].cycle;
  REQUIRE(c1 != c2);
  // The user's case (a – b – c: drag b past c → a – c – b): the middle marker dragged above the top one. The cycles
  // change places, the positions stay; one undo step.
  size_t h0 = u.history();
  Vec2 a = u.at(171.5f, posY(d0.keyframes[1].position));
  const Vec2 top = u.at(171.5f, posY(d0.keyframes[2].position) - 6.0f);
  u.d.down(a);
  for (int k = 1; k <= 8; ++k) u.d.move({a.x, a.y + (top.y - a.y) * static_cast<float>(k) / 8.0f});
  u.d.step();
  (void)u.d.render();
  {
    WavetableShown sh;
    project_patch::ProjectCanvas& c = u.view().canvas();
    const uint32_t sn = u.view().scene().sceneNode[u.view().patch().nodeOf(u.wave)];
    REQUIRE(c.faceOn(sn) != nullptr);
    REQUIRE(wavetableShown(*c.faceOn(sn), sh));
    CHECK(sh.reordering);  // the drop line shows while it is held there
  }
  CHECK(u.history() == h0);  // nothing yet: the reorder lands on release
  u.d.up(top);
  CHECK(u.history() == h0 + 1);
  meta::WavetableData d = u.data();
  REQUIRE(d.keyframes.size() == 3u);
  CHECK(d.keyframes[0].cycle == c0);
  CHECK(d.keyframes[1].cycle == c2);
  CHECK(d.keyframes[2].cycle == c1);
  for (size_t k = 0; k < 3; ++k) CHECK(d.keyframes[k].position == d0.keyframes[k].position);
  REQUIRE(u.ctx.undo());
  CHECK(u.data().keyframes[1].cycle == c1);
  // A drag that stays between the neighbours is a move (not a reorder), even when it was past them on the way.
  h0 = u.history();
  a = u.at(171.5f, posY(d0.keyframes[1].position));
  u.d.down(a);
  u.d.move(top);
  u.d.move({a.x, a.y - 10.0f});
  u.d.up({a.x, a.y - 10.0f});
  CHECK(u.history() <= h0 + 1);
  CHECK(u.data().keyframes[1].cycle == c1);
  if (u.history() == h0 + 1) REQUIRE(u.ctx.undo());
  // Double-click a marker: that keyframe goes (one step); the last one never does.
  h0 = u.history();
  u.d.doubleClick(u.at(171.5f, posY(d0.keyframes[1].position)));
  CHECK(u.history() == h0 + 1);
  d = u.data();
  REQUIRE(d.keyframes.size() == 2u);
  CHECK(d.keyframes[0].cycle == c0);
  CHECK(d.keyframes[1].cycle == c2);
  u.d.doubleClick(u.at(171.5f, posY(d.keyframes[1].position)));
  REQUIRE(u.data().keyframes.size() == 1u);
  h0 = u.history();
  u.d.doubleClick(u.at(171.5f, posY(u.data().keyframes[0].position)));
  CHECK(u.history() == h0);
  CHECK(u.data().keyframes.size() == 1u);
  CHECK(u.ctx.status().find("at least one keyframe") != std::string::npos);
}

TEST_CASE("wavetable face (WT.6): a vertical drag on the stacked display tilts it (view state), double-click resets; "
          "draw mode keeps its strokes — real dispatch") {
  WtUi u;
  REQUIRE(u.d.enableGpu().ok());  // (wavetableShown reads what the face last painted)
  u.frame(1.5);
  project_patch::ProjectCanvas& c = u.view().canvas();
  const uint32_t sn = u.view().scene().sceneNode[u.view().patch().nodeOf(u.wave)];
  auto shown = [&] {
    WavetableShown sh;
    u.d.step();
    (void)u.d.render();
    REQUIRE(c.faceOn(sn) != nullptr);
    REQUIRE(wavetableShown(*c.faceOn(sn), sh));
    return sh;
  };
  CHECK(shown().tilt == 0.0f);
  u.d.move(u.at(90.0f, 125.0f));
  u.d.step();
  CHECK(c.cursorAt(u.at(90.0f, 125.0f)) == Cursor::ResizeNS);
  const size_t h0 = u.history();
  Vec2 a = u.at(90.0f, 110.0f);
  u.d.drag(a, {a.x, a.y + 60.0f}, 6);
  const float t1 = shown().tilt;
  CHECK(t1 > 5.0f);
  CHECK(t1 < 45.0f);
  u.d.drag(a, {a.x, a.y + 1000.0f}, 6);
  CHECK(shown().tilt == 45.0f);  // at most +45 degrees
  u.d.drag(a, {a.x, a.y - 2000.0f}, 6);
  CHECK(shown().tilt == 0.0f);  // today's angle is the minimum
  u.d.drag(a, {a.x, a.y + 60.0f}, 6);
  CHECK(shown().tilt > 0.0f);
  u.d.doubleClick(u.at(90.0f, 125.0f));
  CHECK(shown().tilt == 0.0f);
  CHECK(u.history() == h0);  // view state: no undo step
  // The pencil chosen: a drag on the display draws (one step) and does not tilt.
  u.d.click(u.at(48.0f + 6.0f, 24.0f));
  const size_t h1 = u.history();
  a = u.at(60.0f, 110.0f);
  u.d.drag(a, {a.x + 40.0f, a.y + 40.0f}, 6);
  CHECK(u.history() == h1 + 1);
  CHECK(shown().tilt == 0.0f);
}

TEST_CASE("wavetable face: warp mode, keyframe select / move / snap / add / delete, gap mode — one step each") {
  WtUi u;
  u.frame(1.5);
  const double us = u.d.tree().scale();
  const double span = std::max(94.0 * 1.5 * us, 150.0 * us);
  // The warp mode switch: Mirror.
  size_t h0 = u.history();
  u.d.click(u.at(89.0f, 233.0f));
  CHECK(u.history() == h0 + 1);
  CHECK(u.setting("warpMode") == 1.0);
  // Drag the middle keyframe (0.5) down 20 px.
  h0 = u.history();
  Vec2 a = u.at(171.5f, posY(0.5f));
  u.d.drag(a, {a.x, a.y + 20.0f}, 5);
  CHECK(u.history() == h0 + 1);
  meta::WavetableData d = u.data();
  REQUIRE(d.keyframes.size() == 3u);
  CHECK(d.keyframes[1].position == doctest::Approx(0.5 - 20.0 / span).epsilon(1e-4));
  // Ctrl: on the dense frames (k / 63).
  a = u.at(171.5f, posY(d.keyframes[1].position));
  u.d.drag(a, {a.x, a.y - 13.0f}, 5, mod::kCtrl);
  d = u.data();
  const double k = d.keyframes[1].position * 63.0;
  CHECK(k == doctest::Approx(std::round(k)).epsilon(1e-4));
  // A marker's position never passes its neighbours (WT.6: dragged past one, the cycles change places instead — the
  // positions stay).
  a = u.at(171.5f, posY(d.keyframes[1].position));
  const float p1 = d.keyframes[1].position;
  u.d.drag(a, {a.x, a.y - 600.0f}, 8);
  CHECK(u.data().keyframes[1].position == doctest::Approx(p1));
  CHECK(u.data().keyframes[2].position == doctest::Approx(1.0));
  REQUIRE(u.ctx.undo());
  // Double-click the track at 0.75: a keyframe there, from the frame played there.
  h0 = u.history();
  u.d.doubleClick(u.at(178.0f, posY(0.75f)));
  CHECK(u.history() == h0 + 1);
  d = u.data();
  REQUIRE(d.keyframes.size() == 4u);
  CHECK(d.keyframes[2].position == doctest::Approx(0.75).epsilon(0.02));
  CHECK(d.gaps.size() == 3u);
  CHECK(d.keyframes[2].cycle != d.keyframes[1].cycle);
  // Delete removes the selected (the new) keyframe.
  h0 = u.history();
  CHECK(u.d.keyDown(key::kDelete));
  CHECK(u.history() == h0 + 1);
  CHECK(u.data().keyframes.size() == 3u);
  // The gap glyph between keyframes 0 and 1 toggles spectral → crossfade.
  d = u.data();
  h0 = u.history();
  u.d.click(u.at(192.0f, 0.5f * (posY(d.keyframes[0].position) + posY(d.keyframes[1].position))));
  CHECK(u.history() == h0 + 1);
  CHECK(u.data().gaps.at(0) == dsp::GapMode::Crossfade);
  // Delete down to one keyframe; the last is never removed.
  u.d.click(u.at(171.5f, posY(0.0f)));
  CHECK(u.d.keyDown(key::kDelete));
  u.d.click(u.at(171.5f, posY(u.data().keyframes[0].position)));
  CHECK(u.d.keyDown(key::kDelete));
  REQUIRE(u.data().keyframes.size() == 1u);
  h0 = u.history();
  u.d.click(u.at(171.5f, posY(u.data().keyframes[0].position)));
  CHECK(u.d.keyDown(key::kDelete));
  CHECK(u.history() == h0);
  CHECK(u.ctx.status().find("at least one keyframe") != std::string::npos);
  // TMM.8-fix: the switch sets Shape mode and back (one undo step each).
  h0 = u.history();
  u.d.click(u.at(14.0f + 14.0f + 1.5f + 7.0f, 24.0f));
  CHECK(u.history() == h0 + 1);
  CHECK(u.setting("mode") == 1.0);
  u.d.click(u.at(14.0f + 7.0f, 24.0f));
  CHECK(u.history() == h0 + 2);
  CHECK(u.setting("mode") == 0.0);
  // The oversampling cell cycles auto → x2 → … (one undo step per click).
  u.d.click(u.at(180.0f, 218.0f));
  CHECK(u.history() == h0 + 3);
  CHECK(u.setting("os") == 1.0);
  for (int i = 0; i < 4; ++i) u.d.click(u.at(180.0f, 218.0f));
  CHECK(u.setting("os") == 0.0);
}

// ---- WT.7: the table selector -----------------------------------------------------------------------------------------

namespace {

ui::Menu* topMenu(Shell& shell) { return dynamic_cast<ui::Menu*>(shell.overlay().top()); }
Vec2 centreOf(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }
int32_t itemNamed(const ui::Menu& m, std::string_view label) {
  for (size_t i = 0; i < m.items().size(); ++i)
    if (m.items()[i].label == label) return static_cast<int32_t>(i);
  FAIL("no menu item " << label);
  return -1;
}
meta::WavetableData factoryTable(std::string_view name) {
  return meta::wavetableFactoryData(meta::wavetableFactoryIndex(name));
}
// The table data equal (keyframes bit for bit, gaps, frames, flags, name).
bool sameTable(const meta::WavetableData& a, const meta::WavetableData& b) {
  return meta::dataEqual(meta::wavetableData(a), meta::wavetableData(b));
}
std::string fileText(const fs::path& p) {
  auto t = doc::readTextFile(p.string());
  return t ? *t : std::string();
}

}  // namespace

TEST_CASE("wavetable face (WT.7): the table selector — step, the menu, Save to User and back, overwrite asks, delete; "
          "knobs kept, one undo step per load — real dispatch") {
  WtUi u;
  const std::string root = views::test::tempDir("wt7_selector");
  u.ctx.library().setUserLibrary(root);
  u.frame(1.5);
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
  };
  run(doc::ops::setMetaParamValue(*u.ctx.doc(), u.wave, "", "wavetable", "fold", 0.3));
  run(doc::ops::setMetaParamValue(*u.ctx.doc(), u.wave, "", "wavetable", "position", 0.4));
  for (int i = 0; i < 3; ++i) u.d.step();
  REQUIRE(u.data().name.empty());  // the demo table: no name ("Init" in the bar)
  const Vec2 prev = u.at(108.5f, 24.0f), bar = u.at(139.0f, 24.0f), next = u.at(169.5f, 24.0f), save = u.at(184.75f, 24.0f);
  const double fold0 = u.value("fold"), pos0 = u.value("position");
  REQUIRE(fold0 > 0.0);
  REQUIRE(pos0 > 0.0);
  auto knobsKept = [&] {
    CHECK(u.value("fold") == fold0);
    CHECK(u.value("position") == pos0);
  };
  auto openMenu = [&]() -> ui::Menu* {
    u.d.click(bar);
    u.d.step();
    return topMenu(*u.shell);
  };
  auto openSub = [&](ui::Menu& m, std::string_view label) -> ui::Menu* {
    u.d.click(centreOf(m.itemRect(itemNamed(m, label))));
    u.d.step();
    return m.submenu();
  };

  // ▶ from a table no entry names: the first factory table, one step; the knobs stay.
  size_t h0 = u.history();
  u.d.click(next);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(sameTable(u.data(), factoryTable("Basic Shapes")));
  knobsKept();
  u.d.click(next);
  CHECK(u.data().name == "Pulse Width");
  u.d.click(prev);
  u.d.click(prev);  // wraps: the last table (no user tables yet)
  CHECK(u.data().name == meta::wavetableFactory().back().name);
  CHECK(u.history() == h0 + 4);
  REQUIRE(u.ctx.undo());
  CHECK(u.data().name == "Basic Shapes");

  // The menu: Init, the categories, User; Formant -> Vowels loads it (one step) and closes the menu.
  ui::Menu* m = openMenu();
  REQUIRE(m != nullptr);
  CHECK(m->items().at(0).label == "Init");
  for (const std::string_view c : meta::wavetableFactoryCategories()) CHECK(itemNamed(*m, c) >= 0);
  CHECK(itemNamed(*m, "User") >= 0);
  ui::Menu* sub = openSub(*m, "Formant");
  REQUIRE(sub != nullptr);
  REQUIRE(sub->items().at(0).label == "Vowels");
  h0 = u.history();
  u.d.click(centreOf(sub->itemRect(0)));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(u.shell->overlay().openCount() == 0);
  CHECK(sameTable(u.data(), factoryTable("Vowels")));
  knobsKept();
  // The User list is empty so far.
  m = openMenu();
  REQUIRE(m != nullptr);
  sub = openSub(*m, "User");
  REQUIRE(sub != nullptr);
  CHECK_FALSE(sub->items().at(0).enabled);
  u.d.press("Escape");
  u.d.press("Escape");
  u.d.step();
  CHECK(u.shell->overlay().openCount() == 0);

  // Save: the bar takes a name (the table's, selected: typing replaces it), Enter saves to User and names the table.
  u.d.click(save);
  u.d.step();
  CHECK(u.d.type("My Vowels"));
  h0 = u.history();
  u.d.keyDown(key::kReturn);
  u.d.step();
  const fs::path file = fs::path(root) / "Wavetables" / "My Vowels.pqwavetable";
  REQUIRE(fs::exists(file));
  CHECK(u.data().name == "My Vowels");
  CHECK(u.history() == h0 + 1);  // (the instance's table takes the saved name)
  meta::WavetableData saved = factoryTable("Vowels");
  saved.name = "My Vowels";
  {
    auto f = u.ctx.library().readWavetable(file.string());
    REQUIRE(f.ok());
    CHECK(f->name == "My Vowels");
    CHECK(meta::dataEqual(f->table, meta::wavetableData(saved)));
  }
  // Esc cancels a save: nothing written.
  u.d.click(save);
  CHECK(u.d.type("Never"));
  u.d.keyDown(key::kEscape);
  u.d.step();
  CHECK_FALSE(fs::exists(fs::path(root) / "Wavetables" / "Never.pqwavetable"));

  // ▶ from the user table (the last entry) wraps to the first factory table; the menu's User list loads it back exactly.
  u.d.click(next);
  CHECK(u.data().name == "Basic Shapes");
  m = openMenu();
  REQUIRE(m != nullptr);
  sub = openSub(*m, "User");
  REQUIRE(sub != nullptr);
  REQUIRE(sub->items().at(0).label == "My Vowels");
  h0 = u.history();
  u.d.click(centreOf(sub->itemRect(0)));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(sameTable(u.data(), saved));
  CHECK(meta::dataEqual(u.dev().metaAt("")->data, meta::wavetableData(saved)));
  knobsKept();

  // Overwrite asks: ◀ to Stairs, Save as "My Vowels" -> a question under the bar; Cancel leaves the file alone.
  u.d.click(prev);
  CHECK(u.data().name == meta::wavetableFactory().back().name);
  const std::string vowelsText = fileText(file);
  auto saveAs = [&](std::string_view name) {
    u.d.click(save);
    u.d.step();
    CHECK(u.d.type(name));
    u.d.keyDown(key::kReturn);
    u.d.step();
  };
  h0 = u.history();
  saveAs("My Vowels");
  m = topMenu(*u.shell);
  REQUIRE(m != nullptr);
  CHECK(itemNamed(*m, "Replace It") >= 0);
  CHECK(fileText(file) == vowelsText);
  u.d.click(centreOf(m->itemRect(itemNamed(*m, "Cancel"))));
  u.d.step();
  CHECK(fileText(file) == vowelsText);
  CHECK(u.history() == h0);
  CHECK(u.data().name == meta::wavetableFactory().back().name);
  // ... Replace It writes the current table over it.
  saveAs("My Vowels");
  m = topMenu(*u.shell);
  REQUIRE(m != nullptr);
  u.d.click(centreOf(m->itemRect(itemNamed(*m, "Replace It"))));
  u.d.step();
  {
    auto f = u.ctx.library().readWavetable(file.string());
    REQUIRE(f.ok());
    meta::WavetableData stairs = factoryTable(meta::wavetableFactory().back().name);
    stairs.name = "My Vowels";
    CHECK(meta::dataEqual(f->table, meta::wavetableData(stairs)));
  }
  CHECK(u.data().name == "My Vowels");

  // Delete: right-click the user table in the menu, then its Delete item — the file goes, the menus close.
  m = openMenu();
  REQUIRE(m != nullptr);
  sub = openSub(*m, "User");
  REQUIRE(sub != nullptr);
  REQUIRE(sub->items().at(0).label == "My Vowels");
  h0 = u.history();
  u.d.click(centreOf(sub->itemRect(0)), mod::kNone, PointerButton::Right);
  u.d.step();
  ui::Menu* ctx = sub->submenu();
  REQUIRE(ctx != nullptr);
  REQUIRE(ctx->items().at(0).label.starts_with("Delete"));
  u.d.click(centreOf(ctx->itemRect(0)));
  u.d.step();
  CHECK_FALSE(fs::exists(file));
  CHECK(u.shell->overlay().openCount() == 0);
  CHECK(u.history() == h0);

  // Init: the default table (one sine keyframe, no name), one step.
  m = openMenu();
  REQUIRE(m != nullptr);
  h0 = u.history();
  u.d.click(centreOf(m->itemRect(0)));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(meta::dataEqual(u.dev().metaAt("")->data, meta::wavetableDefaultData()));
  knobsKept();

  // Without a User Library Save says why and writes nothing.
  u.ctx.library().setUserLibrary("");
  u.d.click(save);
  u.d.step();
  CHECK(u.ctx.status().find("No User Library") != std::string::npos);
  CHECK_FALSE(u.d.type("x"));
}

TEST_CASE("wavetable face (WT.7): golden — the selector bar with a factory table's name, zoom 3, 1x and 2x") {
  for (const float scale : {1.0f, 2.0f}) {
    WtRig rig(310, 56, scale, false);
    rig.bound->d = meta::wavetableData(factoryTable("Formant Sweep"));
    const circuit::SceneNode& n = rig.canvas->scene()->nodes[rig.canvas->faceNode(0)];
    circuit::CircuitCanvas::View v;
    v.zoom = 3.0;
    v.x = n.x + 92.0;
    v.y = n.y + 11.0;
    rig.canvas->setView(v);
    rig.settle();
    checkImage("meta-wavetable-selector-" + zoomName(scale) + "x", rig.draw(rig.res));
  }
}

TEST_CASE("wavetable face (WT.7): golden — the open table menu (Formant's tables showing, Vowels checked), 1x") {
  WtUi u;
  u.ctx.library().setUserLibrary(views::test::tempDir("wt7_menu_golden"));
  u.frame(1.5);
  REQUIRE(u.d.enableGpu().ok());
  const meta::DataPtr vowels = meta::wavetableData(factoryTable("Vowels"));
  REQUIRE(u.ctx.store().dispatch(doc::ops::setMetaData(*u.ctx.doc(), u.wave, "", "wavetable", vowels)->command).ok());
  u.d.step();
  u.d.click(u.at(139.0f, 24.0f));
  u.d.step();
  ui::Menu* m = topMenu(*u.shell);
  REQUIRE(m != nullptr);
  u.d.click(centreOf(m->itemRect(itemNamed(*m, "Formant"))));
  u.d.advance(0.3);
  ui::Menu* sub = m->submenu();
  REQUIRE(sub != nullptr);
  CHECK(sub->items().at(itemNamed(*sub, "Vowels")).checked);
  auto img = u.d.render();
  REQUIRE(img.ok());
  // The bar, the menu under it and the submenu beside it.
  const Vec2 barAt = u.at(104.0f, 14.0f);
  const IRect mr = m->rect(), sr = sub->rect();
  const int32_t x0 = std::max(0, std::min(static_cast<int32_t>(barAt.x), mr.x) - 8);
  const int32_t y0 = std::max(0, static_cast<int32_t>(barAt.y) - 8);
  const int32_t x1 = std::min(static_cast<int32_t>(img->width), std::max(mr.x + mr.w, sr.x + sr.w) + 8);
  const int32_t y1 = std::min(static_cast<int32_t>(img->height), std::max(mr.y + mr.h, sr.y + sr.h) + 8);
  REQUIRE(x1 > x0);
  REQUIRE(y1 > y0);
  Image crop;
  crop.width = static_cast<uint32_t>(x1 - x0);
  crop.height = static_cast<uint32_t>(y1 - y0);
  crop.rgba.resize(static_cast<size_t>(crop.width) * crop.height * 4);
  for (uint32_t y = 0; y < crop.height; ++y)
    std::copy_n(img->pixel(static_cast<uint32_t>(x0), static_cast<uint32_t>(y0) + y), crop.width * 4, crop.pixel(0, y));
  checkImage("meta-wavetable-table-menu-1x", crop);
  u.d.press("Escape");
  u.d.press("Escape");
}

TEST_CASE("wavetable face (BR.wt): with no voice the dot sits where the DSP reads x unwired, in both modes") {
  // Phase mode reads frac(phase); Shape mode reads u = shapeTablePosition(phase) (the slider is a bias on x, and x
  // spans the display as −1 … 1). The dot used to sit at u = phase in Shape mode: half the slider's travel off.
  WtUi u;
  REQUIRE(u.d.enableGpu().ok());
  u.frame(1.5);
  project_patch::ProjectCanvas& c = u.view().canvas();
  MetaFace* f = c.faceOn(u.view().scene().sceneNode[u.view().patch().nodeOf(u.wave)]);
  REQUIRE(f != nullptr);
  auto idleAt = [&](double phase) {
    f->target().begin("Phase");
    f->target().set(meta::kWtPhase, phase);
    f->target().end();
    c.markDirty();
    for (int i = 0; i < 3; ++i) u.d.step();
    WavetableShown sh;
    REQUIRE(wavetableShown(*f, sh));
    return sh.idleAxis;
  };
  for (const double ph : {0.0, 0.25, 0.7526}) {
    CAPTURE(ph);
    CHECK(idleAt(ph) == doctest::Approx(ph));
  }
  f->target().setSetting(meta::kWtMode, 1.0);
  REQUIRE(u.setting("mode") == 1.0);
  for (const double ph : {0.0, 0.25, 0.7526}) {
    CAPTURE(ph);
    CHECK(idleAt(ph) == doctest::Approx(dsp::shapeTablePosition(static_cast<float>(ph))));
    CHECK(u.value("phase") == doctest::Approx(ph));  // the value the expansion adds to x
  }
}

TEST_CASE("wavetable face: Esc during a knob drag undoes it; the stacked frames are drawn directly while it runs") {
  WtUi u;
  REQUIRE(u.d.enableGpu().ok());
  u.frame(1.0);
  const Vec2 a = u.at(38.0f, 212.0f);
  u.d.down(a);
  u.d.move({a.x, a.y - 20.0f});
  u.d.move({a.x, a.y - 40.0f});
  CHECK(u.value("fold") > 0.0);
  u.view().canvas().markDirty();
  REQUIRE(u.d.step());
  CHECK(u.view().canvas().stats().faceLayersDirect >= 1u);  // the stack re-bakes each step: no tile per step
  const size_t h0 = u.history();
  (void)u.d.keyDown(key::kEscape);
  (void)u.d.up({a.x, a.y - 40.0f});
  CHECK(u.value("fold") == 0.0);
  CHECK(u.history() == h0);
}

TEST_CASE("wavetable face: the info view names the hovered control; cursors follow it") {
  WtUi u;
  u.frame(1.5);
  project_patch::ProjectCanvas& c = u.view().canvas();
  u.d.move(u.at(178.0f, posY(0.2f)));
  CHECK(std::string(c.info().title) == "Position");
  u.d.move(u.at(171.5f, posY(0.5f)));
  CHECK(std::string(c.info().title) == "Keyframe 2");
  CHECK(c.cursorAt(u.at(171.5f, posY(0.5f))) == Cursor::ResizeNS);
  u.d.move(u.at(60.0f, 182.0f));
  CHECK(std::string(c.info().title) == "Phase");
  CHECK(c.cursorAt(u.at(60.0f, 182.0f)) == Cursor::ResizeEW);
  u.d.move(u.at(89.0f, 212.0f));
  CHECK(std::string(c.info().title) == "Warp");
  u.d.move(u.at(89.0f + 14.5f, 233.0f));
  CHECK(std::string(c.info().title) == "Warp mode: Pulse width");
  CHECK(c.cursorAt(u.at(89.0f + 14.5f, 233.0f)) == Cursor::Pointer);
}

TEST_CASE("render: project-meta-wavetable matches the golden image") {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize("project-meta-wavetable", w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene("project-meta-wavetable", {}, w, h, {}, o, &devLibrary());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  checkImage("project-meta-wavetable", *img);
}

// AQ.6: the live layer leaves out the parts that do not meet the clip (a panel paints the face once per section, a voice
// frame only the display). Whatever a clip shows must still be drawn: under random clips, in every state, the triangles
// that reach the clip are those of the unclipped paint, in the same order.
namespace {
double aq6Clock() { return 100.0; }
struct Corner {
  float x, y;
  Rgba col;
  bool operator==(const Corner&) const = default;
};
std::vector<Corner> trianglesIn(const DrawList& dl, const ClipRect& k) {
  std::vector<Corner> out;
  const auto v = dl.vertices();
  const auto x = dl.indices();
  for (size_t i = 0; i + 2 < x.size(); i += 3) {
    const Vec2 a = v[x[i]].pos, b = v[x[i + 1]].pos, c = v[x[i + 2]].pos;
    const float x0 = std::min({a.x, b.x, c.x}), x1 = std::max({a.x, b.x, c.x});
    const float y0 = std::min({a.y, b.y, c.y}), y1 = std::max({a.y, b.y, c.y});
    if (x1 <= static_cast<float>(k.x0) || x0 >= static_cast<float>(k.x1) || y1 <= static_cast<float>(k.y0) || y0 >= static_cast<float>(k.y1)) continue;
    for (size_t j = 0; j < 3; ++j) out.push_back({v[x[i + j]].pos.x, v[x[i + j]].pos.y, v[x[i + j]].col});
  }
  return out;
}
}  // namespace

TEST_CASE("wavetable face (AQ.6): a paint under a clip draws all that the whole paint shows there") {
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  MetaFace::setClock(&aq6Clock);
  std::unique_ptr<MetaFace> face = makeFace(wtType());
  REQUIRE(face != nullptr);
  SyntheticVoices voices;
  voices.setVoices(eightVoices(true));
  auto own = std::make_unique<WtTarget>();
  WtTarget* target = own.get();
  face->bind(std::move(own), &voices);
  voices.advance(1.0 / 60.0);
  (void)face->pollVoices();
  FaceJack jacks[3];
  jacks[0] = {{0.0f, 24.0f}, true, true, true, "x"};
  jacks[1] = {{0.0f, 140.0f}, true, true, true, "pos"};
  jacks[2] = {{204.0f, 125.0f}, false, true, true, "out"};
  FaceEnv env;
  env.theme = &*theme;
  uint64_t seed = 20261222;
  auto rnd = [&](float lo, float hi) {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return lo + (hi - lo) * static_cast<float>(seed >> 40) / 16777216.0f;
  };
  // The sections a panel shows (pq/views/src/panel/engine_elements.cpp) and a voice frame's damage.
  const Rect sections[] = {{8, 13, 196, 34}, {10, 34, 194, 76}, {8, 76, 200, 176}, {20, 225, 156, 241}, {158, 194, 202, 227}, {6, 76, 172, 182}};
  DrawList whole, part;
  size_t least = SIZE_MAX, most = 0;
  uint32_t states = 0;
  for (const float scale : {1.0f, 1.37f, 2.0f}) {
    const FaceTransform t{{40.0f, 30.0f}, scale};
    auto press = [&](Vec2 at) {
      FacePointer e;
      e.local = at;
      e.device = t.map(at);
      e.pxPerUnit = scale;
      e.kind = FacePointer::Kind::Down;
      (void)face->onPointer(e);
      e.kind = FacePointer::Kind::Up;
      (void)face->onPointer(e);
    };
    for (uint32_t state = 0; state < 40; ++state) {
      env.uiScale = scale;
      env.jacks = state % 3 == 0 ? std::span<const FaceJack>{} : std::span<const FaceJack>(jacks);
      env.selected = state % 7 == 0;
      env.hovered = state % 2 == 0;
      for (double& v : target->v) v = rnd(0.0f, 1.0f);
      target->s[0] = state % 5 == 0 ? 1.0 : 0.0;
      if (state % 4 == 1) press({50.0f + 13.0f * static_cast<float>(state / 4 % 4), 24.0f});  // a draw tool on or off
      const Vec2 over{rnd(2.0f, 202.0f), rnd(2.0f, 284.0f)};
      (void)face->setHoveredPart(face->hitTest(over, scale));
      whole.reset(600, 700);
      {
        ui::FacePainter p(whole, t);
        face->paintLive(p, env);
      }
      for (uint32_t c = 0; c < 26; ++c) {
        Rect r = c < std::size(sections) ? sections[c] : Rect{};
        if (c >= std::size(sections)) {
          r.x0 = rnd(-5.0f, 200.0f), r.y0 = rnd(-5.0f, 280.0f);
          r.x1 = r.x0 + rnd(1.0f, 120.0f), r.y1 = r.y0 + rnd(1.0f, 120.0f);
        }
        const Vec2 a = t.map({r.x0, r.y0}), z = t.map({r.x1, r.y1});
        part.reset(600, 700);
        part.pushClip({a.x, a.y, z.x, z.y});
        const ClipRect k = part.clip();
        {
          ui::FacePainter p(part, t);
          face->paintLive(p, env);
        }
        CAPTURE(scale);
        CAPTURE(state);
        CAPTURE(c);
        const std::vector<Corner> want = trianglesIn(whole, k), got = trianglesIn(part, k);
        REQUIRE(got.size() == want.size());
        CHECK(got == want);
        least = std::min(least, static_cast<size_t>(part.vertices().size()));
        most = std::max(most, static_cast<size_t>(part.vertices().size()));
        part.popClip();
      }
      ++states;
    }
  }
  MESSAGE(states << " states x 26 clips; vertices under a clip: " << least << " ... " << most);
  CHECK(least == 0u);  // a clip beside every part draws nothing
  MetaFace::setClock(nullptr);
}

TEST_CASE("wavetable face: the live layer's paint cost (2x, 64 frames, 8 voices) and 16 animating faces" *
          doctest::test_suite("perf")) {  // wall-clock bounds: load-sensitive
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  std::unique_ptr<MetaFace> face = makeFace(wtType());
  REQUIRE(face != nullptr);
  SyntheticVoices voices;
  voices.setVoices(eightVoices(true));
  face->bind(std::make_unique<WtTarget>(), &voices);
  FaceJack jacks[3];
  jacks[0] = {{0.0f, 24.0f}, true, true, true, "x"};
  jacks[1] = {{0.0f, 140.0f}, true, true, true, "pos"};
  jacks[2] = {{204.0f, 125.0f}, false, true, true, "out"};
  FaceEnv env;
  env.theme = &*theme;
  env.uiScale = 2.0f;
  env.jacks = jacks;
  DrawList dl;
  auto paintOnce = [&](uint32_t faces) {
    dl.reset(2560, 1440);
    for (uint32_t k = 0; k < faces; ++k) {
      ui::FacePainter p(dl, {{static_cast<float>(20 + 420 * (k % 6)), static_cast<float>(20 + 500 * (k / 6))}, 2.0f});
      face->paintLive(p, env);
    }
  };
  for (int i = 0; i < 20; ++i) {
    voices.advance(1.0 / 60.0);
    (void)face->pollVoices();
    paintOnce(1);
  }
  // SW.P4: the UI thread's own CPU time (pq::test::threadCpuUs: time preempted by other work on a shared machine is not
  // counted) and the vertices the 16 faces emit (deterministic: the work itself).
  std::vector<double> one, sixteen, wall;
  size_t vertices = 0;
  for (int i = 0; i < 200; ++i) {
    voices.advance(1.0 / 60.0);
    (void)face->pollVoices();
    double c0 = pq::test::threadCpuUs();
    paintOnce(1);
    one.push_back((pq::test::threadCpuUs() - c0) / 1000.0);
    const auto t0 = std::chrono::steady_clock::now();
    c0 = pq::test::threadCpuUs();
    paintOnce(16);
    sixteen.push_back((pq::test::threadCpuUs() - c0) / 1000.0);
    wall.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    vertices = std::max(vertices, dl.vertices().size());
  }
  std::sort(one.begin(), one.end());
  std::sort(sixteen.begin(), sixteen.end());
  std::sort(wall.begin(), wall.end());
  MESSAGE("live layer, 1 face (2x, 64 frames, 8 voices): median " << one[100] << " ms CPU; 16 faces: median " << sixteen[100]
                                                                   << " ms CPU (wall " << wall[100] << " ms), " << vertices << " vertices");
  CHECK(face->sounding().size() == 8u);
  // The work, load-independent (SW.P4): each face emits 8 voices x 96 glow sprites, 7 voices' own frames as faint
  // ribbons (the pos input spread; simplified to 0.2 device px), the sounding curve and its fill, knobs and sliders:
  // ~13.1k vertices (24.9k before the faint frames were simplified).
  CHECK(vertices < 16u * 13500u);
#if PQ_OPTIMIZED
  CHECK(one[100] < 0.3);
  // SW.P4: the vertex count above is the guard; the time a generous ceiling over it. 16 faces: 1.31 … 1.38 ms of CPU
  // pinned to a quiet core, 1.8 … 1.9 ms beside another worker's build (a hyperthread sibling's load slows the thread
  // itself: its own CPU time grows too). TMM.7's 1.5 ms predates bug-wavetable-look / WF.2 (every curve traced at the
  // drawn scale as a joined AA ribbon, by design).
  CHECK(sixteen[100] < 2.5);
#endif
}
