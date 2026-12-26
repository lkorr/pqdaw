// GU.10 (docs/plans/GU.md "One hierarchy"): the stock devices as group presets (pq/document/modules.h) are drawn
// closed as their panels — the old faces rebuilt from elements. Goldens at 2x: stock-utility-panel,
// stock-saturator-panel, stock-lfo-panel, stock-operator-panel (REVIEW.md 👁 puts them beside the retired faces).
// Every element binds a block of its group (bindingsProblem says nothing).
#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <string>
#include <unordered_map>

#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_imager.h"
#include "pq/document/panel.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/glyphs.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/view_context.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "../support/blocks.h"
#include "../support/item_strip.h"
#include "pq/document/main_path.h"
#include "pq/ui/overlay.h"
#include "views_test_util.h"
#include <algorithm>
#include <vector>

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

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

// The preset `k` pasted onto a MIDI track (as the node menu pastes it), its panel in a plain tree at 2x. `onAudioPath`
// (DY.4): added to an audio track's path instead (module:<key>), where an effect plays.
Image presetPanelImage(doc::ModuleKind k, bool onAudioPath = false) {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId t = run(doc::ops::createTrack(*st.current(), st.ids(), onAudioPath ? doc::TrackKind::Audio : doc::TrackKind::Midi,
                                                   {}, "Keys")).tracks.at(0);
  doc::DeviceId g;
  if (onAudioPath) {
    const doc::ModuleInfo* m = nullptr;
    for (const doc::ModuleInfo& i : doc::moduleInfos())
      if (i.kind == k) m = &i;
    REQUIRE(m != nullptr);
    g = run(doc::ops::addDevice(*st.current(), st.ids(), t, std::string(doc::kModuleItemPrefix) + std::string(m->key),
                                doc::DeviceKind::AudioEffect)).devices.at(0);
  } else {
    g = run(doc::ops::pasteBlocks(*st.current(), st.ids(), t, doc::moduleBlocks(k))).devices.at(0);
  }
  const doc::Device* gd = doc::findDevice(*ctx.doc(), g).device;
  REQUIRE(gd != nullptr);
  const doc::Panel* p = gd->panel.get();
  REQUIRE(p != nullptr);
  CHECK(doc::bindingsProblem(doc::findTrackPtr(*ctx.doc(), t)->devices, g, *p) == "");
  const float scale = 2.0f;
  TestDriver d(static_cast<uint32_t>(p->width * scale), static_cast<uint32_t>(p->height * scale), scale);
  panel::PanelHost* host = nullptr;
  auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g, false),
                                                      panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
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

}  // namespace

TEST_CASE("render: stock-utility-panel, stock-saturator-panel, stock-lfo-panel, stock-operator-panel (GU.10, 2x)") {
  checkImage("stock-utility-panel", presetPanelImage(doc::ModuleKind::Utility));
  checkImage("stock-saturator-panel", presetPanelImage(doc::ModuleKind::Saturator));
  checkImage("stock-lfo-panel", presetPanelImage(doc::ModuleKind::Lfo));
  checkImage("stock-operator-panel", presetPanelImage(doc::ModuleKind::Operator));
}

// DY.4 / EF.1: the Compressor's (the transfer curve, meters, GR jack, knobs, chips) and the Envelope Follower's (scope,
// Env jack, knobs, chips) panels on an audio track: "render: compressor-panel, …" below (PU.3: the sidechain folded).

// DY.6: the Limiter's panel on an audio track: the reduction and output meters, Gain / Ceiling / Release, Auto (on), the
// Lookahead (3 ms), Link (Stereo) and True Peak (Off) chips.
TEST_CASE("Compressor and Limiter panels: the Out meter's scale stands clear of the GR meter beside it (2x)") {
  for (const doc::ModuleKind k : {doc::ModuleKind::Compressor, doc::ModuleKind::Limiter}) {
    CAPTURE(static_cast<int>(k));
    // The two meters side by side (GR, Out), from the panel; the numbers stand left of Out's bars.
    const doc::BlockSet set = doc::moduleBlocks(k);
    std::vector<doc::PanelElement> meters;
    for (const doc::PanelElement& e : set.devices.front()->panel->elements)
      if (e.kind == "meter") meters.push_back(e);
    REQUIRE(meters.size() == 2);
    REQUIRE(meters[0].x + meters[0].w == doctest::Approx(meters[1].x));
    const Image img = presetPanelImage(k, true);
    // The brightest channel in column `x` over the 11 px about panel height `y`.
    auto brightest = [&](uint32_t x, float y) {
      int best = 0;
      for (int dy = -5; dy <= 5; ++dy) {
        const uint8_t* q = &img.rgba[(static_cast<size_t>(y * 2.0f + static_cast<float>(dy)) * img.width + x) * 4];
        best = std::max(best, std::max({int{q[0]}, int{q[1]}, int{q[2]}}));
      }
      return best;
    };
    // GR's bars and ticks end 1.3 units before the seam; the two columns after them are the ground, at a tick too (the
    // minus of "-12" lay there and read as the tick going on). 24: a stroke's edge may fade into them.
    const doc::PanelElement& out = meters[1];
    const auto seam = static_cast<uint32_t>(std::lround(out.x * 2.0f));
    const float quarter = out.h * 0.25f;
    for (int q = 1; q < 4; ++q) {
      CAPTURE(q);
      const float y = out.y + quarter * static_cast<float>(q);
      const int ground = brightest(seam, y - quarter * 0.5f);  // (between two ticks)
      CHECK(brightest(seam - 3, y) <= ground + 24);
      CHECK(brightest(seam - 2, y) <= ground + 24);
    }
  }
}

TEST_CASE("render: limiter-panel (DY.6, 2x)") {
  checkImage("limiter-panel", presetPanelImage(doc::ModuleKind::Limiter, true));
}

// EQ.3: PanelTarget::run — a structural edit an element asks for (the EQ's band ops) goes through the host's history as
// one undo step, a refused one leaves a notice; the EQ's band strip follows Mode and the chain tabs (chain A's columns
// show in Stereo whatever the tabs hold: panel.h kWhenHidden).
TEST_CASE("EQ.3 doc target: run() dispatches an op as one undo step (a refusal is a notice); the strip follows the tabs") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId t = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "A")).tracks.at(0);
  const doc::DeviceId eq = run(doc::ops::pasteBlocks(*st.current(), st.ids(), t, doc::moduleBlocks(doc::ModuleKind::Eq))).devices.at(0);
  test_blocks::openStrip(st, eq);  // EQ.7
  panel::GroupPanelFace face(panel::docPanelSource(ctx, eq, false), panel::makeDocPanelTarget(ctx, eq, []() -> Widget* { return nullptr; }));
  face.sync();
  panel::PanelTarget& target = face.target();
  // The Type menus of chain c's bands (EQ.4: `bandtype` glyph menus): their elements' indices.
  auto typeMenus = [&](uint32_t c) {
    std::vector<size_t> out;
    const std::optional<doc::EqInfo> e = doc::eqInfo(*ctx.doc(), eq);
    REQUIRE(e.has_value());
    for (const doc::BandInfo& b : e->bands[c])
      for (size_t i = 0; i < face.elementCount(); ++i)
        if (face.element(i).desc().kind == "bandtype" && face.element(i).desc().binding() != nullptr &&
            face.element(i).desc().binding()->device == b.type)
          out.push_back(i);
    CHECK(out.size() == e->bands[c].size());
    return out;
  };
  auto allShown = [&](const std::vector<size_t>& v, bool want) {
    for (const size_t i : v) CHECK(face.shown(i) == want);
  };
  REQUIRE(typeMenus(0).size() == 4);
  allShown(typeMenus(0), true);
  // run(): one step through the store.
  const size_t h0 = st.history().cursor();
  CHECK(target.run([&](const doc::Project& p, doc::IdSource& ids) { return doc::ops::addBand(p, ids, eq, 0, 4, 3000.0, 2.0); }));
  CHECK(st.history().cursor() == h0 + 1);
  face.sync();
  CHECK(typeMenus(0).size() == 5);
  // Split to L/R through run(): B is A's copy; the tabs (Edit Chain) at A show A's columns only.
  CHECK(target.run([&](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setEqMode(p, ids, eq, doc::EqMode::LeftRight); }));
  CHECK(st.history().cursor() == h0 + 2);
  face.sync();
  allShown(typeMenus(0), true);
  allShown(typeMenus(1), false);
  const doc::DeviceId editChain = doc::eqInfo(*ctx.doc(), eq)->editChain;
  const doc::Binding tabs = doc::controlBinding(editChain, std::string(doc::kValueParam));
  target.setOnce(tabs, 1.0, "tab B");
  face.sync();
  allShown(typeMenus(0), false);
  allShown(typeMenus(1), true);
  // Stereo: the tabs hide, chain A's columns show although Edit Chain still says B.
  CHECK(target.run([&](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setEqMode(p, ids, eq, doc::EqMode::Stereo); }));
  face.sync();
  allShown(typeMenus(0), true);
  allShown(typeMenus(1), false);
  // A refused op: false, nothing recorded, the reason in the status line.
  for (uint32_t i = 5; i < doc::kMaxBandsPerChain; ++i)
    CHECK(target.run([&](const doc::Project& p, doc::IdSource& ids) { return doc::ops::addBand(p, ids, eq, 0, 4, 100.0 * i, 0.0); }));
  const size_t full = st.history().cursor();
  CHECK_FALSE(target.run([&](const doc::Project& p, doc::IdSource& ids) { return doc::ops::addBand(p, ids, eq, 0, 4, 500.0, 0.0); }));
  CHECK(st.history().cursor() == full);
  CHECK(ctx.status().find(std::to_string(doc::kMaxBandsPerChain)) != std::string::npos);
  // The panel binds only blocks of the EQ.
  CHECK(doc::bindingsProblem(doc::findTrackPtr(*ctx.doc(), t)->devices, eq, *doc::findDevice(*ctx.doc(), eq).device->panel) == "");
}

// FX.1: Auto Pan and Auto Filter on an audio track: the LFO's panel embedded in each, Auto Pan's Mode / Amount / Invert /
// Stereo Phase / Spin beside it; Auto Filter's band curve, type, frequency, Q, stages (from the EQ Band's panel), Drive,
// Dry/Wet, LFO and Env amounts, the Envelope Follower's Attack / Release / sidechain picker, the LFO under them.
TEST_CASE("render: auto-pan-panel (FX.1, 2x)") {
  checkImage("auto-pan-panel", presetPanelImage(doc::ModuleKind::AutoPan, true));
}

// FX.2: Chorus-Ensemble and Phaser-Flanger (the LFO's panel embedded; the Phaser-Flanger also the Envelope Follower's
// Attack / Release / sidechain) and EQ Three (three gains with kill buttons, the crossover frequencies, the slope chips).
TEST_CASE("render: chorus-panel, eq-three-panel (FX.2, 2x)") {
  checkImage("chorus-panel", presetPanelImage(doc::ModuleKind::ChorusEnsemble, true));
  checkImage("eq-three-panel", presetPanelImage(doc::ModuleKind::EqThree, true));
}

// PU.1 (docs/plans/PU.md): the Phaser-Flanger's condensed panel on an audio track, in a plain tree at 2x, the driver
// following the panel's shown size (fit: the folded Envelope section taken out). Element ids are the builder's
// (modules.cpp phaserFlangerBlocks): the mode tabs 2, Notches 3, Center 4, Spread 5, Feedback 6 / 9, Ø 7 / 10, Time 8,
// the Envelope fold 17, Env Amount 18.
namespace {

constexpr uint32_t kPfTabs = 2, kPfNotches = 3, kPfCenter = 4, kPfFeedbackP = 6, kPfInvertP = 7, kPfTime = 8, kPfFeedbackF = 9,
                   kPfInvertF = 10, kPfFold = 17, kPfEnvAmount = 18;

struct ModuleRig {
  FakeTransport port;
  ViewContext ctx{port};
  std::unique_ptr<TestDriver> d;
  panel::PanelHost* host = nullptr;
  doc::DeviceId g;
  // `strip`: the module's whole face (BR21.B: Mix and OS under its panel); else the panel alone.
  explicit ModuleRig(doc::ModuleKind kind = doc::ModuleKind::PhaserFlanger, bool strip = false) {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto run = [&](const doc::ops::EditResult& e) {
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(st.dispatch(e->command).ok());
      return *e;
    };
    const doc::TrackId t = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Keys")).tracks.at(0);
    const doc::ModuleInfo* m = nullptr;
    for (const doc::ModuleInfo& i : doc::moduleInfos())
      if (i.kind == kind) m = &i;
    REQUIRE(m != nullptr);
    g = run(doc::ops::addDevice(*st.current(), st.ids(), t, std::string(doc::kModuleItemPrefix) + std::string(m->key),
                                doc::DeviceKind::AudioEffect)).devices.at(0);
    const doc::Device* gd = doc::findDevice(*ctx.doc(), g).device;
    REQUIRE(gd != nullptr);
    REQUIRE(gd->panel != nullptr);
    if (kind == doc::ModuleKind::PhaserFlanger || kind == doc::ModuleKind::AutoFilter || kind == doc::ModuleKind::Compressor ||
        kind == doc::ModuleKind::EnvelopeFollower)
      CHECK(gd->panel->fit);  // (PU.1 / PU.2: an Envelope fold; PU.3: a Sidechain fold)
    CHECK(doc::bindingsProblem(doc::findTrackPtr(*ctx.doc(), t)->devices, g, *gd->panel) == "");
    d = std::make_unique<TestDriver>(static_cast<uint32_t>(gd->panel->width * 2.0f), static_cast<uint32_t>((gd->panel->height + (strip ? doc::kStripH : 0.0f)) * 2.0f), 2.0f);
    auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g, strip),
                                                        panel::makeDocPanelTarget(ctx, g, [this]() -> Widget* { return host; }));
    if (strip) {  // (a layer over it: the OS menu opens there)
      auto& root = d->setRoot<Widget>("root");
      host = &root.add<panel::PanelHost>("panel", std::move(face));
      host->setSize(ui::Length::flex(1), ui::Length::flex(1));
      root.add<ui::OverlayLayer>("overlay");
    } else {
      host = &d->setRoot<panel::PanelHost>("panel", std::move(face));
    }
    d->tree().layoutNow();
    d->step();
  }
  ~ModuleRig() { d->tree().setRoot(std::make_unique<Widget>()); }
  panel::GroupPanelFace& face() const { return static_cast<panel::GroupPanelFace&>(host->face()); }
  size_t at(uint32_t id) const {
    const int32_t i = face().indexOf(id);
    REQUIRE(i >= 0);
    return static_cast<size_t>(i);
  }
  bool shown(uint32_t id) const { return face().shown(at(id)); }
  const panel::Element& el(uint32_t id) const { return face().element(at(id)); }
  // A click at element-local point (fx, fy) of element `id` (fractions of its rect), through the host.
  void click(uint32_t id, float fx, float fy) {
    const Rect r = el(id).rect();
    d->click(host->transform().map({r.x0 + fx * (r.x1 - r.x0), r.y0 + fy * (r.y1 - r.y0)}));
    d->step();
  }
  void clickMode(int mode) { click(kPfTabs, (static_cast<float>(mode) + 0.5f) / 3.0f, 0.5f); }
  int mode() const { return static_cast<int>(el(kPfTabs).selection(face().target()).value_or(-1.0)); }
  Image render() {
    face().sync();
    const Vec2 s = face().worldSize();
    d->resize(static_cast<uint32_t>(std::lround(s.x * 2.0f)), static_cast<uint32_t>(std::lround(s.y * 2.0f)), 2.0f);
    d->tree().layoutNow();
    REQUIRE(d->enableGpu().ok());
    d->advance(0.1);
    auto img = d->render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
};

// PU.3: the Compressor's ids (modules.cpp compressorBlocks; its sidechain section sidechainPanel, id0 19) and the
// Utility's (utilityBlocks).
constexpr uint32_t kCompFold = 19, kCompOn = 21, kCompSource = 22, kCompGain = 23, kCompEq = 25, kCompEqFreq = 26, kCompListen = 27,
                   kCompThreshold = 5;
constexpr uint32_t kUtMono = 6, kUtMidSide = 7, kUtWidth = 8, kUtMs = 9, kUtBalance = 10, kUtGain = 11;

}  // namespace

TEST_CASE("PU.3 Compressor panel (real dispatch): the Sidechain section is folded (fit: shorter), opens on its header, "
          "shows EQ's frequency only while EQ is on, and its header lights while Sidechain is on") {
  ModuleRig r(doc::ModuleKind::Compressor);
  const doc::DocumentStore& st = r.ctx.store();
  r.face().sync();
  const float folded = r.face().worldSize().y;
  CHECK(r.shown(kCompThreshold));
  for (const uint32_t id : {kCompOn, kCompSource, kCompGain, kCompEq, kCompEqFreq, kCompListen}) CHECK_FALSE(r.shown(id));
  const uint64_t unlit = r.el(kCompFold).liveKey(r.face().target());
  // Open (view state: no undo step): the section shows, the panel grows; EQ's frequency waits for EQ.
  const size_t h0 = st.history().cursor();
  r.click(kCompFold, 0.1f, 0.5f);
  r.face().sync();
  CHECK(r.face().worldSize().y > folded + 50.0f);
  CHECK(st.history().cursor() == h0);
  for (const uint32_t id : {kCompOn, kCompSource, kCompGain, kCompEq, kCompListen}) CHECK(r.shown(id));
  CHECK_FALSE(r.shown(kCompEqFreq));
  r.click(kCompEq, 0.5f, 0.5f);
  CHECK(st.history().cursor() == h0 + 1);
  CHECK(r.shown(kCompEqFreq));
  // Sidechain On: folded again, the header is lit.
  r.click(kCompOn, 0.5f, 0.5f);
  CHECK(st.history().cursor() == h0 + 2);
  r.click(kCompFold, 0.1f, 0.5f);
  r.face().sync();
  CHECK(r.face().worldSize().y == doctest::Approx(folded));
  CHECK_FALSE(r.shown(kCompOn));
  CHECK(r.el(kCompFold).liveKey(r.face().target()) != unlit);
}

TEST_CASE("BR21.E Utility panel (real dispatch): Mono greys Width / Mid/Side and its switch (shown, still live); "
          "Mid/Side swaps Width for Mid/Side in one slot") {
  ModuleRig r(doc::ModuleKind::Utility);
  CHECK(r.shown(kUtWidth));
  CHECK_FALSE(r.shown(kUtMs));
  CHECK(r.shown(kUtMidSide));
  r.click(kUtMidSide, 0.5f, 0.5f);
  CHECK_FALSE(r.shown(kUtWidth));
  CHECK(r.shown(kUtMs));
  CHECK(r.el(kUtMs).rect().x0 == doctest::Approx(r.el(kUtWidth).rect().x0));
  // Under the mono controls; Gain over Balance.
  CHECK(r.el(kUtMs).rect().y0 > r.el(kUtMidSide).rect().y1);
  CHECK(r.el(kUtBalance).rect().x0 == doctest::Approx(r.el(kUtGain).rect().x0));
  CHECK(r.el(kUtBalance).rect().y0 > r.el(kUtGain).rect().y1);
  std::vector<Rect> changed;
  (void)r.face().changedRects(changed);  // (what is shown now)
  r.click(kUtMono, 0.5f, 0.5f);
  CHECK(r.shown(kUtMs));
  CHECK(r.shown(kUtMidSide));
  CHECK(r.shown(kUtBalance));
  // Still a control while greyed: the switch flips.
  r.click(kUtMidSide, 0.5f, 0.5f);
  CHECK(r.shown(kUtWidth));
}

// PU.3: the dynamics goldens through the rig (the shown size: fit), folded and the Compressor open.
TEST_CASE("render: compressor-panel, compressor-panel-open, envelope-follower-panel (PU.3: sidechain folded; 2x)") {
  {
    ModuleRig r(doc::ModuleKind::Compressor);
    checkImage("compressor-panel", r.render());
    r.click(kCompFold, 0.1f, 0.5f);
    r.click(kCompEq, 0.5f, 0.5f);
    checkImage("compressor-panel-open", r.render());
  }
  {
    ModuleRig r(doc::ModuleKind::EnvelopeFollower);
    checkImage("envelope-follower-panel", r.render());
  }
}

TEST_CASE("PU.1 Phaser-Flanger panel (real dispatch): the mode tabs show only the mode's knobs; the Envelope fold opens "
          "(the panel grows, the sidechain shows) and its header lights while Env Amount is not 0") {
  ModuleRig r;
  const doc::DocumentStore& st = r.ctx.store();
  // Phaser: Notches, Center, Spread, Feedback, Ø; no Time.
  CHECK(r.mode() == 0);
  for (const uint32_t id : {kPfNotches, kPfCenter, kPfFeedbackP, kPfInvertP}) CHECK(r.shown(id));
  for (const uint32_t id : {kPfTime, kPfFeedbackF, kPfInvertF}) CHECK_FALSE(r.shown(id));
  // Flanger: Time, Feedback, Ø packed left (Time in Notches' slot).
  const size_t h0 = st.history().cursor();
  r.clickMode(1);
  CHECK(r.mode() == 1);
  CHECK(st.history().cursor() == h0 + 1);
  for (const uint32_t id : {kPfTime, kPfFeedbackF, kPfInvertF}) CHECK(r.shown(id));
  for (const uint32_t id : {kPfNotches, kPfCenter, kPfFeedbackP, kPfInvertP}) CHECK_FALSE(r.shown(id));
  CHECK(r.el(kPfTime).rect().x0 == doctest::Approx(r.el(kPfNotches).rect().x0));
  // Doubler: Time alone (its comb has no feedback).
  r.clickMode(2);
  CHECK(r.mode() == 2);
  CHECK(r.shown(kPfTime));
  for (const uint32_t id : {kPfNotches, kPfFeedbackP, kPfFeedbackF, kPfInvertP, kPfInvertF}) CHECK_FALSE(r.shown(id));
  // The Envelope section: folded by default (Env Amount and the sidechain hidden), fit takes it out.
  r.face().sync();
  const float folded = r.face().worldSize().y;
  size_t source = 0;
  for (size_t i = 0; i < r.face().elementCount(); ++i)
    if (r.face().element(i).desc().kind == "cablesource") source = i;
  REQUIRE(source != 0);
  CHECK_FALSE(r.shown(kPfEnvAmount));
  CHECK_FALSE(r.face().shown(source));
  const uint64_t unlit = r.el(kPfFold).liveKey(r.face().target());
  // A click on its header unfolds it (view state: no undo step); the panel grows by the section.
  const size_t h1 = st.history().cursor();
  r.click(kPfFold, 0.1f, 0.5f);
  r.face().sync();
  CHECK(r.face().worldSize().y > folded + 50.0f);
  CHECK(r.shown(kPfEnvAmount));
  CHECK(r.face().shown(source));
  CHECK(st.history().cursor() == h1);
  // Env Amount dragged up (one undo step), folded again: the header's indicator is lit (its live key moves).
  const Rect k = r.el(kPfEnvAmount).rect();
  const Vec2 c = r.host->transform().map({(k.x0 + k.x1) * 0.5f, (k.y0 + k.y1) * 0.5f});
  r.d->drag(c, {c.x, c.y - 60.0f});
  r.d->step();
  CHECK(st.history().cursor() == h1 + 1);
  r.click(kPfFold, 0.1f, 0.5f);
  r.face().sync();
  CHECK(r.face().worldSize().y == doctest::Approx(folded));
  CHECK(r.el(kPfFold).liveKey(r.face().target()) != unlit);
  // Back to 0 (a double-click resets the knob; open, reset, fold): unlit again.
  r.click(kPfFold, 0.1f, 0.5f);
  r.face().sync();
  const Rect k2 = r.el(kPfEnvAmount).rect();
  r.d->doubleClick(r.host->transform().map({(k2.x0 + k2.x1) * 0.5f, (k2.y0 + k2.y1) * 0.5f}));
  r.d->step();
  r.click(kPfFold, 0.1f, 0.5f);
  r.face().sync();
  CHECK(r.el(kPfFold).liveKey(r.face().target()) == unlit);
}

// PU.1: every live glyph (pq/views/panel/glyphs.h) at v 0, 0.5 and 1, one per row (scale 1, each glyph 44 × 18 px).
namespace {
class GlyphSheet final : public Widget {
public:
  GlyphSheet() : Widget("glyphs") {}
  void paint(PaintContext& ctx) override {
    const Rect r = rect().toRect();
    ctx.dl.addRectFilled(r, rgba(22, 26, 30));
    FacePainter p(ctx.dl, {{r.x0, r.y0}, 1.0f});
    for (size_t i = 1; i < panel::kGlyphNames.size(); ++i) {
      const float row = static_cast<float>((i - 1) % 19), col = static_cast<float>((i - 1) / 19);
      for (int k = 0; k < 3; ++k) {
        const float x = 8.0f + col * 180.0f + static_cast<float>(k) * 56.0f, y = 6.0f + row * 26.0f;
        CHECK(panel::paintGlyph(p, panel::kGlyphNames[i], {x, y, x + 44.0f, y + 18.0f}, rgba(230, 232, 236), 0.5f * static_cast<float>(k), 1.3f));
      }
    }
    CHECK_FALSE(panel::paintGlyph(p, "none", {0, 0, 10, 10}, rgba(255, 255, 255), 0.5f));
    CHECK_FALSE(panel::paintGlyph(p, "no such glyph", {0, 0, 10, 10}, rgba(255, 255, 255), 0.5f));
  }
};
}  // namespace

TEST_CASE("render: panel-glyphs (PU.1: every live glyph at 0, 0.5, 1)") {
  TestDriver d(364, 502, 1.0f);
  d.setRoot<GlyphSheet>();
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.1);
  auto img = d.render();
  REQUIRE(img.ok());
  checkImage("panel-glyphs", *img);
  d.tree().setRoot(std::make_unique<Widget>());
}

// PU.1: the goldens — each mode folded, the Phaser open, and the header lit (Env Amount at +50 %, folded).
TEST_CASE("render: phaser-panel (PU.1: phaser / flanger / doubler folded, phaser open, envelope lit; 2x)") {
  {
    ModuleRig r;
    checkImage("phaser-panel", r.render());
    r.clickMode(1);
    checkImage("phaser-panel-flanger", r.render());
    r.clickMode(2);
    checkImage("phaser-panel-doubler", r.render());
  }
  {
    ModuleRig r;
    r.click(kPfFold, 0.1f, 0.5f);
    checkImage("phaser-panel-open", r.render());
  }
  {
    ModuleRig r;
    const doc::Binding* env = r.el(kPfEnvAmount).desc().binding();
    REQUIRE(env != nullptr);
    r.face().target().setOnce(*env, 0.75, "test");
    checkImage("phaser-panel-lit", r.render());
  }
}

// PU.2 (docs/plans/PU.md "PU.2"): the modulation / space panels. Elements found by kind and a text field (or a knob by
// its block's name), so the tests do not hang on the builders' ids.
namespace {

uint32_t idWhere(const ModuleRig& r, std::string_view kind, std::string_view field, std::string_view value) {
  for (size_t i = 0; i < r.face().elementCount(); ++i) {
    const doc::PanelElement& e = r.face().element(i).desc();
    if (e.kind == kind && e.text(field, "") == value) return e.id;
  }
  FAIL("no " << kind << " with " << field << " = " << value);
  return 0;
}
// The knob bound to the value block named `name`.
uint32_t knobNamed(const ModuleRig& r, std::string_view name) {
  for (size_t i = 0; i < r.face().elementCount(); ++i) {
    const doc::PanelElement& e = r.face().element(i).desc();
    if (e.kind != "knob" || e.binding() == nullptr) continue;
    const doc::Device* d = doc::findDevice(*r.ctx.doc(), e.binding()->device).device;
    if (d != nullptr && d->name == name) return e.id;
  }
  FAIL("no knob on " << name);
  return 0;
}

}  // namespace

TEST_CASE("PU.2 Auto Filter panel (real dispatch): the Envelope fold — folded by default (fit: shorter), a click opens "
          "Env Amount / Attack / Release / the sidechain; Env Amount off 0 lights the folded header") {
  ModuleRig r(doc::ModuleKind::AutoFilter);
  const uint32_t fold = idWhere(r, "fold", "title", "Envelope");
  const uint32_t env = knobNamed(r, "Env Amount");
  size_t source = 0;
  for (size_t i = 0; i < r.face().elementCount(); ++i)
    if (r.face().element(i).desc().kind == "cablesource") source = i;
  REQUIRE(source != 0);
  r.face().sync();
  const float folded = r.face().worldSize().y;
  CHECK_FALSE(r.shown(env));
  CHECK_FALSE(r.face().shown(source));
  CHECK(r.shown(knobNamed(r, "Drive")));
  const uint64_t unlit = r.el(fold).liveKey(r.face().target());
  const size_t h0 = r.ctx.store().history().cursor();
  r.click(fold, 0.1f, 0.5f);
  r.face().sync();
  CHECK(r.face().worldSize().y > folded + 50.0f);
  CHECK(r.shown(env));
  CHECK(r.face().shown(source));
  CHECK(r.ctx.store().history().cursor() == h0);
  const Rect k = r.el(env).rect();
  const Vec2 c = r.host->transform().map({(k.x0 + k.x1) * 0.5f, (k.y0 + k.y1) * 0.5f});
  r.d->drag(c, {c.x, c.y + 60.0f});  // down: a negative amount lights it too
  r.d->step();
  CHECK(r.ctx.store().history().cursor() == h0 + 1);
  r.click(fold, 0.1f, 0.5f);
  r.face().sync();
  CHECK(r.face().worldSize().y == doctest::Approx(folded));
  CHECK(r.el(fold).liveKey(r.face().target()) != unlit);
}

TEST_CASE("BR21.E Auto Filter panel (real dispatch): the type icons under the curve set the Type (Gain only for the types that "
          "have one); one LFO depth knob; the LFO fold opens the rest of the LFO") {
  ModuleRig r(doc::ModuleKind::AutoFilter);
  const uint32_t types = idWhere(r, "tabs", "items", doc::kBandTypeItems);
  const uint32_t fold = idWhere(r, "fold", "title", "LFO");
  for (size_t i = 0; i < r.face().elementCount(); ++i) CHECK(r.face().element(i).desc().kind != doc::kEmbedKind);
  CHECK(r.shown(knobNamed(r, "Q")));
  CHECK(r.shown(knobNamed(r, "Frequency")));
  CHECK(r.shown(knobNamed(r, "LFO Amount")));
  CHECK(r.shown(knobNamed(r, "Rate")));
  const uint32_t gain = knobNamed(r, "Gain"), jitter = knobNamed(r, "Jitter");
  CHECK_FALSE(r.shown(gain));
  r.click(types, 4.5f / 8.0f, 0.5f);  // Bell
  CHECK(r.el(types).selection(r.face().target()).value_or(-1.0) == 4.0);
  CHECK(r.shown(gain));
  r.face().sync();
  const Vec2 folded = r.face().worldSize();
  CHECK(folded.x <= 240.0f);
  CHECK(folded.y < 340.0f);
  CHECK_FALSE(r.shown(jitter));
  r.click(fold, 0.1f, 0.5f);
  r.face().sync();
  CHECK(r.shown(jitter));
  CHECK(r.shown(knobNamed(r, "Spin")));
  CHECK(r.face().worldSize().y > folded.y + 100.0f);
}

TEST_CASE("PU.2 Chorus-Ensemble panel (real dispatch): Vibrato keeps Feedback; no Dry/Wet knob (BR21.B: the strip's Mix)") {
  ModuleRig r(doc::ModuleKind::ChorusEnsemble);
  const uint32_t tabs = idWhere(r, "tabs", "items", "Classic|Ensemble|Vibrato");
  for (size_t i = 0; i < r.face().elementCount(); ++i) {
    const doc::PanelElement& e = r.face().element(i).desc();
    const doc::Device* d = e.binding() != nullptr ? doc::findDevice(*r.ctx.doc(), e.binding()->device).device : nullptr;
    CHECK_FALSE((e.kind == "knob" && d != nullptr && (d->name == "Dry/Wet" || doc::isGroupMixBlock(*d))));
  }
  r.face().sync();
  CHECK(r.face().worldSize().x <= 240.0f);  // BR21.E: compact, the rest of the LFO folded
  CHECK(r.face().worldSize().y < 270.0f);
  r.click(tabs, 2.5f / 3.0f, 0.5f);
  CHECK(r.el(tabs).selection(r.face().target()).value_or(-1.0) == 2.0);
  CHECK(r.shown(knobNamed(r, "Feedback")));
}

// BR21.B: the strip under every module's face, through the host.
TEST_CASE("BR21.B strip (real dispatch): Mix drags (one undo step, the face's elements live through it), OS picks 2x; a source "
          "has OS alone; a drag on the panel above crosses its edits") {
  {
    ModuleRig r(doc::ModuleKind::PhaserFlanger, true);
    const doc::DocumentStore& st = r.ctx.store();
    r.face().sync();
    const doc::DeviceLoc loc = doc::findDevice(*r.ctx.doc(), r.g);
    const doc::Device* m = doc::groupMixBlockOf(*loc.track, r.g);
    REQUIRE(m != nullptr);
    const doc::DeviceId mix = m->id;
    const auto units = [&] { return doc::valueBlockUnits(*doc::findDevice(*r.ctx.doc(), mix).device); };
    CHECK(r.shown(doc::kStripMixId));
    CHECK(r.shown(doc::kStripOsId));
    CHECK(r.el(doc::kStripMixId).rect().y0 > r.el(kPfFold).rect().y1);  // under the folded section
    const panel::Element* before = &r.el(doc::kStripMixId);
    const double at = units();
    const size_t h0 = st.history().cursor();
    const Rect s = r.el(doc::kStripMixId).rect();
    const Vec2 from = r.host->transform().map({(s.x0 + s.x1) * 0.5f, (s.y0 + s.y1) * 0.5f});
    r.d->drag(from, {from.x - 80.0f, from.y}, 8);
    r.d->step();
    CHECK(units() < at - 0.05);
    CHECK(st.history().cursor() == h0 + 1);
    CHECK(&r.el(doc::kStripMixId) == before);
    REQUIRE(r.ctx.undo());
    CHECK(units() == doctest::Approx(at));
    r.click(doc::kStripOsId, 0.5f, 0.5f);
    CHECK(r.d->press("Down") != KeyResult::Unhandled);  // 1×
    CHECK(r.d->press("Down") != KeyResult::Unhandled);  // 2×
    CHECK(r.d->press("Enter") != KeyResult::Unhandled);
    r.d->step();
    CHECK(doc::groupOversampleFactor(*doc::findDevice(*r.ctx.doc(), r.g).device) == 2);
    // A knob above it, dragged while the module is oversampled: one step.
    const size_t h1 = st.history().cursor();
    const Rect k = r.el(kPfCenter).rect();
    const Vec2 c = r.host->transform().map({(k.x0 + k.x1) * 0.5f, (k.y0 + k.y1) * 0.5f});
    r.d->drag(c, {c.x, c.y - 40.0f}, 8);
    r.d->step();
    CHECK(st.history().cursor() == h1 + 1);
  }
  {
    ModuleRig r(doc::ModuleKind::Lfo, true);
    CHECK(r.face().indexOf(doc::kStripMixId) < 0);
    CHECK(r.shown(doc::kStripOsId));
  }
}

// PU.2: the Auto Filter folded and open, the Chorus in Vibrato (the driver at the shown size, 2x).
TEST_CASE("render: auto-filter-panel (PU.2: folded, open), chorus-panel-vibrato") {
  {
    ModuleRig r(doc::ModuleKind::AutoFilter);
    checkImage("auto-filter-panel", r.render());
    r.click(idWhere(r, "fold", "title", "Envelope"), 0.1f, 0.5f);
    r.click(idWhere(r, "fold", "title", "LFO"), 0.1f, 0.5f);
    checkImage("auto-filter-panel-open", r.render());
  }
  {
    ModuleRig r(doc::ModuleKind::ChorusEnsemble);
    r.click(idWhere(r, "tabs", "items", "Classic|Ensemble|Vibrato"), 2.5f / 3.0f, 0.5f);
    checkImage("chorus-panel-vibrato", r.render());
  }
  {  // BR21.E: Mono greys Width and Mid/Side
    ModuleRig r(doc::ModuleKind::Utility);
    r.click(kUtMono, 0.5f, 0.5f);
    checkImage("utility-panel-mono", r.render());
  }
}

// BR22.H: the closed Auto Filter's Envelope section has a jack; with the LFO section above it folded the jack's pin hung
// under the panel, away from its (moved up) header. Every module with a jack: its pin is on the element as shown.
TEST_CASE("BR22.H jacks: under a folded section a jack's pin moves up with its element, for every stock module") {
  uint32_t jacks = 0, moved = 0;
  for (const doc::ModuleInfo& m : doc::moduleInfos()) {
    FakeTransport port;
    ViewContext ctx{port};
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    const auto made = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Lone");
    REQUIRE(made.ok());
    REQUIRE(st.dispatch(made->command).ok());
    const doc::DeviceId id = test_blocks::addModule(st, made->tracks.at(0), m.key);
    if (!id.valid()) continue;
    TestDriver d{1600, 900};
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE(s.ok());
    d.tree().layoutNow();
    project_patch::ProjectPatchView* v = findProjectPatch(**s);
    REQUIRE(v != nullptr);
    v->setPushAnimated(false);
    v->setShown(true, false);
    d.tree().layoutNow();
    const auto& pp = v->patch();
    const uint32_t k = pp.nodeOf(id);
    const doc::Device* g = doc::findDevice(*ctx.doc(), id).device;
    if (k >= pp.nodes.size() || g == nullptr || !g->hasPanel()) continue;
    const project_patch::Node& n = pp.nodes[k];
    const doc::FoldLayout f = doc::foldLayout(*g->panel, doc::foldOpenByDefault);
    CAPTURE(std::string(m.key));
    for (const auto* ports : {&n.inputs, &n.outputs})
      for (const project_patch::Port& q : *ports) {
        if (!q.jack) continue;
        const int32_t e = g->panel->indexOf(q.jackElement);
        REQUIRE(e >= 0);
        const doc::PanelElement& el = g->panel->elements[static_cast<size_t>(e)];
        const float y = f.folds ? f.y[static_cast<size_t>(e)] : el.y;
        ++jacks;
        if (y != el.y) ++moved;
        CHECK(q.jy == doctest::Approx((y + el.h * 0.5f) * n.scale).epsilon(0.001));
        CHECK(q.jy < n.h);
      }
  }
  CHECK(jacks > 10);
  CHECK(moved >= 1);
}

TEST_CASE("BR22.L automation menu: the knobs of a module inside a module are in the outer one's entry, named after the inner one") {
  int32_t nested = 0;
  for (const doc::ModuleInfo& m : doc::moduleInfos()) {
    CAPTURE(m.key);
    if (m.key.find("drum") != std::string_view::npos) continue;
    FakeTransport port;
    ViewContext ctx{port};
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    const auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "T");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    const auto added = doc::ops::addDevice(*st.current(), st.ids(), t->tracks.at(0), std::string(doc::kModuleItemPrefix) + std::string(m.key),
                                           m.instrument ? doc::DeviceKind::Instrument : doc::DeviceKind::AudioEffect, doc::kAppend);
    if (!added.ok()) continue;
    REQUIRE(st.dispatch(added->command).ok());
    const doc::Track& track = *doc::findTrackPtr(*ctx.doc(), t->tracks.at(0));
    std::unordered_map<uint32_t, const doc::Device*> byId;
    doc::forEachDeviceIn(track.devices, [&](const doc::Device& d) { byId.emplace(d.id.value, &d); });
    const auto up = [&](const doc::Device& d) -> const doc::Device* {
      const auto it = byId.find(d.group.value);
      return it != byId.end() ? it->second : nullptr;
    };
    for (const ParamChoice& c : paramChoices(*ctx.doc(), track, &devLib())) {
      if (c.param.kind != doc::ParamKind::DeviceParam) continue;
      const doc::Device* head = byId.at(c.head.value);
      for (const doc::Device* g = up(*head); g != nullptr; g = up(*g)) CHECK_MESSAGE(g->module.empty(), m.key << ": " << c.group << " / " << c.label);
      const doc::Device* inner = byId.at(c.param.owner);
      while (inner != nullptr && inner->module.empty()) inner = up(*inner);
      if (inner == nullptr || inner == head) continue;
      ++nested;
      CHECK_MESSAGE(c.label.find(": ") != std::string::npos, m.key << ": " << c.group << " / " << c.label);
      if (nested <= 12) MESSAGE(c.group << " / " << c.label);
    }
  }
  CHECK(nested > 0);
}

// BR21.G (ticket 2026-12-21_08-20-42): one track — instrument → Utility → Compressor. In the circuit, the Compressor's
// sidechain input is a jack on its (folded) Sidechain header: a cable dragged from the Utility's output onto it is one
// undo step, a forward wire of the track, and switches Sidechain On; the picker then names it ("This chain: Utility")
// and offers the chain's earlier points — real dispatch through the shell.
TEST_CASE("BR21.G sidechain (real dispatch): a cable dragged onto the Compressor's sidechain jack from earlier in the "
          "chain; the picker names it and lists the chain's earlier points") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId t = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Lone")).tracks.at(0);
  const doc::DeviceId util = test_blocks::addModule(st, t, "utility");
  const doc::DeviceId comp = test_blocks::addModule(st, t, "compressor");
  doc::DeviceId scGroup, on;
  for (const doc::Device* x : doc::groupMembers(doc::findTrackPtr(*ctx.doc(), t)->devices, comp)) {
    if (x->name == "Sidechain" && doc::isGroupDevice(*x)) scGroup = x->id;
    if (x->name == "Sidechain" && doc::isValueDevice(*x)) on = x->id;
  }
  REQUIRE(scGroup.valid());
  {  // BR22.H: a module's knob is named by itself and its module in the automation menus (it was "value").
    const doc::Device* threshold = nullptr;
    for (const doc::Device* x : doc::groupMembersDeep(doc::findTrackPtr(*ctx.doc(), t)->devices, comp))
      if (x->name == "Threshold" && doc::isValueDevice(*x)) threshold = x;
    REQUIRE(threshold != nullptr);
    const doc::ParamRef ref{doc::ParamKind::DeviceParam, threshold->id.value, doc::deviceParamHash(doc::kValueParam)};
    CHECK(paramShortName(*ctx.doc(), ref, &devLib()) == "Threshold");
    CHECK(paramName(*ctx.doc(), ref, &devLib()) == "Compressor: Threshold");
    // The chooser: the module's knobs under the module, none of its circuit's constants, no "value".
    int32_t found = 0;
    for (const ParamChoice& c : paramChoices(*ctx.doc(), *doc::findTrackPtr(*ctx.doc(), t), &devLib())) {
      if (c.param == ref) {
        ++found;
        CHECK(c.group == "Compressor");
        CHECK(c.label == "Threshold");
      }
      if (c.param.kind != doc::ParamKind::DeviceParam) continue;
      const doc::Device* x = doc::findDevice(*ctx.doc(), doc::DeviceId{c.param.owner}).device;
      REQUIRE(x != nullptr);
      const bool constant = doc::isValueDevice(*x) && x->name.empty();
      if (c.head == comp) CHECK_FALSE(constant);
      CHECK_MESSAGE(c.label != "value", c.group);
    }
    CHECK(found == 1);
  }
  TestDriver d{1600, 900};
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
  std::unique_ptr<Shell> shell = std::move(*s);
  d.tree().layoutNow();
  project_patch::ProjectPatchView* v = findProjectPatch(*shell);
  REQUIRE(v != nullptr);
  v->setPushAnimated(false);
  v->setShown(true, false);
  d.tree().layoutNow();
  {  // framed at zoom 1 on the two blocks
    const auto& pp = v->patch();
    const project_patch::Node& n = pp.nodes[pp.nodeOf(util)];
    circuit::CircuitCanvas::View cv;
    cv.zoom = 1.0;
    cv.x = n.x - 40.0;
    cv.y = n.y - 200.0;
    v->canvas().setView(cv);
    d.tree().layoutNow();
    d.step();
  }
  const std::optional<Vec2> out = v->outputPoint(util, "");
  const std::optional<Vec2> jack = v->inputPoint(scGroup, "");
  REQUIRE(out.has_value());
  REQUIRE(jack.has_value());
  const auto pin = v->canvas().pinAt(*jack);
  REQUIRE(pin.valid());
  CHECK(pin.input);
  const size_t h0 = st.history().cursor();
  d.drag(*out, *jack, 8);
  d.step();
  CHECK(st.history().cursor() == h0 + 1);
  const std::vector<doc::WireId> now = doc::ops::crossTrackWiresInto(*ctx.doc(), &devLib(), scGroup, std::string(doc::kMainPort));
  REQUIRE(now.size() == 1);
  CHECK(doc::findWire(*ctx.doc(), now[0])->from == util);
  REQUIRE(doc::findDevice(*ctx.doc(), on).device->param(doc::kValueParam) != nullptr);
  CHECK(doc::findDevice(*ctx.doc(), on).device->param(doc::kValueParam)->value == 1.0);  // the Sidechain switch on
  const std::vector<doc::ops::CableSource> src = doc::ops::cableSources(*ctx.doc(), t, scGroup);
  REQUIRE(src.size() >= 2);
  CHECK(src[0].own);
  CHECK(src[1].own);
  CHECK(src[1].block == util);
  // BR21.G2: the cable deleted by hand: Sidechain off in the same step.
  {
    const size_t h1 = st.history().cursor();
    uint32_t edge = UINT32_MAX;
    for (uint32_t k = 0; k < v->patch().edges.size(); ++k)
      if (v->patch().edges[k].wire == now[0]) edge = k;
    REQUIRE(edge != UINT32_MAX);
    REQUIRE(v->deleteCable(edge));  // (what Delete over the cable and its menu run)
    d.step();
    CHECK(st.history().cursor() == h1 + 1);
    CHECK(doc::ops::crossTrackWiresInto(*ctx.doc(), &devLib(), scGroup, std::string(doc::kMainPort)).empty());
    CHECK(doc::findDevice(*ctx.doc(), on).device->param(doc::kValueParam)->value == 0.0);
  }
  // BR21.G2: the picker through the canvas — the Compressor's Sidechain fold opened on its header, Source clicked: the
  // menu offers this chain's earlier points; "This chain: Utility" picked is one step, the cable back, Sidechain on.
  {
    const auto& pp = v->patch();
    const project_patch::Node& cn = pp.nodes[pp.nodeOf(comp)];
    circuit::CircuitCanvas::View cv;
    cv.zoom = 1.0;
    cv.x = cn.x - 40.0;
    cv.y = cn.y - 40.0;
    v->canvas().setView(cv);
    d.tree().layoutNow();
    d.step();
  }
  auto at = [&](uint32_t id, float fx, float fy) {
    const auto& pp = v->patch();
    const project_patch::Node& cn = pp.nodes[pp.nodeOf(comp)];
    const doc::PanelElement* e = doc::findDevice(*ctx.doc(), comp).device->panel->find(id);
    REQUIRE(e != nullptr);
    return v->canvas().toDevice({cn.x + (e->x + fx * e->w) * cn.scale, cn.y + (e->y + fy * e->h) * cn.scale});
  };
  d.click(at(kCompFold, 0.1f, 0.5f));
  d.step();
  d.tree().layoutNow();
  d.step();
  d.click(at(kCompSource, 0.5f, 0.7f));
  d.step();
  ui::Menu* menu = nullptr;
  for (size_t i = shell->overlay().childCount(); i-- > 0 && menu == nullptr;) menu = dynamic_cast<ui::Menu*>(&shell->overlay().child(i));
  REQUIRE(menu != nullptr);
  std::vector<std::string> labels;
  for (const ui::MenuItem& it : menu->items()) labels.push_back(it.label);
  CAPTURE(labels.size());
  CHECK(std::find(labels.begin(), labels.end(), "This chain: Pre FX") != labels.end());
  CHECK(std::find(labels.begin(), labels.end(), "This chain: Utility") != labels.end());
  const size_t h2 = st.history().cursor();
  views::test::clickMenuItem(d, shell->overlay(), "This chain: Utility");
  d.step();
  CHECK(st.history().cursor() == h2 + 1);
  const std::vector<doc::WireId> again = doc::ops::crossTrackWiresInto(*ctx.doc(), &devLib(), scGroup, std::string(doc::kMainPort));
  REQUIRE(again.size() == 1);
  CHECK(doc::findWire(*ctx.doc(), again[0])->from == util);
  CHECK(doc::findDevice(*ctx.doc(), on).device->param(doc::kValueParam)->value == 1.0);
  d.tree().setRoot(std::make_unique<Widget>());
}
