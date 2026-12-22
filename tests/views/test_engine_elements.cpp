// GU.7 (docs/plans/GU.md "Phases" 7): the native engines' faces as rich elements (pq/views/src/panel/engine_elements.cpp)
// and the modules built from them (pq/document/modules.h engineModuleBlocks).
//   goldens   module-wavetable-panel and module-envelope-panel (2x: the closed modules, the old faces rebuilt from the
//             rich elements plus generic knobs / sliders), module-scope-panel, module-spectrum-panel,
//             module-spectrogram-panel (1x, no signal: their grids), panel-rich-elements (each rich kind ALONE on one
//             panel — harmonic editor, draw tools, warp mode, table display, envelope editor, meter, scope, spectrum,
//             spectrogram — bound to the modules' engines, the analysers scaled into smaller rects)
//   gestures  through real dispatch on the closed modules in the shell's project patch view: a drag across the
//             Wavetable's harmonic bars repaints the edited keyframe's harmonics (the engine's data: one undo step, no
//             recompile); a drag of the Envelope's decay breakpoint down lowers its sustain (one undo step, no recompile)
//   taps      placing a scope on a block's output is one structural edit (the lowering taps it); moving it is not
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/meta.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/meta/envelope.h"
#include "pq/meta/wavetable.h"
#include "pq/meta/registry.h"
#include "pq/ui/damage.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/ui/tile_atlas.h"
#include "pq/views/device_chain/wiring.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/fake_transport.h"
#include "pq/views/meta/face_targets.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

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

constexpr doc::ModuleKind kKinds[] = {doc::ModuleKind::Wavetable, doc::ModuleKind::Envelope, doc::ModuleKind::Oscilloscope,
                                      doc::ModuleKind::Spectrum, doc::ModuleKind::Spectrogram, doc::ModuleKind::LevelMeter,
                                      doc::ModuleKind::LufsMeter, doc::ModuleKind::LoudnessHistory, doc::ModuleKind::StereoField,
                                      doc::ModuleKind::StereoImage, doc::ModuleKind::PhaseScope, doc::ModuleKind::BandLevels,
                                      doc::ModuleKind::Waveform};

// A MIDI track holding one module of each engine kind (pasted as the node menu does).
struct EngineDoc {
  doc::TrackId track;
  std::vector<doc::EngineRoles> m;  // in kKinds order
  const doc::EngineRoles& of(doc::ModuleKind k) const {
    for (size_t i = 0; i < std::size(kKinds); ++i)
      if (kKinds[i] == k) return m[i];
    FAIL("no module");
    return m[0];
  }
};
EngineDoc buildEngines(doc::DocumentStore& st) {
  EngineDoc d;
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  d.track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Engines")).tracks.at(0);
  for (const doc::ModuleKind k : kKinds) {
    doc::IdSource local;
    doc::EngineRoles l;
    const doc::ops::Edit e = run(doc::ops::pasteBlocks(*st.current(), st.ids(), d.track, doc::engineModuleBlocks(local, k, {}, &l)));
    d.m.push_back({e.devices.at(l.group.value - 1), e.devices.at(l.engine.value - 1)});
  }
  return d;
}

// A panel in a plain tree at `scale` (as Standalone shows one): the module's own (source: the document) or a fixed one.
Image panelImage(ViewContext& ctx, doc::DeviceId group, doc::PanelPtr fixed, float scale) {
  const doc::PanelPtr p = fixed ? fixed : doc::findDevice(*ctx.doc(), group).device->panel;
  REQUIRE(p != nullptr);
  TestDriver d(static_cast<uint32_t>(p->width * scale), static_cast<uint32_t>(p->height * scale), scale);
  panel::PanelHost* host = nullptr;
  panel::GroupPanelFace::Source src = fixed ? panel::GroupPanelFace::Source([fixed] { return fixed; }) : panel::docPanelSource(ctx, group, false);
  auto face = std::make_unique<panel::GroupPanelFace>(std::move(src),
                                                      panel::makeDocPanelTarget(ctx, group, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(face));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.1);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  Image out = std::move(*img);
  d.tree().setRoot(std::make_unique<Widget>());
  return out;
}

doc::PanelElement el(uint32_t id, const char* kind, float x, float y, float w, float h, doc::Binding b) {
  doc::PanelElement e;
  e.id = id;
  e.kind = kind;
  e.x = x, e.y = y, e.w = w, e.h = h;
  e.bindings = {std::move(b)};
  return e;
}

// The modules in the shell's project patch view (they spawn closed), the view at zoom 1 on one.
struct EngineUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  EngineDoc m;
  int structural = 0;
  ViewContext::Subscription sub;

  explicit EngineUi(doc::ModuleKind on, ViewContext::FaceVoices voices = {}) {
    ctx.setDeviceLibrary(&devLib());
    if (voices) ctx.setFaceVoices(std::move(voices));
    m = buildEngines(ctx.store());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    frame(m.of(on).group);
    d.tree().setFocus(&view().canvas());
    sub = ctx.subscribe([this](const doc::StoreEvent& e) { structural += e.before != e.after && e.changes.structural() ? 1 : 0; });
  }
  ~EngineUi() {
    sub.reset();
    d.tree().setRoot(std::make_unique<Widget>());
  }
  void frame(doc::DeviceId g) {
    const Node& n = node(g);
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = n.x - 40.0;
    v.y = n.y - 40.0;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const Node& node(doc::DeviceId id) const {
    const uint32_t n = view().patch().nodeOf(id);
    REQUIRE(n != kNone);
    return view().patch().nodes[n];
  }
  Vec2 at(doc::DeviceId g, Vec2 local) const {
    const Node& n = node(g);
    return view().canvas().toDevice({n.x + local.x * n.scale, n.y + local.y * n.scale});
  }
  size_t history() const { return ctx.store().history().cursor(); }
  const doc::Device& dev(doc::DeviceId id) const { return *doc::findDevice(*ctx.doc(), id).device; }
};

meta::DataPtr dataOf(const doc::Device& d) {
  const doc::MetaInstance* m = d.metaAt("");
  return m != nullptr ? m->data : nullptr;
}

}  // namespace

TEST_CASE("render: the engine modules' closed panels — the old faces from rich elements (wavetable, envelope 2x; analysers)") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const EngineDoc m = buildEngines(ctx.store());
  checkImage("module-wavetable-panel", panelImage(ctx, m.of(doc::ModuleKind::Wavetable).group, nullptr, 2.0f));
  checkImage("module-envelope-panel", panelImage(ctx, m.of(doc::ModuleKind::Envelope).group, nullptr, 2.0f));
  checkImage("module-scope-panel", panelImage(ctx, m.of(doc::ModuleKind::Oscilloscope).group, nullptr, 1.0f));
  checkImage("module-spectrum-panel", panelImage(ctx, m.of(doc::ModuleKind::Spectrum).group, nullptr, 1.0f));
  checkImage("module-spectrogram-panel", panelImage(ctx, m.of(doc::ModuleKind::Spectrogram).group, nullptr, 1.0f));
  // VZ.4: no tap here (nothing measured yet): the faces' empty states.
  checkImage("module-levelmeter-panel", panelImage(ctx, m.of(doc::ModuleKind::LevelMeter).group, nullptr, 1.0f));
  checkImage("module-lufsmeter-panel", panelImage(ctx, m.of(doc::ModuleKind::LufsMeter).group, nullptr, 1.0f));
  checkImage("module-loudnesshistory-panel", panelImage(ctx, m.of(doc::ModuleKind::LoudnessHistory).group, nullptr, 1.0f));
  // VZ.5: the same (empty states).
  checkImage("module-stereofield-panel", panelImage(ctx, m.of(doc::ModuleKind::StereoField).group, nullptr, 1.0f));
  checkImage("module-stereoimage-panel", panelImage(ctx, m.of(doc::ModuleKind::StereoImage).group, nullptr, 1.0f));
  checkImage("module-phasescope-panel", panelImage(ctx, m.of(doc::ModuleKind::PhaseScope).group, nullptr, 1.0f));
  checkImage("module-bandlevels-panel", panelImage(ctx, m.of(doc::ModuleKind::BandLevels).group, nullptr, 1.0f));  // VZ.6
  checkImage("module-waveform-panel", panelImage(ctx, m.of(doc::ModuleKind::Waveform).group, nullptr, 1.0f));
}

TEST_CASE("render: panel-rich-elements — every rich element alone on a panel, bound to an engine") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const EngineDoc m = buildEngines(ctx.store());
  const doc::DeviceId wt = m.of(doc::ModuleKind::Wavetable).engine, env = m.of(doc::ModuleKind::Envelope).engine;
  auto p = std::make_shared<doc::Panel>();
  p->width = 640.0f;
  p->height = 360.0f;
  p->elements = {
      el(1, "harmonics", 8, 8, 184, 42, doc::dataBinding(wt)),
      el(2, "drawtools", 8, 60, 188, 21, doc::dataBinding(wt)),
      el(3, "warpmode", 8, 90, 136, 16, doc::dataBinding(wt)),
      el(10, "wtbuttons", 440, 12, 44, 33, doc::dataBinding(wt)),  // WT.4 (WT.6: Print and os)
      el(4, "wavetable", 8, 116, 192, 100, doc::dataBinding(wt)),
      el(5, "envelope", 212, 8, 178, 116, doc::dataBinding(env)),
      el(6, "meter", 400, 12, 24, 108, doc::signalBinding(wt, "out")),
      el(7, "scope", 212, 136, 195, 120, doc::dataBinding(m.of(doc::ModuleKind::Oscilloscope).engine)),
      el(8, "spectrum", 8, 230, 192, 120, doc::dataBinding(m.of(doc::ModuleKind::Spectrum).engine)),
      el(9, "spectrogram", 420, 136, 212, 120, doc::dataBinding(m.of(doc::ModuleKind::Spectrogram).engine)),
  };
  // Each kind is registered (none is drawn as the unknown-kind placeholder).
  for (const doc::PanelElement& e : p->elements) CHECK(panel::elementSchema(e.kind) != nullptr);
  checkImage("panel-rich-elements", panelImage(ctx, m.of(doc::ModuleKind::Wavetable).group, p, 1.0f));
}

TEST_CASE("engine elements: a drag across the Wavetable's harmonic bars edits the keyframe — one undo step, no recompile "
          "— real dispatch") {
  EngineUi u(doc::ModuleKind::Wavetable);
  const doc::EngineRoles& r = u.m.of(doc::ModuleKind::Wavetable);
  CHECK_FALSE(u.view().groupOpen(r.group));  // spawned closed: drawn as its panel
  CHECK(u.node(r.group).groupPanel);
  const meta::DataPtr before = dataOf(u.dev(r.engine));
  const size_t h0 = u.history();
  // The amplitude row (panel 36 … 58): from the 3rd bar to the 15th, near the top (loud).
  u.d.drag(u.at(r.group, {35.0f, 39.0f}), u.at(r.group, {110.0f, 39.0f}), 10);
  u.d.step();
  const meta::DataPtr after = dataOf(u.dev(r.engine));
  REQUIRE(after != nullptr);
  CHECK(after != before);
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural == 0);
  REQUIRE(u.ctx.undo());
  CHECK(dataOf(u.dev(r.engine)) == before);
  // The fold knob (a generic knob bound to the engine's control) dragged up: one step, a runtime param.
  const size_t h1 = u.history();
  const Vec2 k = u.at(r.group, {38.0f, 212.0f});
  u.d.drag(k, {k.x, k.y - 40.0f}, 6);
  u.d.step();
  const doc::DeviceValue* fold = u.dev(r.engine).param("fold");
  REQUIRE(fold != nullptr);
  CHECK(fold->value > 0.05);
  CHECK(u.history() == h1 + 1);
  CHECK(u.structural == 0);
}

TEST_CASE("engine elements: the Envelope's decay breakpoint dragged down lowers its sustain — one undo step, no recompile "
          "— real dispatch") {
  EngineUi u(doc::ModuleKind::Envelope);
  const doc::EngineRoles& r = u.m.of(doc::ModuleKind::Envelope);
  CHECK_FALSE(u.view().groupOpen(r.group));
  // The decay's end (envelope_face.cpp layout): x = 20 + 44·fit·(t_attack + t_decay), y at the sustain level.
  const meta::Type& t = meta::envelopeType();
  auto travel = [&](uint32_t i) { return static_cast<float>(meta::valueToTravel(t.params[i], t.params[i].def)); };
  const float ta = travel(meta::kEnvAttack), td = travel(meta::kEnvDecay), tr = travel(meta::kEnvRelease);
  const float fit = std::clamp(136.0f / (44.0f * (ta + td + tr)), 1.0f, 4.0f);
  const Vec2 decayEnd{20.0f + 44.0f * fit * (ta + td), 104.0f + (26.0f - 104.0f) * 0.6f};
  const double sus0 = meta::valueToTravel(t.params[meta::kEnvSustain], 0.6);
  const size_t h0 = u.history();
  const Vec2 from = u.at(r.group, decayEnd);
  u.d.drag(from, {from.x, from.y + 24.0f}, 8);
  u.d.step();
  const doc::DeviceValue* sus = u.dev(r.engine).param("sustain");
  REQUIRE(sus != nullptr);
  CHECK(sus->value < sus0 - 0.1);
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural == 0);
  REQUIRE(u.ctx.undo());
  CHECK(u.dev(r.engine).param("sustain") == nullptr);
}

TEST_CASE("engine elements: placing a scope on a block's output is one structural edit (its tap); moving it is not") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const EngineDoc m = buildEngines(ctx.store());
  const doc::EngineRoles& w = m.of(doc::ModuleKind::Wavetable);
  int structural = 0;
  auto sub = ctx.subscribe([&](const doc::StoreEvent& e) { structural += e.before != e.after && e.changes.structural() ? 1 : 0; });
  doc::PanelElement scope = el(0, "scope", 0, 100, 130, 80, doc::signalBinding(w.engine, "out"));
  auto add = doc::ops::addPanelElements(*ctx.doc(), w.group, {scope});
  REQUIRE(add.ok());
  REQUIRE(ctx.store().dispatch(add->command).ok());
  CHECK(structural == 1);
  const doc::Panel& p = *doc::findDevice(*ctx.doc(), w.group).device->panel;
  const std::vector<doc::PanelTap> taps = doc::panelTaps(p);
  REQUIRE(taps.size() == 1);
  CHECK(taps[0].kind == doc::ElementTap::Signal);
  CHECK(taps[0].device == w.engine);
  doc::PanelElement moved = p.elements.back();
  moved.x += 10.0f;
  auto mv = doc::ops::setPanelElement(*ctx.doc(), w.group, moved);
  REQUIRE(mv.ok());
  REQUIRE(ctx.store().dispatch(mv->command).ok());
  CHECK(structural == 1);
}

// ---- NZ.1: the Noise module -------------------------------------------------------------------------------------------

namespace {

// One audio track holding a Noise module (pasted as the node menu does).
doc::EngineRoles buildNoise(doc::DocumentStore& st) {
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId t = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Noise")).tracks.at(0);
  doc::IdSource local;
  doc::EngineRoles l;
  const doc::ops::Edit e = run(doc::ops::pasteBlocks(*st.current(), st.ids(), t, doc::engineModuleBlocks(local, doc::ModuleKind::Noise, {}, &l)));
  return {e.devices.at(l.group.value - 1), e.devices.at(l.engine.value - 1)};
}

// A voice tap that plays a deterministic random walk (four samples per read) for `reads` reads, then stands.
struct WalkVoices final : VoiceTapReader {
  uint32_t reads = 0, maxReads = 0;
  double v = 0.0;
  uint64_t s = 12345;
  uint32_t read(std::span<FaceVoice> out) override {
    if (out.empty()) return 0;
    FaceVoice& f = out[0];
    f.slot = 0;
    f.sampleCount = 0;
    if (reads < maxReads) {
      ++reads;
      for (uint32_t k = 0; k < 4; ++k) {
        s = s * 6364136223846793005ull + 1442695040888963407ull;
        v = std::clamp(v + (static_cast<double>(s >> 40) / 16777216.0 - 0.5) * 0.12, -1.0, 1.0);
        f.samples[f.sampleCount++] = static_cast<float>(v);
      }
    }
    f.phase = static_cast<float>(v);
    if (out.size() > 1) {  // a second voice, held, its dot only
      out[1] = FaceVoice{};
      out[1].slot = 1;
      out[1].phase = 0.55f;
      return 2;
    }
    return 1;
  }
  uint64_t serial() const noexcept override { return live() ? reads + 1u : reads; }  // new records while it moves
  bool live() const noexcept override { return reads < maxReads; }
};

}  // namespace

TEST_CASE("render: module-noise-panel (2x) — the display, the chips, the knobs; Sync clock + pink colour; the trace") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const doc::EngineRoles r = buildNoise(ctx.store());
  checkImage("module-noise-panel", panelImage(ctx, r.group, nullptr, 2.0f));
  // Sync clock (the note-value menu instead of the Rate knob), Colour −3 dB/oct (the pink slope line), and a trace.
  auto set = [&](const doc::ops::EditResult& e) {
    REQUIRE(e.ok());
    REQUIRE(ctx.store().dispatch(e->command).ok());
  };
  set(doc::ops::setMetaSetting(*ctx.doc(), r.engine, "", "noise", "clock", 1.0));
  set(doc::ops::setMetaParamValue(*ctx.doc(), r.engine, "", "noise", "colour", -3.0));
  WalkVoices walk;
  walk.maxReads = 60;
  ctx.setFaceVoices([&walk](doc::DeviceId, std::string_view) -> VoiceTapReader* { return &walk; });
  const doc::PanelPtr p = doc::findDevice(*ctx.doc(), r.group).device->panel;
  TestDriver d(static_cast<uint32_t>(p->width * 2.0f), static_cast<uint32_t>(p->height * 2.0f), 2.0f);
  panel::PanelHost* host = nullptr;
  auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, r.group, false),
                                                      panel::makeDocPanelTarget(ctx, r.group, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(face));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  REQUIRE(d.render().ok());  // the first paint starts the panel's voice timer (polled while the reader is live)
  // OP.2: the panel polls on the readout grid (30 Hz here; it was a 1/60 s timer): 2.5 s for the walk's 60 readings.
  for (int i = 0; i < 180; ++i) d.advance(1.0 / 60.0);
  CHECK(walk.reads == walk.maxReads);  // the panel polled the engine's voices while they moved
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  checkImage("module-noise-panel-sync-trace", *img);
  d.tree().setRoot(std::make_unique<Widget>());
}

// OP.2: the app asks the Device view's panels to look at their voices after EVERY presented frame while a voice tap has
// unread records (ShellApp::onFramePresented → DeviceChainView::wakeVoices → PanelHost::wakeVoices). That must not
// itself cause a frame: with a moving trace the panel draws at the readout rate (it drew at the display's rate when
// the call was wake(), which damages the whole host), and a tap that stands still draws nothing.
TEST_CASE("panel host (OP.2): a voice wake after every frame keeps a live panel at the readout rate, an idle one idle") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const doc::EngineRoles r = buildNoise(ctx.store());
  WalkVoices walk;
  walk.maxReads = 1000000;
  ctx.setFaceVoices([&walk](doc::DeviceId, std::string_view) -> VoiceTapReader* { return &walk; });
  const doc::PanelPtr p = doc::findDevice(*ctx.doc(), r.group).device->panel;
  TestDriver d(static_cast<uint32_t>(p->width * 2.0f), static_cast<uint32_t>(p->height * 2.0f), 2.0f);
  panel::PanelHost* host = nullptr;
  auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, r.group, false),
                                                      panel::makeDocPanelTarget(ctx, r.group, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(face));
  d.tree().layoutNow();
  REQUIRE(d.step());      // the first frame
  host->wakeVoices();     // (the app's call after it)
  d.tree().setReadoutRate(30.0);  // the 30 Hz grid first (BR.AQ: the default is 60)
  // The frame loop at 1 ms steps; after each drawn frame, the app's call.
  auto run = [&](double seconds) {
    uint64_t frames = 0;
    const double end = d.now() + seconds;
    while (d.now() < end) {
      d.setFrameRate(1000.0);
      const uint64_t before = d.framesDrawn();
      d.advance(0.001);
      if (d.framesDrawn() != before) {
        ++frames;
        host->wakeVoices();
      }
    }
    return frames;
  };
  (void)run(0.3);
  const uint32_t reads = walk.reads;
  uint64_t n = run(2.0);
  CHECK(n >= 59);
  CHECK(n <= 61);  // 30 Hz: the readout rate
  CHECK(walk.reads - reads == n);  // one poll per frame, each drawn
  d.tree().setReadoutRate(60.0);
  (void)run(0.3);
  n = run(2.0);
  CHECK(n >= 119);
  CHECK(n <= 121);
  d.tree().setReadoutRate(30.0);
  // The tap stands still (no new records, not live): the poll stops, and waking it draws nothing.
  walk.maxReads = walk.reads;
  (void)run(0.5);
  const uint64_t still = d.framesDrawn();
  for (int i = 0; i < 500; ++i) {
    host->wakeVoices();
    d.advance(0.001);
  }
  CHECK(d.framesDrawn() == still);
  d.tree().setRoot(std::make_unique<Widget>());
}

// PX.4: a voice poll that moved the Noise display damaged the whole panel host (every knob and chip repainted at the
// readout rate); it damages the moved element's live rects only (the face's well, inside the display's section).
TEST_CASE("panel host (PX.4): a moving voice trace damages only its display's live rect, not the panel") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const doc::EngineRoles r = buildNoise(ctx.store());
  WalkVoices walk;
  walk.maxReads = 1000000;
  ctx.setFaceVoices([&walk](doc::DeviceId, std::string_view) -> VoiceTapReader* { return &walk; });
  const doc::PanelPtr p = doc::findDevice(*ctx.doc(), r.group).device->panel;
  TestDriver d(static_cast<uint32_t>(p->width * 2.0f), static_cast<uint32_t>(p->height * 2.0f), 2.0f);
  panel::PanelHost* host = nullptr;
  auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, r.group, false),
                                                      panel::makeDocPanelTarget(ctx, r.group, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(face));
  d.tree().layoutNow();
  REQUIRE(d.step());
  host->wakeVoices();
  d.advance(0.3);  // settled: the trace moving at the readout rate
  const IRect hr = host->rect();
  const int64_t hostArea = int64_t(hr.w) * hr.h;
  // The tree's clock alone (no paint): the voice timer fires, the poll moves the trace, its damage waits for the frame.
  uint32_t polls = 0;
  for (double t = d.now(); t < d.now() + 0.2 && polls < 3; t += 0.001) {
    d.tree().update(t);
    if (!d.tree().damage().needsFrame()) continue;
    ++polls;
    CHECK_FALSE(d.tree().damage().full());
    const int64_t a = d.tree().damage().area();
    CHECK(a > 0);
    CHECK(a * 4 < hostArea);  // the well, not the panel
    for (const ClipRect& c : d.tree().damage().rects()) {
      CHECK(c.x0 >= hr.x);
      CHECK(c.y0 >= hr.y);
      CHECK(c.x1 <= hr.right());
      CHECK(c.y1 <= hr.bottom());
    }
    d.tree().damage().clear();
  }
  CHECK(polls >= 2);
  d.tree().setRoot(std::make_unique<Widget>());
}

// AQ.6: a Wavetable module shows its engine's face as five sections, each painting the face under its own clip. A frame in
// which only the voices moved drew the whole face for four of them; it draws the display once.
TEST_CASE("wavetable panel (AQ.6): a frame of moving voices damages the display's section only and draws the face once") {
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const EngineDoc m = buildEngines(ctx.store());
  const doc::EngineRoles& w = m.of(doc::ModuleKind::Wavetable);
  SyntheticVoices voices;
  std::vector<SyntheticVoices::Voice> eight;
  for (uint32_t k = 0; k < 8; ++k) eight.push_back({k, 3.0 + 1.3 * k, 0.06 + 0.117 * k, 0.08 + 0.12 * k});
  voices.setVoices(eight);
  ctx.setFaceVoices([&voices](doc::DeviceId, std::string_view) -> views::VoiceTapReader* { return &voices; });
  auto panelFace = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, w.group, false),
                                                           panel::makeDocPanelTarget(ctx, w.group, []() -> Widget* { return nullptr; }));
  (void)panelFace->sync();
  panelFace->attach(nullptr);
  const doc::Binding data = doc::dataBinding(w.engine);
  const std::shared_ptr<Face> bare = panelFace->target().engineFace(data, "wavetable", nullptr);  // (the face its sections share)
  REQUIRE(bare != nullptr);
  const FaceTransform t{{0.0f, 0.0f}, 1.5f};
  FaceEnv env;
  env.theme = &*theme;
  env.uiScale = 1.5f;
  DrawList dl;
  auto paint = [&](Face& f, std::span<const Rect> clips) {  // as a frame does: a pass per damaged rect
    ++env.frame;
    size_t n = 0;
    for (const Rect& r : clips) {
      dl.reset(400, 500);
      dl.pushClip({r.x0 * t.scale, r.y0 * t.scale, r.x1 * t.scale, r.y1 * t.scale});
      ui::FacePainter p(dl, t);
      f.paintLive(p, env);
      dl.popClip();
      n += dl.vertices().size();
    }
    return n;
  };
  const Rect all[] = {{0.0f, 0.0f, 204.0f, 286.0f}};
  voices.setVoices({});
  (void)paint(*panelFace, all);
  // What each draws with nothing sounding (without a tile cache the static layers too, for every section it touches).
  const Rect display[] = {{0.0f, 74.0f, 204.0f, 178.0f}};
  const size_t panelStill = paint(*panelFace, display), faceStill = paint(*bare, all);
  voices.setVoices(eight);
  std::vector<Rect> moved;
  size_t panelV = 0, faceV = 0;
  for (int i = 0; i < 30; ++i) {
    voices.advance(1.0 / 60.0);
    REQUIRE(panelFace->pollVoices());
    moved.clear();
    REQUIRE(panelFace->movedRects(moved));
    REQUIRE_FALSE(moved.empty());
    Damage dmg;  // (merged as the tree does)
    for (const Rect& r : moved) {
      CHECK(r.y0 >= 73.9f);  // the harmonic rows above (their section ends at 76) and the buttons right of the knobs rest
      CHECK(r.y1 <= 178.1f);
      dmg.add({r.x0 * t.scale, r.y0 * t.scale, r.x1 * t.scale, r.y1 * t.scale});
    }
    REQUIRE(dmg.rects().size() == 1u);  // one paint pass
    const ClipRect c = dmg.rects()[0];
    const Rect one[] = {{static_cast<float>(c.x0) / t.scale, static_cast<float>(c.y0) / t.scale, static_cast<float>(c.x1) / t.scale,
                         static_cast<float>(c.y1) / t.scale}};
    panelV += paint(*panelFace, one);
    faceV += paint(*bare, all);
  }
  MESSAGE("a voice frame: " << panelV / 30 << " vertices on the panel (" << panelStill << " still), the whole face once " << faceV / 30
                             << " (" << faceStill << ")");
  REQUIRE(panelV / 30 > panelStill);
  REQUIRE(faceV / 30 > faceStill);
  CHECK((panelV / 30 - panelStill) * 10 < (faceV / 30 - faceStill) * 12);  // the voices once, not once per section
}

// AQ.6: a note on another table level (one in six semitones, and every pause) gave the stack a new key: read again, a tile
// built, and the whole circuit view repainted for the tile. So did every step of a baked knob's drag.
TEST_CASE("wavetable panel on the canvas (AQ.6): notes on two table levels repaint the display alone and build no tile twice; "
          "a table per frame builds none") {
  struct HeardVoices final : views::VoiceTapReader {
    SyntheticVoices v;
    std::shared_ptr<const dsp::FrameTable> table;
    uint32_t read(std::span<FaceVoice> out) override { return v.read(out); }
    uint64_t serial() const noexcept override { return v.serial(); }
    bool live() const noexcept override { return true; }
    HeardTable heardTable() const override { return {table, 1, {}}; }
  } heard;
  const AlignedBuffer<float> saw = dsp::basicCycle(dsp::BasicCycle::Saw), sq = dsp::basicCycle(dsp::BasicCycle::Square);
  dsp::FrameTableBuilder builder;
  auto table = [&](float at) {
    const dsp::Keyframe keys[] = {{0.0f, saw.span()}, {at, sq.span()}};
    dsp::FrameTableSpec spec;
    spec.keyframes = keys;
    spec.denseFrames = 8;
    auto t = builder.build(spec);
    REQUIRE(t.ok());
    return std::make_shared<const dsp::FrameTable>(std::move(t.value()));
  };
  heard.table = table(1.0f);
  auto note = [&](double hz) { heard.v.setVoices({{0, hz, 0.1, 0.3, hz / 48000.0}}); };
  note(60.0);
  EngineUi u(doc::ModuleKind::Wavetable, [&heard](doc::DeviceId, std::string_view) -> views::VoiceTapReader* { return &heard; });
  REQUIRE(u.d.enableGpu().ok());
  u.d.setFrameRate(60.0);
  int64_t widest = 0;
  auto play = [&](int frames) {
    for (int i = 0; i < frames; ++i) {
      heard.v.advance(1.0 / 60.0);
      u.d.tree().update(u.d.now() + 1.0 / 60.0);  // (what the frame is about to paint)
      const doc::DeviceId g = u.m.of(doc::ModuleKind::Wavetable).group;  // (every module here hears these voices)
      const Vec2 lo = u.at(g, {0.0f, 0.0f}), hi = u.at(g, {204.0f, 286.0f});
      if (u.d.tree().damage().full()) widest = std::numeric_limits<int64_t>::max();
      for (const ClipRect& r : u.d.tree().damage().rects())
        if (static_cast<float>(r.x0) < hi.x && static_cast<float>(r.x1) > lo.x && static_cast<float>(r.y0) < hi.y && static_cast<float>(r.y1) > lo.y)
          widest = std::max<int64_t>(widest, r.x1 - r.x0);
      u.d.advance(1.0 / 60.0);
    }
  };
  play(20);
  REQUIRE(u.d.tree().resources() != nullptr);
  const ui::TileAtlas& atlas = *u.d.tree().resources()->tiles;
  const Node& n = u.node(u.m.of(doc::ModuleKind::Wavetable).group);
  const auto face = static_cast<int64_t>(n.w * n.scale) + 8;
  widest = 0;
  const uint64_t t0 = atlas.stats().allocations;
  note(3000.0);  // a level of few harmonics, first heard here: its tiles, and no more than the display repainted
  play(6);
  const uint64_t t1 = atlas.stats().allocations;
  CHECK(t1 > t0);
  CHECK(widest > 0);
  CHECK(widest <= face);
  for (int i = 0; i < 6; ++i) {
    note(i % 2 == 0 ? 60.0 : 3000.0);
    play(3);
  }
  CHECK(atlas.stats().allocations == t1);
  CHECK(widest <= face);
  std::vector<std::shared_ptr<const dsp::FrameTable>> steps;
  for (int i = 0; i < 6; ++i) steps.push_back(table(0.9f - 0.05f * static_cast<float>(i)));
  for (const auto& s : steps) {
    heard.table = s;
    play(1);
  }
  CHECK(atlas.stats().allocations == t1);
  play(4);  // the last one stays
  CHECK(atlas.stats().allocations > t1);
  CHECK(widest <= face);
}

// AQ.6: under modulation all five sections were painted again at every poll, each drawing the face twice (its ghost under
// it). A ghost is the moved control's and the table display's (its curve follows every knob): the others stay.
TEST_CASE("wavetable panel (AQ.6): a ghost that moves repaints its knob and the table display, not the other sections; so does one that goes") {
  static double now = 1000.0;
  MetaFace::setClock([] { return now; });
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  const EngineDoc m = buildEngines(st);
  const doc::EngineRoles& w = m.of(doc::ModuleKind::Wavetable);
  const doc::DeviceId lfo = test_blocks::addModule(st, m.track, "lfo", doc::ops::kOffPath);
  {
    auto e = doc::ops::connectDepthWire(*st.current(), st.ids(), lfo, "y", w.engine, "fold", 0.25);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
  }
  FixedModulationSource src;
  ctx.setModulationSource(&src);
  {
    panel::GroupPanelFace face(panel::docPanelSource(ctx, w.group, false),
                               panel::makeDocPanelTarget(ctx, w.group, []() -> Widget* { return nullptr; }));
    (void)face.sync();
    face.attach(nullptr);
    FaceEnv env;
    env.theme = &*theme;
    env.uiScale = 1.0f;
    DrawList dl;
    auto paint = [&] {
      ++env.frame;
      dl.reset(400, 500);
      ui::FacePainter p(dl, {{0.0f, 0.0f}, 1.5f});
      face.paintLive(p, env);
    };
    std::vector<Rect> rs;
    paint();
    (void)face.changedRects(rs);  // (the keys)
    auto poll = [&](float fold, bool live) {
      src.set(w.engine, "fold", ModSweep{true, std::max(fold, 0.0f), std::max(-fold, 0.0f), fold});
      src.setLive(live);
      now += 0.05;
      REQUIRE(face.pollGhosts());
      rs.clear();
      REQUIRE(face.ghostRects(rs));
    };
    auto meets = [&](std::string_view kind) {  // (by more than the antialiasing margin)
      bool any = false, found = false;
      for (size_t i = 0; i < face.elementCount(); ++i) {
        if (face.element(i).desc().kind != kind) continue;
        found = true;
        const Rect r = face.element(i).rect();
        for (const Rect& d : rs)
          any = any || (std::min(d.x1, r.x1) - std::max(d.x0, r.x0) > 3.0f && std::min(d.y1, r.y1) - std::max(d.y0, r.y0) > 3.0f);
      }
      REQUIRE_MESSAGE(found, std::string(kind));
      return any;
    };
    auto displayOnly = [&] {
      CHECK(meets("wavetable"));
      // (the warp modes stand right under the knobs: the fold knob's range ring reaches them)
      for (const std::string_view k : {"harmonics", "drawtools", "wtbuttons"}) CHECK_MESSAGE(!meets(k), std::string(k));
    };
    for (const float v : {0.1f, 0.2f, 0.05f}) {
      poll(v, true);
      displayOnly();
      paint();
      CHECK(face.stats().ghosts > 0);  // (the knob's)
    }
    poll(0.0f, false);  // the source sleeps: the ghosts go, and leave their places
    displayOnly();
    paint();
    CHECK(face.stats().ghosts == 0);
    now += 0.05;
    CHECK_FALSE(face.pollGhosts());
  }
  ctx.setModulationSource(nullptr);
  MetaFace::setClock(nullptr);
}

// BR.U: a panel's Meter repainted at every poll while its feed ran — 30 times a second through every silence and every
// steady level of a playing project (a compressor's reduction meter at rest). It repaints when a bar or its peak line
// moves. Here one meter alone on a panel, its signal a tap written by hand (the project's own feed: a worker thread).
TEST_CASE("panel meter (BR.U): a running feed with a silent or steady signal repaints nothing; a level that moves does") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const EngineDoc m = buildEngines(ctx.store());
  const doc::EngineRoles& w = m.of(doc::ModuleKind::Wavetable);
  auto tap = std::make_shared<TapRing>(2, 32768, 4096);
  ctx.setAnalysisSource([](doc::DeviceId) -> std::shared_ptr<TapRing> { return nullptr; }, 48000.0);
  ctx.setSignalTapSource([tap](doc::DeviceId, std::string_view) -> std::shared_ptr<TapRing> { return tap; });
  auto p = std::make_shared<doc::Panel>();
  p->width = 60.0f;
  p->height = 140.0f;
  p->elements = {el(1, "meter", 18, 12, 24, 116, doc::signalBinding(w.engine, "out"))};
  TestDriver d(120, 280, 2.0f);
  panel::PanelHost* host = nullptr;
  auto face = std::make_unique<panel::GroupPanelFace>(panel::GroupPanelFace::Source([p] { return p; }),
                                                      panel::makeDocPanelTarget(ctx, w.group, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(face));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.1);
  devices::SpectrumFeed* feed = ctx.analysisFeed(w.engine, doc::tapPath(doc::ElementTap::Signal, "out"));
  REQUIRE(feed != nullptr);
  uint64_t at = 0;
  // 10 ms of audio a step into the tap (real time for the feed's worker to take it), a displayed frame at 100 Hz.
  // amp(t): the amplitude of a 1 kHz tone at time t.
  auto play = [&](double seconds, auto amp) {
    const uint64_t f0 = d.framesDrawn();
    std::vector<float> x(480);
    d.setFrameRate(100.0);
    for (int s = 0; s < static_cast<int>(seconds * 100.0); ++s) {
      for (size_t i = 0; i < x.size(); ++i, ++at) {
        const double t = static_cast<double>(at) / 48000.0;
        x[i] = static_cast<float>(amp(t) * std::sin(2.0 * 3.14159265358979323846 * 1000.0 * t));
      }
      const float* ch[2] = {x.data(), x.data()};
      tap->write(ch, 2, static_cast<uint32_t>(x.size()));
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      host->wakeVoices();  // (the app's call while a signal runs)
      d.advance(0.01);
    }
    return d.framesDrawn() - f0;
  };
  bool settled = true;
  auto scopeEnd = [&] { return feed->scopeEnd(settled); };
  // A level that moves: the meter follows at the readout rate.
  const uint64_t moving = play(1.0, [](double t) { return 0.1 + 0.4 * std::fabs(std::sin(2.0 * 3.14159265358979323846 * 2.0 * t)); });
  REQUIRE(scopeEnd() > 0);  // (the worker runs)
  CHECK(moving >= 5);  // (the feed is a real worker thread: how many of the polls see new audio depends on the machine)
  // A steady tone: the feed runs on, the bars stand.
  (void)play(0.3, [](double) { return 0.3; });
  uint64_t e0 = scopeEnd();
  const uint64_t steady = play(1.0, [](double) { return 0.3; });
  CHECK(scopeEnd() > e0 + 4800);
  CHECK(steady <= 2);  // (it was every poll: ~30)
  // Silence, the feed still running (it rests only after 2.2 s of it): nothing.
  (void)play(0.3, [](double) { return 0.0; });
  e0 = scopeEnd();
  const uint64_t silent = play(1.0, [](double) { return 0.0; });
  CHECK(scopeEnd() > e0 + 4800);
  CHECK(silent == 0);  // (it was every poll: ~30)
  MESSAGE("a panel meter, 1 s each: " << moving << " frames while its level moves, " << steady << " with a steady tone, " << silent << " in silence");
  d.tree().setRoot(std::make_unique<Widget>());
}

namespace {
struct NoiseUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::EngineRoles r;
  int structural = 0;
  ViewContext::Subscription sub;
  NoiseUi() {
    ctx.setDeviceLibrary(&devLib());
    r = buildNoise(ctx.store());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    const Node& n = node(r.group);
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = n.x - 40.0;
    v.y = n.y - 40.0;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
    d.tree().setFocus(&view().canvas());
    sub = ctx.subscribe([this](const doc::StoreEvent& e) { structural += e.before != e.after && e.changes.structural() ? 1 : 0; });
  }
  ~NoiseUi() {
    sub.reset();
    d.tree().setRoot(std::make_unique<Widget>());
  }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const Node& node(doc::DeviceId id) const {
    const uint32_t n = view().patch().nodeOf(id);
    REQUIRE(n != kNone);
    return view().patch().nodes[n];
  }
  Vec2 at(Vec2 local) const {
    const Node& n = node(r.group);
    return view().canvas().toDevice({n.x + local.x * n.scale, n.y + local.y * n.scale});
  }
  const doc::Device& engine() const { return *doc::findDevice(*ctx.doc(), r.engine).device; }
  double setting(const char* name) const {  // a chain device's own setting (unset: the type's default, 0)
    const doc::DeviceValue* v = engine().setting(name);
    return v != nullptr ? v->value : 0.0;
  }
};
}  // namespace

TEST_CASE("engine elements: the Noise panel's Clock chip and Colour knob — real dispatch (a setting: one structural step; a "
          "knob: one step, no recompile)") {
  NoiseUi u;
  CHECK_FALSE(u.view().groupOpen(u.r.group));  // spawned closed: drawn as its panel
  CHECK(u.node(u.r.group).groupPanel);
  CHECK(u.setting("clock") == 0.0);
  const size_t h0 = u.ctx.store().history().cursor();
  // The Clock chips (8, 68, 112 × 16): "Sync", the middle cell.
  u.d.click(u.at({64.0f, 76.0f}));
  u.d.step();
  CHECK(u.setting("clock") == 1.0);
  CHECK(u.ctx.store().history().cursor() == h0 + 1);
  CHECK(u.structural == 1);  // a setting: the expansion changes (one recompile)
  // The Colour knob (120, 90, 52 × 58) dragged up: a runtime param, one step.
  const size_t h1 = u.ctx.store().history().cursor();
  const Vec2 k = u.at({146.0f, 116.0f});
  u.d.drag(k, {k.x, k.y - 40.0f}, 6);
  u.d.step();
  const doc::DeviceValue* colour = u.engine().param("colour");
  REQUIRE(colour != nullptr);
  CHECK(colour->value > 0.55);  // above the middle (0 dB/oct)
  CHECK(u.ctx.store().history().cursor() == h1 + 1);
  CHECK(u.structural == 1);
  REQUIRE(u.ctx.undo());
  REQUIRE(u.ctx.undo());
  CHECK(u.setting("clock") == 0.0);
}

TEST_CASE("engine elements (WT.6): the Wavetable module's second knob row — its Drive knob drags in one step, Print "
          "bakes it and resets it; the stack has no Shape button — real dispatch") {
  EngineUi u(doc::ModuleKind::Wavetable);
  const doc::EngineRoles& r = u.m.of(doc::ModuleKind::Wavetable);
  REQUIRE(u.node(r.group).groupPanel);
  const meta::Type& type = meta::wavetableType();
  auto drive = [&] { return doc::metaParamValue(u.dev(r.engine), "", type, meta::kWtDrive); };
  const size_t h0 = u.history();
  u.d.click(u.at(r.group, {180.0f, 233.5f}));  // where the Shape button was: nothing
  for (int i = 0; i < 3; ++i) u.d.step();
  CHECK(u.history() == h0);
  const Vec2 k = u.at(r.group, {89.0f, 256.0f});  // the second row's Drive knob
  u.d.drag(k, {k.x, k.y - 30.0f}, 6);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(drive() > 0.0);
  CHECK(u.structural == 0);
  const meta::DataPtr before = dataOf(u.dev(r.engine));
  u.d.click(u.at(r.group, {180.0f, 202.5f}));  // Print (the top)
  u.d.step();
  CHECK(u.history() == h0 + 2);
  CHECK(drive() == 0.0);
  CHECK(dataOf(u.dev(r.engine)) != before);
  CHECK(u.structural == 0);
}
