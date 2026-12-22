// CV.2 (docs/plans/CV.md "CV.2"; pq/views/panel/conv_ir.h): the Convolution Reverb's face in the views, through REAL
// DISPATCH in the shell's project patch view (window → overlay → widget):
//   - Tab, "convolution", Enter places it (the Hall preset); a click on the IR menu opens the presets and "Sample…";
//     a click on "Plate" runs ops::setConvolutionPreset (one undo step: the Plate IR, its knob values, Mix kept) and the
//     IR display shows the Plate's IR (its length, its RT60)
//   - the prep row: a drag on Start moves the display's kept part (its left edge) while the knob is held (SI.2: the
//     data is written during the drag, inside the gesture), one undo step on release; a click on Reverse mirrors the kept part (louder at its right end) — one step; the
//     display builds its polylines only when what it shows changes; while the IR is not prepared it polls and says so
//   - "Sample…" opens the sample picker; Return on a row makes that file the IR (one undo step, the menu names it)
//   - GOLDEN: convolution-face (the Hall), 2×.
// The IR summaries come from a stand-in for the link's source (the same dsp functions, at once).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_reverb.h"
#include "pq/dsp/conv_irs.h"
#include "pq/library/scan.h"
#include "pq/media/wav_file.h"
#include "pq/meta/convolver.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/preview_port.h"
#include "pq/views/browser/sample_picker.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/conv_ir.h"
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

namespace fs = std::filesystem;

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

std::string u8(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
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

// A stand-in for the link's IR summaries (ProjectLink::convolverIr): the engine's data → the same dsp prep and summary,
// made at once (a sample: a decaying tone of its table length); `hold`: none yet (the IR "being prepared").
struct FakeIrSource {
  ViewContext* ctx = nullptr;
  bool hold = false;
  uint32_t made = 0;
  std::map<uint64_t, std::shared_ptr<const dsp::ConvIrSummary>> cache;
  std::shared_ptr<const dsp::ConvIrSummary> operator()(doc::DeviceId engine) {
    if (hold) return nullptr;
    const doc::Device* d = doc::findDevice(*ctx->doc(), engine).device;
    const doc::MetaInstance* m = d != nullptr ? d->metaAt("") : nullptr;
    const meta::DataValue* data = m != nullptr ? m->data.get() : nullptr;
    const uint64_t key = meta::convolverIrKey(data);
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    dsp::ConvIr src;
    if (const uint32_t s = meta::convolverSample(data); s != 0) {
      const doc::SampleRef* ref = doc::findSample(*ctx->doc(), doc::SampleId{s});
      REQUIRE(ref != nullptr);
      src.rate = ref->rate;
      src.channels = 1;
      src.ch[0].resize(static_cast<size_t>(ref->frames));
      for (size_t i = 0; i < src.ch[0].size(); ++i)
        src.ch[0][i] = static_cast<float>(std::sin(0.05 * i) * std::exp(-6.9 * i / static_cast<double>(src.ch[0].size())));
    } else {
      src = dsp::builtinIr(meta::convolverBuiltin(data), 48000.0);
    }
    const float* ch[2] = {src.ch[0].data(), src.channels > 1 ? src.ch[1].data() : nullptr};
    const dsp::ConvIr ir = dsp::prepareIr(ch, src.channels, src.frames(), src.rate, 48000.0, meta::convolverPrep(data));
    auto sum = std::make_shared<const dsp::ConvIrSummary>(dsp::summariseIr(dsp::convIrEnvelope(ch, src.channels, src.frames(), src.rate), ir, key));
    cache[key] = sum;
    ++made;
    return sum;
  }
};

// A wav of `seconds` (a decaying tone) at `p`.
void makeWav(const fs::path& p, double seconds) {
  const auto n = static_cast<size_t>(seconds * 48000.0);
  std::vector<std::vector<float>> ch(1, std::vector<float>(n, 0.0f));
  for (size_t i = 0; i < n; ++i) ch[0][i] = 0.5f * static_cast<float>(std::sin(0.03 * i) * std::exp(-4.0 * i / n));
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  REQUIRE(media::writeWav(p, ch, 48000).ok());
}

// The face's geometry (modules.cpp convolutionPanel, panel units).
constexpr Vec2 kMenu{236.0f, 12.0f};
Vec2 prepKnob(uint32_t i) { return {36.0f + 52.0f * static_cast<float>(i), 127.0f}; }  // Start, Length, Stretch, Decay
constexpr Vec2 kReverse{270.0f, 127.0f};

// An audio track in the shell's project patch view, a library of two IR files, the stand-in IR source.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  FakePreviewPort preview;
  FakeIrSource source;
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId track;
  fs::path dir;

  Ui() {
    circuit::clearRecentNodes();
    ctx.setDeviceLibrary(&devLib());
    source.ctx = &ctx;
    ctx.setConvolverIrSource([this](doc::DeviceId e) { return source(e); });
    dir = fs::path(views::test::tempDir("convolution_face"));
    makeWav(dir / "lib" / "Cathedral.wav", 1.5);
    makeWav(dir / "lib" / "Stairwell.wav", 0.8);
    library::ScanRequest req;
    req.places = {{u8(dir / "lib"), library::PlaceKind::Folder, "Lib"}};
    library::DiskSource disk;
    auto index = library::rebuild(nullptr, req, disk, {}).index;
    REQUIRE(index != nullptr);
    ctx.library().setPreview(&preview);
    ctx.library().setIndex(index);
    doc::DocumentStore& st = ctx.store();
    auto e = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Verb");
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    track = e->tracks.at(0);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    REQUIRE(d.enableGpu().ok());  // (frames are painted: the display builds what it shows when it paints)
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().focusBand(track, false);
    d.tree().layoutNow();
    view().sync();
    const Band& b = view().patch().bands[view().patch().bandOf(track)];
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = b.x0 - 40.0f;
    v.y = b.y - 40.0f;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
    d.tree().setFocus(&view().canvas());
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const ProjectPatch& pp() const { return view().patch(); }
  size_t history() const { return ctx.store().history().cursor(); }
  const Node& node(doc::DeviceId g) const {
    const uint32_t n = pp().nodeOf(g);
    REQUIRE(n != kNone);
    return pp().nodes[n];
  }
  Vec2 at(doc::DeviceId g, Vec2 local) const {
    const Node& n = node(g);
    return view().canvas().toDevice({n.x + local.x * n.scale, n.y + local.y * n.scale});
  }
  circuit::NodeMenu* nodeMenu() const {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<circuit::NodeMenu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  doc::DeviceId place() {
    const size_t h0 = history();
    const Band& b = pp().bands[pp().bandOf(track)];
    d.move(view().canvas().toDevice({b.x0 + 260.0f, b.y + 230.0f}));
    REQUIRE(d.press("Tab") == KeyResult::Widget);
    d.step();
    REQUIRE(nodeMenu() != nullptr);
    d.type("convolution");
    REQUIRE(nodeMenu()->highlightedEntry() != nullptr);
    CHECK(nodeMenu()->highlightedEntry()->name == "Convolution Reverb");
    d.press("Return");
    settle();
    CHECK(history() == h0 + 1);
    doc::DeviceId best;
    for (const doc::DevicePtr& x : doc::findTrackPtr(*ctx.doc(), track)->devices)
      if (!x->group.valid() && doc::convolutionInfo(*ctx.doc(), x->id)) best = x->id;
    REQUIRE(best.valid());
    return best;
  }
  doc::ConvolutionInfo info(doc::DeviceId g) const {
    const std::optional<doc::ConvolutionInfo> m = doc::convolutionInfo(*ctx.doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  double units(doc::DeviceId valueBlock) const { return doc::valueBlockUnits(*doc::findDevice(*ctx.doc(), valueBlock).device); }
  const meta::DataValue* data(doc::DeviceId g) const {
    const doc::MetaInstance* m = doc::findDevice(*ctx.doc(), info(g).roles.convolver).device->metaAt("");
    return m != nullptr ? m->data.get() : nullptr;  // (a new engine's data is its type's default: no instance yet)
  }
  panel::GroupPanelFace& face(doc::DeviceId g) const {
    Face* f = view().canvas().panelOn(view().scene().sceneNode[pp().nodeOf(g)]);
    REQUIRE(f != nullptr);
    auto* p = dynamic_cast<panel::GroupPanelFace*>(f);
    REQUIRE(p != nullptr);
    return *p;
  }
  panel::ConvIrShown shown(doc::DeviceId g) const {
    panel::GroupPanelFace& f = face(g);
    const int32_t i = f.indexOf(doc::kConvDisplayElement);
    REQUIRE(i >= 0);
    panel::ConvIrShown s;
    REQUIRE(panel::convIrShown(f.element(static_cast<size_t>(i)), s));
    return s;
  }
  Menu* menu() const { return dynamic_cast<Menu*>(shell->overlay().top()); }
  void settle() {
    d.step();
    view().sync();
    d.tree().layoutNow();
    d.step();
  }
  // Click the menu item labelled `label` (real dispatch).
  void choose(const std::string& label) {
    Menu* m = menu();
    REQUIRE(m != nullptr);
    int32_t k = -1;
    for (size_t i = 0; i < m->items().size(); ++i)
      if (m->items()[i].label == label) k = static_cast<int32_t>(i);
    REQUIRE_MESSAGE(k >= 0, "no item " << label);
    const IRect r = m->itemRect(k);
    d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    settle();
  }
};

// The Convolution Reverb's face alone in a plain tree (as Standalone does a panel), 2×, the stand-in IR source.
Image faceImage() {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  FakeIrSource source;
  source.ctx = &ctx;
  ctx.setConvolverIrSource([&source](doc::DeviceId e) { return source(e); });
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Face");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  doc::IdSource local;
  auto e = doc::ops::pasteBlocks(*st.current(), st.ids(), t->tracks.at(0), doc::convolutionBlocks(local));
  REQUIRE(e.ok());
  REQUIRE(st.dispatch(e->command).ok());
  const doc::DeviceId g = e->devices.at(0);
  {  // a trimmed start, a shorter length: the dimmed parts show
    dsp::ConvPrep p = meta::convolverDefaultPrep();
    p.start = 0.15;
    p.length = 2.4;
    auto r = doc::ops::setConvolutionPrep(*st.current(), g, p);
    REQUIRE(r.ok());
    REQUIRE(st.dispatch(r->command).ok());
  }
  const doc::Panel* p = doc::findDevice(*ctx.doc(), g).device->panel.get();
  REQUIRE(p != nullptr);
  constexpr float kScale = 2.0f;
  TestDriver d(static_cast<uint32_t>(p->width * kScale), static_cast<uint32_t>(p->height * kScale), kScale);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g, false),
                                                   panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(f));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.05);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  Image out = std::move(*img);
  d.tree().setRoot(std::make_unique<Widget>());
  return out;
}

}  // namespace

TEST_CASE("CV.2 convolution face: Tab places it (the Hall); the IR menu's presets — Plate: one undo step, its IR and knobs, Mix kept — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  CHECK(circuit::recentNodes().front() == "module:convolution");
  CHECK(u.node(g).groupPanel);
  const doc::ConvolutionRoles r = u.info(g).roles;
  CHECK(u.info(g).builtin == dsp::ConvBuiltin::Hall);
  CHECK(u.units(r.highCut) == doctest::Approx(doc::convPreset(dsp::ConvBuiltin::Hall).highCut));
  {
    const panel::ConvIrShown s = u.shown(g);
    CHECK(s.key == meta::convolverIrKey(u.data(g)));
    CHECK(s.summaryKey == s.key);
    CHECK(s.summary);
    CHECK(s.seconds == doctest::Approx(dsp::builtinIr(dsp::ConvBuiltin::Hall, 48000.0).frames() / 48000.0));
    CHECK(s.rt60 == doctest::Approx(dsp::convBuiltinInfo(dsp::ConvBuiltin::Hall).rt60).epsilon(0.1));
    CHECK_FALSE(s.waiting);
  }
  // Mix turned by hand — BR21.B: the strip's Mix bar under the panel —: a preset keeps it.
  {
    const Vec2 k = u.at(g, {80.0f, doc::kConvPanelH + doc::kStripH * 0.5f});
    u.d.drag(k, {k.x - 40.0f, k.y}, 8);
    u.settle();
  }
  const double mix = u.units(r.mix);
  CHECK(mix != doctest::Approx(doc::kConvDefaultMix));

  // The IR menu: the five presets (the Hall ticked) and "Sample…".
  size_t h0 = u.history();
  u.d.click(u.at(g, kMenu));
  u.settle();
  REQUIRE(u.menu() != nullptr);
  {
    std::vector<std::string> labels;
    for (const MenuItem& m : u.menu()->items())
      if (!m.separator) labels.push_back(m.label);
    CHECK(labels == std::vector<std::string>{"Room", "Hall", "Plate", "Chamber", "Spring", "Sample\xE2\x80\xA6"});
    CHECK(u.menu()->items()[1].checked);
  }
  CHECK(u.history() == h0);  // opening it is no edit
  u.choose("Plate");
  CHECK(u.menu() == nullptr);
  CHECK(u.history() == h0 + 1);
  const doc::ConvPresetValues& pv = doc::convPreset(dsp::ConvBuiltin::Plate);
  CHECK(u.info(g).builtin == dsp::ConvBuiltin::Plate);
  CHECK(u.info(g).sample == 0);
  CHECK(u.units(r.highCut) == doctest::Approx(pv.highCut));
  CHECK(u.units(r.lowCut) == doctest::Approx(pv.lowCut));
  CHECK(u.units(r.predelay) == doctest::Approx(pv.predelay).epsilon(1e-6));
  CHECK(u.units(r.mix) == doctest::Approx(mix));
  CHECK(doc::convolutionIrName(*u.ctx.doc(), u.data(g)) == "Plate");
  u.settle();
  {
    const panel::ConvIrShown s = u.shown(g);
    CHECK(s.seconds == doctest::Approx(dsp::builtinIr(dsp::ConvBuiltin::Plate, 48000.0).frames() / 48000.0));
    CHECK(s.rt60 == doctest::Approx(dsp::convBuiltinInfo(dsp::ConvBuiltin::Plate).rt60).epsilon(0.1));
  }
  // Undo: the Hall again, with the hand-turned Mix.
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.info(g).builtin == dsp::ConvBuiltin::Hall);
  CHECK(u.units(r.highCut) == doctest::Approx(doc::convPreset(dsp::ConvBuiltin::Hall).highCut));
  // Spring through the menu too.
  u.d.click(u.at(g, kMenu));
  u.settle();
  u.choose("Spring");
  CHECK(u.info(g).builtin == dsp::ConvBuiltin::Spring);
}

TEST_CASE("CV.2 convolution face: Start and Reverse move the IR display (a data write each, one undo step); the display's cache and its poll — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  u.settle();
  const panel::ConvIrShown before = u.shown(g);
  REQUIRE(before.summary);
  CHECK(before.start == 0.0);
  CHECK(before.end == doctest::Approx(before.seconds));
  CHECK_FALSE(before.reverse);
  REQUIRE(before.kept.size() > 10);
  CHECK(before.kept.front().y < before.kept.back().y);  // a decay: loud (high) at its start
  // Repainting what has not changed builds nothing.
  u.view().canvas().markDirty();
  u.settle();
  u.settle();
  CHECK(u.shown(g).builds == before.builds);

  // Start: a drag up on its knob. While held the display already shows the trim; released: one undo step.
  const size_t h0 = u.history();
  const Vec2 k = u.at(g, prepKnob(0));
  u.d.move(k);
  u.d.down(k);
  for (int i = 1; i <= 8; ++i) u.d.move({k.x, k.y - 4.0f * static_cast<float>(i)});
  u.settle();
  const panel::ConvIrShown held = u.shown(g);
  CHECK(held.start > 0.0);
  // SI.2: a data knob is WRITTEN while it is dragged (heard at once; was: a preview until the release) — inside the
  // gesture, so still no undo step until the release.
  CHECK(meta::convolverPrep(u.data(g)).start == doctest::Approx(held.start).epsilon(1e-6));
  CHECK(u.history() == h0);
  u.d.up({k.x, k.y - 32.0f});
  u.settle();
  CHECK(u.history() == h0 + 1);
  const double start = meta::convolverPrep(u.data(g)).start;
  CHECK(start > 0.0);
  CHECK(start == doctest::Approx(held.start).epsilon(1e-6));
  const panel::ConvIrShown trimmed = u.shown(g);
  CHECK(trimmed.start == doctest::Approx(start));
  CHECK(trimmed.kept.front().x > before.kept.front().x + 1.0f);  // the kept part begins later (the rest dimmed)

  // Reverse: a click on the switch — one step; the kept part mirrored (quiet at its left, loud at its right).
  u.d.click(u.at(g, kReverse));
  u.settle();
  CHECK(u.history() == h0 + 2);
  CHECK(meta::convolverPrep(u.data(g)).reverse);
  const panel::ConvIrShown rev = u.shown(g);
  CHECK(rev.reverse);
  CHECK(rev.start == doctest::Approx(start));
  CHECK(rev.kept.front().y > rev.kept.back().y);
  CHECK(rev.kept.front().x == doctest::Approx(trimmed.kept.front().x));

  // An IR not prepared yet: the display says so and polls; when it comes the poll stops.
  u.source.hold = true;
  u.d.click(u.at(g, kReverse));  // (back to forwards: a new IR key)
  u.settle();
  CHECK(u.shown(g).waiting);
  CHECK(u.face(g).ticking());
  u.source.hold = false;
  u.d.advance(0.1);  // (the canvas's frames: its faces' frameTick, then the repaint)
  u.settle();
  CHECK_FALSE(u.shown(g).waiting);
  CHECK_FALSE(u.face(g).ticking());
  CHECK_FALSE(u.shown(g).reverse);
}

TEST_CASE("CV.2 convolution face: \"Sample…\" opens the sample picker; Return makes the row's file the IR — one undo step, named — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  const size_t h0 = u.history();
  u.d.click(u.at(g, kMenu));
  u.settle();
  u.choose("Sample\xE2\x80\xA6");
  SamplePicker* p = dynamic_cast<SamplePicker*>(u.shell->overlay().top());
  REQUIRE(p != nullptr);
  p->waitForSearch();
  int32_t row = -1;
  for (int32_t i = 0; i < static_cast<int32_t>(p->rows().size()); ++i)
    if (p->rowName(i).find("Stairwell") != std::string::npos) row = i;
  REQUIRE(row >= 0);
  p->setHighlighted(row);
  u.d.press("Return");
  u.settle();
  CHECK(dynamic_cast<SamplePicker*>(u.shell->overlay().top()) == nullptr);
  CHECK(u.history() == h0 + 1);
  const uint32_t s = meta::convolverSample(u.data(g));
  REQUIRE(s != 0);
  CHECK(doc::findSample(*u.ctx.doc(), doc::SampleId{s})->displayName == "Stairwell");
  CHECK(doc::convolutionIrName(*u.ctx.doc(), u.data(g)) == "Stairwell");
  CHECK(doc::findTrackPtr(*u.ctx.doc(), u.track)->clips.empty());  // no clip placed
  CHECK(u.shown(g).seconds == doctest::Approx(0.8).epsilon(0.01));
  // The menu ticks "Sample…" now.
  u.d.click(u.at(g, kMenu));
  u.settle();
  REQUIRE(u.menu() != nullptr);
  CHECK(u.menu()->items().back().checked);
  CHECK_FALSE(u.menu()->items()[1].checked);
  u.d.press("Escape");
  u.settle();
  REQUIRE(u.ctx.undo());
  CHECK(meta::convolverSample(u.data(g)) == 0);
}

TEST_CASE("render: the Convolution Reverb's face matches its golden") { checkImage("convolution-face", faceImage()); }

TEST_CASE("BR.X convolution face: Decay / Length at their top read Off / Full (typed too); a Start past the IR's end is said on the display; the picker's help names the IR") {
  Ui u;
  const doc::DeviceId g = u.place();
  u.settle();
  panel::PanelTarget& t = u.face(g).target();
  const doc::DeviceId engine = u.info(g).roles.convolver;
  const doc::Binding decay = doc::settingBinding(engine, "decay"), length = doc::settingBinding(engine, "length");
  CHECK(t.format(decay, 1.0) == "Off");
  CHECK(t.format(length, 1.0) == "Full");
  CHECK(t.format(decay, 0.5).find(" s") != std::string::npos);  // below the top: seconds
  CHECK(t.format(doc::settingBinding(engine, "start"), 1.0).find(" s") != std::string::npos);  // (no word: a number)
  REQUIRE(t.parse(decay, "off").has_value());
  CHECK(*t.parse(decay, "off") == 1.0);
  CHECK(*t.parse(length, "Full") == 1.0);
  // Start past the Hall's end (10 s against its ~4 s): nothing kept — said, not clamped.
  CHECK_FALSE(u.shown(g).pastEnd);
  dsp::ConvPrep p = meta::convolverDefaultPrep();
  p.start = 10.0;
  auto r = doc::ops::setConvolutionPrep(*u.ctx.doc(), g, p);
  REQUIRE(r.ok());
  REQUIRE(u.ctx.store().dispatch(r->command).ok());
  u.settle();
  u.d.advance(0.1);
  u.settle();
  const panel::ConvIrShown past = u.shown(g);
  CHECK(past.pastEnd);
  CHECK(past.start == doctest::Approx(past.seconds));
  CHECK(past.kept.empty());
  CHECK(meta::convolverPrep(u.data(g)).start == 10.0);  // (the data keeps what was set)
  // "Sample…": the picker's help says what Enter does here (no clip placed).
  u.d.click(u.at(g, kMenu));
  u.settle();
  u.choose("Sample\xE2\x80\xA6");
  SamplePicker* sp = dynamic_cast<SamplePicker*>(u.shell->overlay().top());
  REQUIRE(sp != nullptr);
  const std::string help(sp->info().body);
  CHECK(help.find("Set Convolution IR") != std::string::npos);
  CHECK(help.find("places it") == std::string::npos);
  u.d.press("Escape");
}
