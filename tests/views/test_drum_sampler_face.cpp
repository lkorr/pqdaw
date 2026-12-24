// DR.1 (docs/plans/DR.md "DR.1"; pq/document/modules.h "the Drum Sampler", src/views/src/panel/drum_elements.cpp): the
// Drum Sampler's face — the 4 × 4 pad grid, the selected pad's role, choke group, Sampler face, Volume and Pan — in the
// shell's project patch view, every gesture through the window's events (window → canvas → panel face → element):
//   goldens   drum-sampler-face-empty / -kit (pads loaded, roles, pad 3 selected), 1x and 2x
//   click     a pad: selected (the per-pad controls and the embedded Sampler face follow), auditioned on its key
//             (TransportPort::auditionKey; louder higher on the pad), released with the pointer; an empty pad selects
//             without a sound; never an undo step
//   role      the role pill opens the radial menu of the roles; a pick is one undo step (Hat joins the hat choke group)
//   drop      an audio file dragged over a pad lights it; dropped, it is the pad's sample, the pad takes the file's
//             name and the role the name says — one undo step; several files load the following pads
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/drum_kit.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_instruments.h"
#include "pq/document/main_path.h"
#include "pq/library/scan.h"
#include "pq/media/wav_file.h"
#include "pq/ui/drag.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/radial_menu.h"
#include "pq/ui/test_driver.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/sample_picker.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/panel_window.h"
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

std::string u8(const std::filesystem::path& p) {
  const std::u8string s = p.u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// A short decaying tone, mono 48 kHz, named `name` (the name is what a pad's role is guessed from).
std::string hitWav(const std::string& name, double hz = 180.0) {
  const std::filesystem::path dir(views::test::tempDir("drum_face_" + name));  // (a directory per file: tempDir starts empty)
  const size_t n = 9600;
  std::vector<std::vector<float>> ch(1, std::vector<float>(n, 0.0f));
  for (size_t i = 0; i < n; ++i) {
    const double t = static_cast<double>(i) / 48000.0;
    ch[0][i] = static_cast<float>(0.8 * std::exp(-18.0 * t) * std::sin(2.0 * std::numbers::pi * hz * t));
  }
  const std::filesystem::path p = dir / name;
  REQUIRE(media::writeWav(p, ch, 48000).ok());
  return u8(p);
}

struct DrumProject {
  doc::TrackId track;
  doc::DeviceId group;
};
DrumProject buildDrumProject(doc::DocumentStore& st) {
  DrumProject r;
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Drums");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  r.track = t->tracks[0];
  std::vector<doc::DeviceId> heads;
  for (const doc::Device* d : doc::mainPath(*st.current(), *doc::findTrackPtr(*st.current(), r.track)).blocks) heads.push_back(d->id);
  if (!heads.empty()) {
    auto e = doc::ops::deleteDevices(*st.current(), heads);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
  }
  auto e = doc::ops::addDevice(*st.current(), st.ids(), r.track, std::string(doc::kModuleItemPrefix) + "drum_sampler",
                               doc::DeviceKind::Instrument, 0);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(st.dispatch(e->command).ok());
  r.group = e->devices.at(0);
  return r;
}

doc::DrumKit kitOf(const doc::Project& p, doc::DeviceId group) {
  std::optional<doc::DrumKit> k = doc::drumKitOf(p, group);
  REQUIRE(k.has_value());
  REQUIRE(k->pads.size() == doc::kDrumPads);
  return *k;
}

// Pad `k` loaded with a sample named `name` (a table entry, the Sampler's sample, the pad's name and guessed role).
void loadPad(doc::DocumentStore& st, doc::DeviceId group, uint32_t k, const std::string& name) {
  const std::string path = hitWav(name + ".wav");
  doc::SampleRef s;
  s.id = st.ids().sample();
  s.path = path;
  s.size = std::filesystem::file_size(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size())));
  s.frames = 9600;
  s.rate = 48000.0;
  s.channels = 1;
  s.displayName = name;
  REQUIRE(st.dispatch(doc::Command{doc::AddSample{s}}).ok());
  const doc::DrumPad pad = kitOf(*st.current(), group).pads.at(k);
  auto a = doc::ops::setSamplerSample(*st.current(), pad.sampler, s.id, std::nullopt, {});
  REQUIRE(a.ok());
  REQUIRE(st.dispatch(a->command).ok());
  auto b = doc::ops::namePadFromFile(*st.current(), pad.chain, name + ".wav");
  REQUIRE(b.ok());
  if (!b->empty()) REQUIRE(st.dispatch(b->command).ok());
}

uint32_t elementOfKind(const doc::Project& p, doc::DeviceId group, std::string_view kind) {
  const doc::Device* g = doc::findDevice(p, group).device;
  REQUIRE(g != nullptr);
  REQUIRE(g->hasPanel());
  for (const doc::PanelElement& e : g->panel->elements)
    if (e.kind == kind) return e.id;
  FAIL("no element of kind " << kind);
  return 0;
}

// The group's panel in a plain tree (the goldens).
struct Standalone {
  FakeTransport port;
  ViewContext ctx{port};
  DrumProject ids;
  TestDriver d;
  panel::PanelHost* host = nullptr;
  explicit Standalone(float scale)
      : d(static_cast<uint32_t>(doc::kDrumFaceW * scale), static_cast<uint32_t>(doc::kDrumFaceH * scale), scale) {
    ctx.setDeviceLibrary(&devLib());
    ids = buildDrumProject(ctx.store());
  }
  void show() {
    auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, ids.group, false),
                                                        panel::makeDocPanelTarget(ctx, ids.group, [this]() -> Widget* { return host; }));
    host = &d.setRoot<panel::PanelHost>("panel", std::move(face));
    d.tree().layoutNow();
  }
  ~Standalone() { d.tree().setRoot(std::make_unique<Widget>()); }
  panel::GroupPanelFace& face() const { return static_cast<panel::GroupPanelFace&>(host->face()); }
  Image render() {
    REQUIRE(d.enableGpu().ok());
    d.advance(0.1);
    auto img = d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
};

// The project in the shell's project patch view, the Drum Sampler closed (drawn as its panel) at zoom 1.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  DrumProject ids;
  uint32_t pads = 0, role = 0, embed = 0;
  Ui() {
    ctx.setDeviceLibrary(&devLib());
    ids = buildDrumProject(ctx.store());
    pads = elementOfKind(*ctx.doc(), ids.group, doc::kDrumPadsKind);
    role = elementOfKind(*ctx.doc(), ids.group, doc::kDrumRoleKind);
    embed = elementOfKind(*ctx.doc(), ids.group, doc::kEmbedKind);
    ctx.setDetailVisible(false);
    REQUIRE(d.enableGpu().ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().setGroupOpen(ids.group, false);
    d.tree().layoutNow();
    frame();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const Node& node() const {
    const uint32_t n = view().patch().nodeOf(ids.group);
    REQUIRE(n != kNone);
    return view().patch().nodes[n];
  }
  void frame() {
    const Node& n = node();
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = n.x - 60.0;
    v.y = n.y - 60.0;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  panel::GroupPanelFace& face() const {
    const uint32_t mn = view().patch().nodeOf(ids.group);
    REQUIRE(mn != kNone);
    Face* f = view().canvas().panelOn(view().scene().sceneNode[mn]);
    REQUIRE(f != nullptr);
    auto* g = dynamic_cast<panel::GroupPanelFace*>(f);
    REQUIRE(g != nullptr);
    (void)g->sync();
    return *g;
  }
  Rect rectOf(uint32_t id) const {
    panel::GroupPanelFace& f = face();
    const int32_t i = f.indexOf(id);
    REQUIRE(i >= 0);
    return f.element(static_cast<size_t>(i)).rect();
  }
  bool shown(uint32_t id) const {
    panel::GroupPanelFace& f = face();
    const int32_t i = f.indexOf(id);
    REQUIRE(i >= 0);
    return f.shown(static_cast<size_t>(i));
  }
  Vec2 at(uint32_t id, float fx = 0.5f, float fy = 0.5f) const {
    const Rect r = rectOf(id);
    const Node& n = node();
    return view().canvas().toDevice({n.x + r.x0 + (r.x1 - r.x0) * fx, n.y + r.y0 + (r.y1 - r.y0) * fy});
  }
  // Pad k's centre (fy: 0 its top … 1 its bottom), device px: four to a row, pad 0 bottom left.
  Vec2 pad(uint32_t k, float fy = 0.5f) const {
    const Rect g = rectOf(pads);
    const float w = doc::kDrumPadW, h = doc::kDrumPadH, gap = doc::kDrumPadGap;
    const uint32_t col = k % 4, row = 3 - k / 4;
    const Node& n = node();
    return view().canvas().toDevice({n.x + g.x0 + static_cast<float>(col) * (w + gap) + w * 0.5f,
                                     n.y + g.y0 + static_cast<float>(row) * (h + gap) + h * fy});
  }
  long picked() const { return std::lround(face().target().viewValue(pads, doc::kEmbedPickField, 0.0)); }
  doc::DrumKit kit() const { return kitOf(*ctx.doc(), ids.group); }
  size_t cursor() const { return ctx.store().history().cursor(); }
  RadialMenu* menu() const {
    OverlayLayer* o = OverlayLayer::of(view().canvas());
    return o != nullptr ? dynamic_cast<RadialMenu*>(o->top()) : nullptr;
  }
  uint32_t elementFor(doc::DeviceId device, std::string_view kind) const {  // the pad's own element (its choke, volume …)
    for (const doc::PanelElement& e : doc::findDevice(*ctx.doc(), ids.group).device->panel->elements)
      if (e.kind == kind && !e.bindings.empty() && e.bindings[0].device == device) return e.id;
    FAIL("no " << kind << " bound to the device");
    return 0;
  }
};

}  // namespace

TEST_CASE("render: drum-sampler-face-empty / -kit (DR.1: the pad grid, the selected pad's role, choke, Sampler face, "
          "Volume and Pan; 1x and 2x)") {
  for (const float scale : {1.0f, 2.0f}) {
    const std::string suffix = scale == 1.0f ? "" : "-2x";
    {
      Standalone s(scale);
      s.show();
      checkImage("drum-sampler-face-empty" + suffix, s.render());
    }
    {
      Standalone s(scale);
      loadPad(s.ctx.store(), s.ids.group, 0, "Kick 01");
      loadPad(s.ctx.store(), s.ids.group, 1, "Snare");
      loadPad(s.ctx.store(), s.ids.group, 2, "Closed Hat");
      loadPad(s.ctx.store(), s.ids.group, 3, "Open Hat long");
      loadPad(s.ctx.store(), s.ids.group, 6, "Floor Tom");
      loadPad(s.ctx.store(), s.ids.group, 12, "Crash");
      s.show();
      s.face().target().setViewValue(elementOfKind(*s.ctx.doc(), s.ids.group, doc::kDrumPadsKind), doc::kEmbedPickField, 3.0);
      (void)s.render();  // (the embedded face follows the pick at its first paint; its waveform's overview arrives after)
      s.d.advance(0.3);
      checkImage("drum-sampler-face-kit" + suffix, s.render());
    }
    {  // DS.1: pad 1 (a kick) selected, its Sampler's chevron open: the full Sampler panel in the Drum Sampler
      Standalone s(scale);
      loadPad(s.ctx.store(), s.ids.group, 0, "Kick 01");
      const uint32_t embed = elementOfKind(*s.ctx.doc(), s.ids.group, doc::kEmbedKind);
      const doc::DrumKit kit = kitOf(*s.ctx.doc(), s.ids.group);
      uint32_t chevron = 0;
      for (const doc::PanelElement& e : doc::findDevice(*s.ctx.doc(), kit.pads[0].sampler).device->panel->elements)
        if (e.kind == doc::kFoldKind && e.text("look", "") == "chevron") chevron = e.id;
      REQUIRE(chevron != 0);
      s.ctx.store().view().panelWindows[s.ids.group.value].setFoldOpen(doc::embedFoldId(embed, chevron), true);
      s.show();
      (void)s.face().sync();
      const Vec2 ws = s.face().worldSize();
      CHECK(ws.x == doctest::Approx((doc::kDrumFaceW - doc::kSamplerFaceW) * 0.5f + doc::kSamplerPanelW));
      CHECK(ws.y > doc::kDrumFaceH + 200.0f);
      s.d.tree().setViewport(static_cast<uint32_t>(std::ceil(ws.x * scale)), static_cast<uint32_t>(std::ceil(ws.y * scale)), UiScale(scale));
      s.d.tree().layoutNow();
      (void)s.render();
      s.d.advance(0.3);
      checkImage("drum-sampler-face-open" + suffix, s.render());
    }
  }
}

TEST_CASE("drum sampler face: a loaded pad's key is readable and its role ends before it (Open Hat, D#1)") {
  for (const float scale : {1.0f, 2.0f, 4.0f}) {
    CAPTURE(scale);
    Standalone s(scale);
    loadPad(s.ctx.store(), s.ids.group, 3, "Open Hat long");
    REQUIRE(kitOf(*s.ctx.doc(), s.ids.group).pads[3].role == doc::DrumRole::OpenHat);
    s.show();
    const Image img = s.render();
    // Pad 3 (bottom row, right): its foot line, inside the outline.
    const float x0 = doc::kDrumGridX + 3.0f * (doc::kDrumPadW + doc::kDrumPadGap), y1 = doc::kDrumGridY + 4.0f * doc::kDrumPadH + 3.0f * doc::kDrumPadGap;
    auto px = [&](int x, int y) { return &img.rgba[(static_cast<size_t>(y) * img.width + static_cast<size_t>(x)) * 4]; };
    auto lum = [](const uint8_t* q) {
      double l = 0.0;
      constexpr double kW[3] = {0.2126, 0.7152, 0.0722};
      for (int c = 0; c < 3; ++c) {
        const double v = q[c] / 255.0;
        l += kW[c] * (v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
      }
      return l;
    };
    // The role is amber, its soft edges too (red over blue by more than 28); the key and the pad's ground are not (14 and
    // 13), the key's strokes are lighter than the ground.
    const int left = static_cast<int>((x0 + 2.0f) * scale), right = static_cast<int>((x0 + doc::kDrumPadW - 2.0f) * scale);
    const int top = static_cast<int>((y1 - 8.0f) * scale), foot = static_cast<int>((y1 - 3.0f) * scale);
    const double ground = lum(px(static_cast<int>((x0 + doc::kDrumPadW * 0.5f) * scale), static_cast<int>((y1 - 10.5f) * scale)));
    int roleEnd = -1, keyStart = right;
    double best = 1.0;
    for (int x = left; x < right; ++x)
      for (int y = top; y < foot; ++y) {
        const uint8_t* q = px(x, y);
        if (q[0] - q[2] > 28) {
          roleEnd = std::max(roleEnd, x);
        } else if (const double c = (lum(q) + 0.05) / (ground + 0.05); c > 1.5) {
          keyStart = std::min(keyStart, x);
          best = std::max(best, c);
        }
      }
    CHECK(roleEnd > left);
    CHECK(keyStart < right);
    CHECK(keyStart > roleEnd + 1);  // a clear column between them at least
    if (scale >= 2.0f) CHECK(best >= 3.5);  // (strokes wide enough for nearly the ink's own colour, 4.3; it was 1.7)
  }
}

TEST_CASE("drum sampler face (DR.1, real dispatch): a click on a pad selects it (its controls and Sampler face follow) and "
          "auditions it on its key; an empty pad selects silently; never an undo step") {
  Ui u;
  loadPad(u.ctx.store(), u.ids.group, 5, "Tom");
  u.d.step();
  const doc::DrumKit kit = u.kit();
  const size_t h0 = u.cursor();
  // Pad 1 is selected to begin with: its choke / Volume / Pan show, pad 6's do not.
  CHECK(u.picked() == 0);
  CHECK(u.shown(u.elementFor(kit.pads[0].chain, "number")));
  CHECK(u.shown(u.elementFor(kit.pads[0].volume, "knob")));
  CHECK_FALSE(u.shown(u.elementFor(kit.pads[5].volume, "knob")));
  // A press on pad 6 (loaded), three quarters up: selected, one note of its key 41 on the kit's track.
  u.port.calls.clear();
  u.d.move(u.pad(5, 0.25f));
  u.d.down(u.pad(5, 0.25f));
  u.d.step();
  CHECK(u.picked() == 5);
  REQUIRE(u.port.calls.size() == 1);
  CHECK(u.port.calls[0].call == FakeTransport::Call::Audition);
  CHECK(u.port.calls[0].key == 41);
  CHECK(u.port.calls[0].tick == static_cast<Ticks>(u.ids.group.value));
  CHECK(u.port.calls[0].velocity == doctest::Approx(50.0f + 77.0f * 0.75f).epsilon(0.05));
  u.d.up(u.pad(5, 0.25f));
  u.d.step();
  REQUIRE(u.port.calls.size() == 2);
  CHECK(u.port.calls[1].call == FakeTransport::Call::ReleaseAuditions);
  // The embedded Sampler face follows: its knobs are pad 6's engine's now (pad 1's before).
  {
    panel::GroupPanelFace& f = u.face();
    const int32_t e = f.indexOf(u.embed);
    REQUIRE(e >= 0);
    bool six = false, one = false;
    f.element(static_cast<size_t>(e)).visitControls([&](const doc::Binding& b, const Rect&) {
      six = six || b.device == kit.pads[5].engine;
      one = one || b.device == kit.pads[0].engine;
    });
    CHECK(six);
    CHECK_FALSE(one);
  }
  CHECK(u.shown(u.elementFor(kit.pads[5].volume, "knob")));
  CHECK(u.shown(u.elementFor(kit.pads[5].pan, "knob")));
  CHECK(u.shown(u.elementFor(kit.pads[5].chain, "number")));
  CHECK_FALSE(u.shown(u.elementFor(kit.pads[0].volume, "knob")));
  // Lower on the pad is quieter.
  u.port.calls.clear();
  u.d.click(u.pad(5, 0.9f));
  u.d.step();
  REQUIRE(!u.port.calls.empty());
  CHECK(u.port.calls[0].velocity < 70.0f);
  // An empty pad (pad 16, top right): selected, no note.
  u.port.calls.clear();
  u.d.click(u.pad(15));
  u.d.step();
  CHECK(u.picked() == 15);
  for (const FakeTransport::Record& r : u.port.calls) CHECK(r.call != FakeTransport::Call::Audition);
  // The selected pad's Volume knob is the chain's: a drag on it moves that chain's volume (one undo step).
  CHECK(u.cursor() == h0);
  const uint32_t vol = u.elementFor(kit.pads[15].volume, "knob");
  const float before = doc::rackOf(*u.ctx.doc(), kit.pads[15].chain)->findChain(kit.pads[15].chain)->volumeDb;
  u.d.down(u.at(vol, 0.5f, 0.35f));
  u.d.move({u.at(vol, 0.5f, 0.35f).x, u.at(vol, 0.5f, 0.35f).y + 40.0f});
  u.d.up({u.at(vol, 0.5f, 0.35f).x, u.at(vol, 0.5f, 0.35f).y + 40.0f});
  u.d.step();
  CHECK(u.cursor() == h0 + 1);
  CHECK(doc::rackOf(*u.ctx.doc(), kit.pads[15].chain)->findChain(kit.pads[15].chain)->volumeDb < before - 1.0f);
  CHECK(u.picked() == 15);  // the selection survives the edit (the panel's target keeps it)
}

TEST_CASE("drum sampler face (DR.1, real dispatch): the role pill opens the radial menu of the roles; a pick is one undo "
          "step and Hat joins the hat choke group") {
  Ui u;
  u.d.click(u.pad(2));
  u.d.step();
  REQUIRE(u.picked() == 2);
  const doc::DeviceId chain = u.kit().pads[2].chain;
  const size_t h0 = u.cursor();
  u.d.click(u.at(u.role));
  RadialMenu* m = u.menu();
  REQUIRE(m != nullptr);
  u.d.advance(0.2);
  CHECK(u.cursor() == h0);
  CHECK(m->itemCount() == doc::kDrumRoleCount);
  CHECK(m->highlighted() == m->find("None"));
  const int32_t hat = m->find("Hat");
  REQUIRE(hat >= 0);
  REQUIRE(m->shown(hat));
  const Vec2 at = m->centreOf(hat);
  u.d.move(at);
  u.d.click(at);
  u.d.step();
  CHECK(u.menu() == nullptr);
  CHECK(u.cursor() == h0 + 1);
  CHECK(u.kit().pad(chain)->role == doc::DrumRole::Hat);
  CHECK(u.kit().pad(chain)->choke == doc::kHatChokeGroup);
  CHECK(u.picked() == 2);
  // By a typed filter: "sna" + Enter.
  u.d.click(u.at(u.role));
  REQUIRE(u.menu() != nullptr);
  u.d.advance(0.2);
  u.d.type("sna");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.kit().pad(chain)->role == doc::DrumRole::Snare);
  CHECK(u.kit().pad(chain)->choke == 0);
  CHECK(u.cursor() == h0 + 2);
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.kit().pad(chain)->role == doc::DrumRole::Hat);
  CHECK(u.kit().pad(chain)->choke == doc::kHatChokeGroup);
}

TEST_CASE("drum sampler face (DR.1, real dispatch): an audio file dropped on a pad is its sample — the pad takes the "
          "file's name and guessed role, one undo step; several files load the following pads") {
  Ui u;
  const std::string open = hitWav("Open Hat 03.wav", 900.0), kick = hitWav("BD hard.wav", 60.0), zap = hitWav("zap.wav", 400.0);
  const doc::DrumKit kit0 = u.kit();
  auto dropFiles = [&](std::vector<std::string> paths, Vec2 pos) {
    DragPayload p;
    p.kind = DragKind::Files;
    p.paths = std::move(paths);
    p.label = "sample";
    u.d.tree().dragEnter(std::move(p), {pos.x, pos.y - 3.0f}, 0);
    (void)u.d.tree().dragMove(pos, 0);
    CHECK(u.d.tree().dropTarget() == &u.view().canvas());
    CHECK(u.d.tree().dropFeedback().effect == DropEffect::Copy);
    u.d.step();
    return u.d.tree().dragDrop(pos, 0);
  };
  // Over pad 4: the hover names that pad's Sampler.
  {
    DragPayload p;
    p.kind = DragKind::Files;
    p.paths = {open};
    p.label = "sample";
    u.d.tree().dragEnter(std::move(p), u.pad(3), 0);
    (void)u.d.tree().dragMove(u.pad(3), 0);
    CHECK(u.view().sampleDropHover().on);
    CHECK(u.view().sampleDropHover().replace == kit0.pads[3].sampler);
    (void)u.d.tree().dragMove(u.pad(7), 0);
    CHECK(u.view().sampleDropHover().replace == kit0.pads[7].sampler);
    u.d.step();
    u.d.tree().dragExit();
    u.d.step();
  }
  const size_t h0 = u.cursor();
  const size_t blocks0 = doc::findTrackPtr(*u.ctx.doc(), u.ids.track)->devices.size();
  CHECK(dropFiles({open}, u.pad(3)) == DropEffect::Copy);
  u.d.step();
  CAPTURE(u.ctx.status());
  CHECK(u.cursor() == h0 + 1);
  CHECK(doc::findTrackPtr(*u.ctx.doc(), u.ids.track)->devices.size() == blocks0);  // no block added
  {
    const doc::DrumPad p = *u.kit().pad(kit0.pads[3].chain);
    CHECK(p.sample != 0);
    CHECK(p.name == "Open Hat 03");
    CHECK(p.role == doc::DrumRole::OpenHat);
    CHECK(p.choke == doc::kHatChokeGroup);
    const doc::SampleRef* s = doc::findSample(*u.ctx.doc(), doc::SampleId{p.sample});
    REQUIRE(s != nullptr);
    CHECK(s->displayName == "Open Hat 03");
  }
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(u.kit().pad(kit0.pads[3].chain)->sample == 0);
  CHECK(u.kit().pad(kit0.pads[3].chain)->role == doc::DrumRole::None);
  CHECK(u.kit().pad(kit0.pads[3].chain)->name == "Pad 4");
  // Two files on pad 9: pads 9 and 10, one step; a name that says nothing leaves the role alone.
  const size_t h1 = u.cursor();
  CHECK(dropFiles({kick, zap}, u.pad(8)) == DropEffect::Copy);
  u.d.step();
  CHECK(u.cursor() == h1 + 1);
  CHECK(u.kit().pads[8].name == "BD hard");
  CHECK(u.kit().pads[8].role == doc::DrumRole::Kick);
  CHECK(u.kit().pads[8].sample != 0);
  CHECK(u.kit().pads[9].name == "zap");
  CHECK(u.kit().pads[9].role == doc::DrumRole::None);
  CHECK(u.kit().pads[9].sample != 0);
  CHECK(u.kit().pads[9].sample != u.kit().pads[8].sample);
  CHECK(u.kit().pads[10].sample == 0);
  // DR.6: a pad that HAS a role keeps it — the open-hat file dropped on the Kick pad replaces its sample and its name,
  // not its role (it used to become an Open Hat: a pre-tagged kit lost its layout to file names).
  const size_t h2 = u.cursor();
  const uint32_t kickSample = u.kit().pads[8].sample;
  CHECK(dropFiles({open}, u.pad(8)) == DropEffect::Copy);
  u.d.step();
  CHECK(u.cursor() == h2 + 1);
  CHECK(u.kit().pads[8].name == "Open Hat 03");
  CHECK(u.kit().pads[8].sample != kickSample);
  CHECK(u.kit().pads[8].role == doc::DrumRole::Kick);
  CHECK(u.kit().pads[8].choke == 0);  // (nor the Hat choke group)
}

// BR.AF (ticket 2026-12-13_17-51-59): Tab over a sample slot in the circuit — a drum pad, the selected pad's Sampler well
// — opens the sample picker (the arrangement's: the library's samples) into that slot; typing filters, Enter loads it
// through the drop's path (the pad takes the file's name; one undo step). Tab elsewhere opens the node menu, whose
// Samples tab places a Sampler loaded with the pick. All through the window's events.
TEST_CASE("drum sampler face (BR.AF, real dispatch): Tab over a pad or the Sampler well picks a sample into it; the node menu's Samples tab places a Sampler") {
  Ui u;
  // A scanned library: three samples in a folder place.
  const std::string clap = hitWav("Clap Big.wav", 1200.0), kick = hitWav("Kick Deep.wav", 50.0), snare = hitWav("Snare Tight.wav", 300.0);
  const std::filesystem::path lib(views::test::tempDir("braf_lib"));
  for (const std::string& f : {clap, kick, snare}) {
    const std::filesystem::path src(std::u8string(reinterpret_cast<const char8_t*>(f.data()), f.size()));
    std::filesystem::copy_file(src, lib / src.filename(), std::filesystem::copy_options::overwrite_existing);
  }
  library::ScanRequest req;
  req.places = {{u8(lib), library::PlaceKind::Folder, "Lib"}};
  library::DiskSource disk;
  std::shared_ptr<const library::Index> index = library::rebuild(nullptr, req, disk, {}).index;
  REQUIRE(index != nullptr);
  REQUIRE(index->entryCount() == 3);
  u.ctx.library().setIndex(index);
  const doc::DrumKit kit0 = u.kit();
  OverlayLayer* overlay = OverlayLayer::of(u.view().canvas());
  REQUIRE(overlay != nullptr);
  auto picker = [&] { return dynamic_cast<SamplePicker*>(overlay->top()); };
  auto pickWith = [&](Vec2 at, std::string_view text) {
    u.d.move(at);
    u.d.step();
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.step();
    SamplePicker* m = picker();
    REQUIRE(m != nullptr);
    REQUIRE(u.d.type(text));
    m->waitForSearch();
    REQUIRE_FALSE(m->rows().empty());
    CHECK(m->highlighted() == 0);
    u.d.press("Return");
    u.d.step();
    CHECK(picker() == nullptr);
  };
  // Focus on the canvas (a click on empty canvas left of the block).
  // (u.node() each time: an edit rebuilds the model's nodes)
  u.d.click(u.view().canvas().toDevice({u.node().x - 30.0f, u.node().y + 20.0f}));
  u.d.step();
  // Pad 3: Tab, "clap", Enter.
  CHECK(u.view().sampleSlotAt(u.pad(2)) == kit0.pads[2].sampler);
  const size_t h0 = u.cursor();
  const size_t blocks0 = doc::findTrackPtr(*u.ctx.doc(), u.ids.track)->devices.size();
  pickWith(u.pad(2), "clap");
  CAPTURE(u.ctx.status());
  CHECK(u.cursor() == h0 + 1);
  CHECK(doc::findTrackPtr(*u.ctx.doc(), u.ids.track)->devices.size() == blocks0);
  CHECK(u.kit().pads[2].sample != 0);
  CHECK(u.kit().pads[2].name == "Clap Big");
  CHECK(u.kit().pads[3].sample == 0);
  // The selected pad's Sampler well (the embedded Sampler face): pad 6 selected, Tab over its well, "kick".
  u.d.click(u.pad(5));
  u.d.step();
  REQUIRE(u.picked() == 5);
  const Rect er = u.rectOf(u.embed);
  std::optional<Vec2> well;
  for (int iy = 1; iy < 40 && !well; ++iy)
    for (int ix = 1; ix < 40 && !well; ++ix) {
      const Vec2 p = u.view().canvas().toDevice({u.node().x + er.x0 + (er.x1 - er.x0) * ix / 40.0f, u.node().y + er.y0 + (er.y1 - er.y0) * iy / 40.0f});
      if (u.view().sampleSlotAt(p) == kit0.pads[5].sampler) well = p;
    }
  REQUIRE(well.has_value());
  const size_t h1 = u.cursor();
  pickWith(*well, "kick");
  CHECK(u.cursor() == h1 + 1);
  CHECK(u.kit().pads[5].sample != 0);
  CHECK(u.kit().pads[5].name == "Kick Deep");
  // Tab on empty canvas: the node menu; its Samples tab lists the samples; Enter places a Sampler loaded with one.
  const Vec2 empty = u.view().canvas().toDevice({u.node().x + u.node().w + 120.0f, u.node().y + 40.0f});
  REQUIRE(u.view().canvas().rect().contains(empty));
  CHECK_FALSE(u.view().sampleSlotAt(empty).valid());
  u.d.move(empty);
  u.d.step();
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  auto* menu = dynamic_cast<circuit::NodeMenu*>(overlay->top());
  REQUIRE(menu != nullptr);
  u.d.click({static_cast<float>(menu->tabRect(circuit::NodeTab::Samples).x + 20), static_cast<float>(menu->tabRect(circuit::NodeTab::Samples).y + 8)});
  u.d.step();
  REQUIRE(menu->tab() == circuit::NodeTab::Samples);
  REQUIRE(u.d.type("snare"));
  u.d.step();
  auto samplers = [&] {
    size_t k = 0;
    doc::forEachDeviceIn(doc::findTrackPtr(*u.ctx.doc(), u.ids.track)->devices, [&](const doc::Device& d) {
      if (doc::isMetaDevice(d) && doc::metaDeviceType(d) == "sampler") ++k;
    });
    return k;
  };
  const size_t h2 = u.cursor(), s0 = samplers();
  u.d.press("Return");
  u.d.step();
  CAPTURE(u.ctx.status());
  CHECK(u.cursor() == h2 + 1);
  CHECK(samplers() == s0 + 1);  // a new Sampler (beside the pads' own), loaded with the snare
  CHECK(u.kit().pads[2].name == "Clap Big");  // (the pads untouched)
}

// DS.1 (ticket 2026-12-13_17-54-42): the selected pad's Sampler face's chevron opens the pad's FULL Sampler panel in
// place (the embed grows to it at scale 1; Volume and Pan move under it; the block grows down and to the right) and
// closes it again — real dispatch. The open state is the Drum Sampler's view state, shared by every pad.
TEST_CASE("drum sampler face (DS.1, real dispatch): the Sampler chevron opens the pad's full Sampler panel; the block grows; it closes again") {
  Ui u;
  const doc::DrumKit kit = u.kit();
  const float w0 = u.node().w, h0 = u.node().h;
  const Rect e0 = u.rectOf(u.embed);
  const Rect v0 = u.rectOf(u.elementFor(kit.pads[0].volume, "knob"));
  CHECK(e0.x1 - e0.x0 == doctest::Approx(doc::kSamplerFaceW));
  // The chevron of the pad's Sampler face: its fold element in the Sampler's own panel.
  const doc::Device* s0 = doc::findDevice(*u.ctx.doc(), kit.pads[0].sampler).device;
  REQUIRE((s0 != nullptr && s0->panel != nullptr));
  const doc::PanelElement* chevron = nullptr;
  for (const doc::PanelElement& e : s0->panel->elements)
    if (e.kind == doc::kFoldKind && e.text("look", "") == "chevron") chevron = &e;
  REQUIRE(chevron != nullptr);
  const uint32_t chevronId = chevron->id;
  auto chevronAt = [&] {
    const Rect er = u.rectOf(u.embed);
    return u.view().canvas().toDevice({u.node().x + er.x0 + chevron->x + chevron->w * 0.5f, u.node().y + er.y0 + chevron->y + chevron->h * 0.5f});
  };
  const size_t h = u.cursor();
  u.d.click(chevronAt());
  u.d.step();
  u.d.tree().layoutNow();
  u.d.step();
  // Open: view state of the Drum Sampler (no undo step), the embed at the Sampler panel's full size, scale 1.
  const auto& views = u.ctx.store().view().panelWindows;
  REQUIRE(views.count(u.ids.group.value) == 1);
  CHECK(views.at(u.ids.group.value).foldOpen(doc::embedFoldId(u.embed, chevronId)) == std::optional<bool>(true));
  CHECK(u.cursor() == h);
  const Rect e1 = u.rectOf(u.embed);
  CHECK(e1.x1 - e1.x0 == doctest::Approx(doc::kSamplerPanelW));
  CHECK(e1.y1 - e1.y0 > 300.0f);
  CHECK(u.node().h > h0 + 200.0f);  // the block grew down …
  CHECK(u.node().w >= e1.x1 - 0.5f);  // … and holds the panel's width
  CHECK(u.node().w > w0);
  CHECK(u.face().worldSize().y == doctest::Approx(u.node().h).epsilon(0.02));
  // Volume and Pan moved under the open panel.
  const Rect v1 = u.rectOf(u.elementFor(kit.pads[0].volume, "knob"));
  CHECK(v1.y0 >= e1.y1 - 0.5f);
  CHECK(v1.y0 - v0.y0 == doctest::Approx((e1.y1 - e1.y0) - (e0.y1 - e0.y0)));
  // Another pad: still open (one state for the kit).
  u.d.click(u.pad(4));
  u.d.step();
  CHECK(u.picked() == 4);
  CHECK(u.rectOf(u.embed).y1 - u.rectOf(u.embed).y0 == doctest::Approx(e1.y1 - e1.y0));
  // The chevron again: closed, the block back to its size.
  u.d.click(chevronAt());
  u.d.step();
  u.d.tree().layoutNow();
  u.d.step();
  CHECK(views.at(u.ids.group.value).foldOpen(doc::embedFoldId(u.embed, chevronId)) == std::optional<bool>(false));
  CHECK(u.rectOf(u.embed).y1 - u.rectOf(u.embed).y0 == doctest::Approx(e0.y1 - e0.y0));
  CHECK(u.node().h == doctest::Approx(h0));
  CHECK(u.node().w == doctest::Approx(w0));
  CHECK(u.cursor() == h);
}

TEST_CASE("drum sampler face (DS.4, real dispatch): the Pitch from notes button switches every pad's group (one undo step)") {
  Ui u;
  const uint32_t sw = elementOfKind(*u.ctx.doc(), u.ids.group, doc::kDrumPitchKind);
  REQUIRE(sw != 0);
  CHECK(u.shown(sw));
  CHECK_FALSE(u.kit().pitchFromNotes());
  const size_t h = u.cursor();
  u.d.click(u.at(sw));
  u.d.step();
  CHECK(u.kit().pitchFromNotes());
  for (const doc::DrumPad& p : u.kit().pads) CHECK(p.notePitchOn);
  CHECK(u.cursor() == h + 1);
  u.d.click(u.at(sw));
  u.d.step();
  CHECK_FALSE(u.kit().pitchFromNotes());
  CHECK(u.cursor() == h + 2);
}
