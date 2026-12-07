// MX.6 (docs/plans/MX.md "MX.6 / MX.7"; MX.3 – MX.5 before it): the Math module's face.
//   - REAL DISPATCH in the shell's project patch view (the module spawns closed as its panel): a click on the equation
//     box types in it — Enter sets the equation (ops::setMathEquation: one undo step; undo restores the text, the sides
//     and the blocks), a text that does not parse changes nothing and leaves the box open, Esc cancels; a right-click
//     opens the radial menu of ready-made equations (the current one opened to): a pick by hovering a category then
//     clicking a leaf, and a pick by typing and Enter, each write that equation; the scene rebuilds inside the handler
//     and the rebuilt box answers again. A value typed into the A box is one undo step, a param write (no recompile).
//   - WHAT THE EQUATION SHOWS: Tolerance only while it has == or !=; the Out scope on a 0 / 1 scale while it gives a
//     gate; a row (jack, letter, value) per letter.
//   - TRACES: the Out scope is one consumer of the one trace tap; the feed is acquired at the first paint, never while
//     the face is not painted, and let go when painting stops.
//   - MX.4 JACKS: A, B and Out are the closed block's pins on the face's "jack" elements (present unwired, no orbit,
//     sockets in the scene); a cable dragged onto B wires B's input (one undo step), one from Out wires another block;
//     the scene rebuilt under a held cable (the equation set mid-drag) neither crashes nor loses the drop.
//   - GOLDENS (signals flowing: A a sine, B a slower sine, Out the equation's result, through a manual feed):
//     math-face-gt (A > B: the gate trace), math-face-clip (clip(A, B)), math-face-eq (A == B: Tolerance shown),
//     math-face-letters (four letters: the face grown), each at 1x and 2x.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/core/tap_ring.h"
#include "pq/document/devices.h"
#include "pq/document/edit_ops.h"
#include "pq/document/lower.h"
#include "pq/document/math_expr.h"
#include "pq/document/modules.h"
#include "pq/dsp/curve.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/radial_menu.h"
#include "pq/ui/test_driver.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/trace_scope.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

constexpr double kSr = 48000.0;
// The default face (A * B; modules.cpp mathPanel): the equation box 8, 8, 284 × 26; rows from y 42, 24 apart — the jack
// 8, y + 4, 10 × 10 and the value box 36, y, 60 × 18 —; Out's jack 145, 132.
constexpr Vec2 kEquation{150.0f, 21.0f};
constexpr Vec2 kValueA{66.0f, 51.0f};
constexpr Vec2 kValueB{66.0f, 75.0f};
constexpr Vec2 kJackA{13.0f, 51.0f}, kJackB{13.0f, 75.0f}, kJackOut{150.0f, 137.0f};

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

// A MIDI track with a Math module pasted (as the node menu does); its equation `equation`.
doc::DeviceId buildMath(doc::DocumentStore& st, std::string_view equation) {
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Math")).tracks.at(0);
  doc::IdSource local;
  doc::MathRoles l;
  const doc::ops::Edit e = run(doc::ops::pasteBlocks(*st.current(), st.ids(), track, doc::mathBlocks(local, {}, &l)));
  const doc::DeviceId g = e.devices.at(l.group.value - 1);
  if (equation != doc::kMathDefaultEquation) (void)run(doc::ops::setMathEquation(*st.current(), st.ids(), g, equation));
  return g;
}

std::string equationOf(const doc::Project& p, doc::DeviceId g) {
  const std::optional<doc::MathInfo> mi = doc::mathInfo(p, g);
  return mi ? mi->equation : std::string();
}

// The Math module in the shell's project patch view, the view at zoom 1 on it.
struct MathUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::DeviceId g;
  int structural = 0;
  ViewContext::Subscription sub;

  doc::DeviceId vca;  // MX.4: a VCA off the path (withVca); MX.5: or an Envelope Follower (withEf)

  explicit MathUi(bool withVca = false, bool withEf = false) {
    ctx.setDeviceLibrary(&devLib());
    g = buildMath(ctx.store(), doc::kMathDefaultEquation);
    if (withVca || withEf)
      vca = test_blocks::addModule(ctx.store(), doc::findDevice(*ctx.doc(), g).track->id, withEf ? "envelope_follower" : "vca",
                                   doc::ops::kOffPath);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    frame();
    d.tree().setFocus(&view().canvas());
    sub = ctx.subscribe([this](const doc::StoreEvent& e) { structural += e.before != e.after && e.changes.structural() ? 1 : 0; });
  }
  ~MathUi() {
    sub.reset();
    d.tree().setRoot(std::make_unique<Widget>());
  }
  void frame() {
    const Node& n = node();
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
  const Node& node() const {
    const uint32_t n = view().patch().nodeOf(g);
    REQUIRE(n != kNone);
    return view().patch().nodes[n];
  }
  Vec2 at(Vec2 local) const {
    const Node& n = node();
    return view().canvas().toDevice({n.x + local.x * n.scale, n.y + local.y * n.scale});
  }
  size_t history() const { return ctx.store().history().cursor(); }
  std::string equation() const { return equationOf(*ctx.doc(), g); }
  // A click on the equation box, its text deleted (the box opens on the stored text, the caret after it).
  void openBox() {
    const size_t n = equation().size();
    d.click(at(kEquation));
    for (size_t i = 0; i < n; ++i) d.press("Backspace");
  }
  // MX.4: where block `d`'s main input pin is now (device px), and whether it is on the canvas.
  std::optional<Vec2> mainInput(doc::DeviceId dev, bool& docked) const {
    const uint32_t i = view().patch().nodeOf(dev);
    if (i == kNone || view().patch().nodes[i].mainIn < 0) return std::nullopt;
    const Vec2 p = view().canvas().toDevice(view().canvas().portWorld(i, static_cast<uint32_t>(view().patch().nodes[i].mainIn), true));
    const ui::IRect r = view().canvas().rect();
    docked = p.x >= static_cast<float>(r.x) && p.y >= static_cast<float>(r.y) && p.x <= static_cast<float>(r.right()) &&
             p.y <= static_cast<float>(r.bottom());
    return p;
  }
  RadialMenu* menu() const {
    OverlayLayer* o = OverlayLayer::of(view().canvas());
    return o != nullptr ? dynamic_cast<RadialMenu*>(o->top()) : nullptr;
  }
  RadialMenu& open() {
    d.click(at(kEquation), mod::kNone, PointerButton::Right);
    RadialMenu* m = menu();
    REQUIRE(m != nullptr);
    d.advance(0.2);  // (past the open animation)
    return *m;
  }
  Vec2 bubble(std::string_view keyOrLabel) {
    RadialMenu* m = menu();
    REQUIRE(m != nullptr);
    const int32_t i = m->find(keyOrLabel);
    REQUIRE_MESSAGE(i >= 0, keyOrLabel);
    REQUIRE_MESSAGE(m->shown(i), keyOrLabel);
    return m->centreOf(i);
  }
};

// The panel target with the trace scopes' feed (as the app's lowering tap gives one).
class FeedTarget final : public panel::PanelTarget {
public:
  FeedTarget(std::unique_ptr<panel::PanelTarget> inner, devices::SpectrumFeed* feed) : in_(std::move(inner)), feed_(feed) {}
  const panel::BoundInfo& info(const doc::Binding& b) const override { return in_->info(b); }
  double position(const doc::Binding& b) const override { return in_->position(b); }
  std::string format(const doc::Binding& b, double p) const override { return in_->format(b, p); }
  std::optional<double> parse(const doc::Binding& b, std::string_view t) const override { return in_->parse(b, t); }
  void begin(const doc::Binding& b, const char* l) override { in_->begin(b, l); }
  void setPosition(const doc::Binding& b, double p) override { in_->setPosition(b, p); }
  void setCurve(const doc::Binding& b, const dsp::Curve& c) override { in_->setCurve(b, c); }
  void end() override { in_->end(); }
  void cancel() override { in_->cancel(); }
  void setOnce(const doc::Binding& b, double p, const char* l) override { in_->setOnce(b, p, l); }
  void reset(const doc::Binding& b) override { in_->reset(b); }
  uint64_t revision() const override { return in_->revision(); }
  const doc::Project* project() const override { return in_->project(); }
  devices::SpectrumFeed* traceFeed(const doc::PanelElement& e) override { return doc::elementTraces(e).empty() ? nullptr : feed_; }

private:
  std::unique_ptr<panel::PanelTarget> in_;
  devices::SpectrumFeed* feed_;
};

struct Clock {
  static double& now() {
    static double c = 100.0;
    return c;
  }
};

// The face alone in a plain tree (as Standalone does a panel), its scopes on a manual feed of the trace tap's four
// channels (beat, A, B, Out).
struct FaceRig {
  FakeTransport port;
  ViewContext ctx{port};
  doc::DeviceId g;
  TapRing tap{4, 1u << 16, 4096};
  devices::SpectrumFeed feed{tap, devices::AnalysisHub::config(kSr), devices::SpectrumFeed::Manual{}};
  std::unique_ptr<TestDriver> d;
  panel::GroupPanelFace* face = nullptr;
  uint64_t at = 0;
  double clock = 1.0;

  // inputScopes: the panel given two more trace scopes — the tap's first and second signal (A, B) beside the face's Out
  // scope —, as any panel can place them (trace_element.cpp).
  FaceRig(std::string_view equation, float scale, bool inputScopes = false) {
    MetaFace::setClock(+[]() -> double { return Clock::now(); });
    ctx.setDeviceLibrary(&devLib());
    g = buildMath(ctx.store(), equation);
    if (inputScopes) {
      doc::Panel wide = *doc::findDevice(*ctx.doc(), g).device->panel;
      const doc::PanelElement* out = nullptr;
      for (const doc::PanelElement& e : wide.elements)
        if (e.kind == "scope") out = &e;
      REQUIRE(out != nullptr);
      REQUIRE(out->bindings.size() == 3);
      doc::PanelElement a = *out, b = *out;
      a.id = wide.nextId();
      a.y = wide.height;
      a.w = 90.0f;
      a.setField(doc::styleText("trace", "first"));
      b = a;
      b.id = a.id + 1;
      b.x = a.x + 96.0f;
      b.setField(doc::styleText("trace", "second"));
      wide.elements.push_back(a);
      wide.elements.push_back(b);
      wide.height += a.h + 8.0f;
      for (doc::PanelElement& e : wide.elements)
        if (e.id == 1) e.h = wide.height;  // the plate
      REQUIRE(ctx.store().dispatch(doc::SetGroupPanel{g, std::make_shared<const doc::Panel>(std::move(wide))}).ok());
    }
    const doc::Panel* p = doc::findDevice(*ctx.doc(), g).device->panel.get();
    REQUIRE(p != nullptr);
    d = std::make_unique<TestDriver>(static_cast<uint32_t>(p->width * scale), static_cast<uint32_t>(p->height * scale), scale);
    panel::PanelHost* host = nullptr;
    auto f = std::make_unique<panel::GroupPanelFace>(
        panel::docPanelSource(ctx, g),
        std::make_unique<FeedTarget>(panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }), &feed));
    face = f.get();
    host = &d->setRoot<panel::PanelHost>("panel", std::move(f));
    d->tree().layoutNow();
  }
  ~FaceRig() {
    d->tree().setRoot(std::make_unique<Widget>());
    MetaFace::setClock(nullptr);
  }
  // `seconds` of A = 0.8·sin(2π·110 t), B = 0.4·sin(2π·27.5 t), Out = the equation's reference (other letters 0.5).
  void stream(std::string_view equation, double seconds) {
    const std::optional<doc::MathExpr> expr = doc::parseMathExpr(equation);
    REQUIRE(expr.has_value());
    std::array<double, doc::kMathLetters> v;
    v.fill(0.5);
    const auto n = static_cast<uint32_t>(seconds * kSr);
    std::vector<float> beat(4096), a(4096), b(4096), out(4096);
    for (uint32_t i = 0; i < n; i += 4096) {
      const uint32_t k = std::min<uint32_t>(4096, n - i);
      for (uint32_t j = 0; j < k; ++j) {
        const double t = static_cast<double>(at + j) / kSr;
        a[j] = static_cast<float>(0.8 * std::sin(2.0 * std::numbers::pi * 110.0 * t));
        b[j] = static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * 27.5 * t));
        beat[j] = static_cast<float>(t * 2.0);
        v[0] = a[j], v[1] = b[j];
        out[j] = static_cast<float>(doc::mathExprReference(*expr, v, doc::kMathDefaultTolerance));
      }
      const float* ch[4] = {beat.data(), a.data(), b.data(), out.data()};
      tap.write(ch, 4, k);
      at += k;
      (void)feed.step(clock += static_cast<double>(k) / kSr);
    }
  }
  bool gpu = false;
  Image render() {
    if (!gpu) REQUIRE(d->enableGpu().ok());
    gpu = true;
    d->advance(0.05);
    auto img = d->render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
  int32_t index(uint32_t id) const { return face->indexOf(id); }
  bool shown(uint32_t id) const { return face->shown(static_cast<size_t>(index(id))); }
};

Image faceImage(std::string_view equation, float scale) {
  FaceRig r(equation, scale);
  (void)r.render();          // the first paint acquires the feed (the tap gets a reader)
  r.stream(equation, 0.5);   // then the signals flow
  CHECK(r.face->pollVoices());
  return r.render();
}

}  // namespace

TEST_CASE("math face: a click on the equation box types in it; Enter sets the equation — one undo step, the letters' sides "
          "follow, undo restores — real dispatch") {
  MathUi u;
  CHECK_FALSE(u.view().groupOpen(u.g));
  CHECK(u.node().groupPanel);
  REQUIRE(u.equation() == "A * B");
  const doc::MathInfo before = *doc::mathInfo(*u.ctx.doc(), u.g);
  const size_t h0 = u.history();
  u.openBox();
  u.d.type("a*(1-b) + c");
  CHECK(u.equation() == "A * B");  // nothing until Enter
  CHECK(u.history() == h0);
  u.d.press("Enter");
  u.d.step();
  CHECK(u.equation() == "A * (1 - B) + C");
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural >= 1);
  const doc::MathInfo after = *doc::mathInfo(*u.ctx.doc(), u.g);
  CHECK(after.roles.op != before.roles.op);
  CHECK(after.roles.sides[0].in == before.roles.sides[0].in);  // A, B and Tolerance kept
  CHECK(after.roles.sides[1].value == before.roles.sides[1].value);
  CHECK(after.roles.tolerance == before.roles.tolerance);
  CHECK(after.roles.sides[2].valid());  // C: a new input
  // The face grew a row and the block a pin: C's jack is an input of the closed block.
  const Node& n = u.node();
  const int32_t c = n.input("@" + std::to_string(after.roles.sides[2].in.value));
  REQUIRE(c >= 0);
  CHECK(n.inputs[static_cast<size_t>(c)].jack);
  // The rebuilt box answers again: append to the stored text.
  u.d.click(u.at(kEquation));
  u.d.type(" * 2");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.equation() == "A * (1 - B) + C * 2");
  CHECK(u.history() == h0 + 2);
  REQUIRE(u.ctx.store().undo());
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == "A * B");
  CHECK(doc::mathInfo(*u.ctx.doc(), u.g)->roles.op == before.roles.op);
  CHECK_FALSE(doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[2].valid());
  CHECK(u.history() == h0);
}

TEST_CASE("math face: an equation that does not parse changes nothing and the box stays open (fix it, Enter); Esc cancels; "
          "the same equation again is no edit — real dispatch") {
  MathUi u;
  const size_t h0 = u.history();
  const doc::Snapshot was = u.ctx.doc();
  u.openBox();
  u.d.type("A + (B");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.ctx.doc() == was);  // refused: nothing changed
  CHECK(u.history() == h0);
  u.d.type(")");  // the box is still open on the typed text
  u.d.press("Enter");
  u.d.step();
  CHECK(u.equation() == "A + B");  // (the canonical text: no bracket the precedence does not need)
  CHECK(u.history() == h0 + 1);
  // Two letters in a row: an error (not a silent product).
  u.openBox();
  u.d.type("AB");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.history() == h0 + 1);
  u.d.press("Escape");
  u.d.step();
  // Esc: what was typed is dropped.
  u.openBox();
  u.d.type("A - B");
  u.d.press("Escape");
  u.d.step();
  CHECK(u.equation() == "A + B");
  CHECK(u.history() == h0 + 1);
  // After Esc the keys are the canvas's again; typing the stored equation in another spelling is no edit.
  u.openBox();
  u.d.type("a+(b)");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.history() == h0 + 1);
}

TEST_CASE("math face: a right-click on the equation box opens the radial menu of ready-made equations; hover a category, "
          "click one — one undo step, undo restores — real dispatch") {
  MathUi u;
  REQUIRE(u.equation() == "A * B");
  const doc::MathInfo before = *doc::mathInfo(*u.ctx.doc(), u.g);
  const size_t h0 = u.history();
  RadialMenu& m = u.open();
  CHECK(m.labelOf(m.openItem(0)) == "Arithmetic");  // the current equation opened to
  CHECK(m.find("hypot(A, B)") >= 0);
  CHECK(m.find("Geometry") >= 0);
  u.d.move(u.bubble("Range"));
  CHECK(m.labelOf(m.openItem(0)) == "Range");
  const Vec2 max = u.bubble("max(A, B)");
  u.d.move(max);
  u.d.click(max);
  u.d.step();
  CHECK(u.menu() == nullptr);
  CHECK(u.equation() == "max(A, B)");
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural >= 1);
  const doc::MathInfo after = *doc::mathInfo(*u.ctx.doc(), u.g);
  CHECK(after.roles.op != before.roles.op);
  CHECK(after.roles.sides[0].value == before.roles.sides[0].value);  // A, B and Tolerance kept
  CHECK(after.roles.tolerance == before.roles.tolerance);
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == "A * B");
  CHECK(doc::mathInfo(*u.ctx.doc(), u.g)->roles.op == before.roles.op);
  CHECK(u.history() == h0);
}

TEST_CASE("math face: typing filters the menu and Enter picks; the scene rebuilds inside the pick handler and the "
          "rebuilt box opens the menu again — real dispatch") {
  MathUi u;
  const size_t h0 = u.history();
  RadialMenu& m = u.open();
  u.d.type("hyp");
  REQUIRE(m.resultCount() == 1);
  CHECK(m.keyOf(m.result(0)) == "hypot(A, B)");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.menu() == nullptr);
  CHECK(u.equation() == "hypot(A, B)");
  CHECK(u.history() == h0 + 1);
  // The scene was rebuilt (the equation's blocks changed): the box answers again, now marking hypot.
  RadialMenu& m2 = u.open();
  CHECK(m2.labelOf(m2.openItem(0)) == "Geometry");
  u.d.type("!=");
  REQUIRE(m2.resultCount() >= 1);
  CHECK(m2.keyOf(m2.result(0)) == "A != B");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.equation() == "A != B");
  CHECK(u.history() == h0 + 2);
  // The duck is a pick too.
  RadialMenu& m3 = u.open();
  u.d.type("duck");
  REQUIRE(m3.resultCount() == 1);
  u.d.press("Enter");
  u.d.step();
  CHECK(u.equation() == "A * (1 - B)");
  CHECK(u.history() == h0 + 3);
  // Esc goes out of the current equation's ring, then closes — without an edit.
  (void)u.open();
  u.d.press("Escape");
  u.d.step();
  CHECK(u.menu() != nullptr);
  u.d.press("Escape");
  u.d.step();
  CHECK(u.menu() == nullptr);
  CHECK(u.history() == h0 + 3);
}

TEST_CASE("math face: a value typed into the A box is one undo step, a param write (no recompile) — real dispatch") {
  MathUi u;
  const doc::DeviceId a = doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[0].value;
  const size_t h0 = u.history();
  u.d.click(u.at(kValueA), mod::kCtrl);  // SW.7: Ctrl+click types (a double-click resets)
  u.d.type("0.5");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural == 0);
  const doc::Device& dev = *doc::findDevice(*u.ctx.doc(), a).device;
  const doc::DeviceValue* v = dev.param(doc::kValueParam);
  REQUIRE(v != nullptr);
  const dsp::Curve* c = dev.curve(doc::kValueParam);
  REQUIRE(c != nullptr);
  CHECK(dsp::evalCurveUnits(*c, v->value) == doctest::Approx(0.5).epsilon(1e-3));
  // SW.7 (SW-A-14): a double-click on the box is its default (as a knob's), not a type-in.
  const double def = doc::findDevice(*u.ctx.doc(), a).device->param(doc::kValueParam)->value;
  u.d.doubleClick(u.at(kValueA));
  u.d.step();
  const doc::Snapshot snap = u.ctx.doc();
  const doc::Device& dev2 = *doc::findDevice(*snap, a).device;
  CHECK(dev2.param(doc::kValueParam)->value != def);
  CHECK(dsp::evalCurveUnits(*dev2.curve(doc::kValueParam), dev2.param(doc::kValueParam)->value) !=
        doctest::Approx(0.5).epsilon(1e-3));
}

TEST_CASE("math face: Tolerance only while the equation has == or !=; the Out scope on a 0 / 1 scale while it gives a "
          "gate; a jack and a value box per letter") {
  std::vector<std::string> equations;
  for (const doc::MathTemplate& t : doc::mathTemplates()) equations.emplace_back(t.equation);
  for (const char* e : {"A * (A == B)", "if(A != B, C, D)", "x + y + z", "1 + 1"}) equations.emplace_back(e);
  for (const std::string& text : equations) {
    CAPTURE(text);
    const doc::MathExpr expr = *doc::parseMathExpr(text);
    FaceRig r(text, 1.0f);
    (void)r.face->worldSize();
    CHECK((r.index(5) >= 0) == expr.tolerance);  // Tolerance
    if (expr.tolerance) CHECK(r.shown(5));
    REQUIRE(r.index(3) >= 0);  // the Out scope
    CHECK(r.shown(3));
    CHECK(r.face->element(static_cast<size_t>(r.index(3))).desc().text("scale", "") == (expr.gate ? "gate" : "auto"));
    REQUIRE(r.index(2) >= 0);  // the equation box, showing the canonical text
    CHECK(r.face->element(static_cast<size_t>(r.index(2))).desc().text(doc::kMathEquationField, "") == doc::mathExprText(expr));
    for (uint32_t l = 0; l < doc::kMathLetters; ++l) {
      CHECK((r.index(10 + 3 * l) >= 0) == expr.uses(l));  // its jack
      CHECK((r.index(12 + 3 * l) >= 0) == expr.uses(l));  // its value box
    }
  }
}

TEST_CASE("math face: the scope is ONE consumer of the trace tap — acquired at the first paint, never while unpainted, "
          "let go when painting stops") {
  FaceRig r("A > B", 1.0f);
  for (int k = 0; k < 3; ++k) (void)r.face->pollVoices();
  CHECK(r.feed.consumers() == 0);  // never painted: nothing read
  CHECK_FALSE(r.tap.wanted());
  (void)r.render();
  CHECK(r.feed.consumers() == 1);  // the Out scope (a gate): one window on the tap
  CHECK(r.tap.wanted());
  r.stream("A > B", 0.1);
  CHECK(r.face->pollVoices());
  // Not painted any more (the host hidden): a poll after 0.5 s asks for one repaint; none comes — let go.
  Clock::now() += 1.0;
  CHECK(r.face->pollVoices());
  Clock::now() += 0.1;
  CHECK_FALSE(r.face->pollVoices());
  CHECK(r.feed.consumers() == 0);
  CHECK_FALSE(r.tap.wanted());
}

TEST_CASE("MX.5 math face on the canvas (bug 2026-12-06_10-03-18): while the trace tap streams, the canvas keeps "
          "polling and repainting the scopes by itself — at the ticket's zoom 0.7856 and zoomed in (1.0) — with no other "
          "live face on screen") {
  for (const double zoom : {0.7856, 1.0}) {
    CAPTURE(zoom);
    MathUi u;
    REQUIRE(u.d.enableGpu().ok());
    static TestDriver* gDriver = nullptr;
    gDriver = &u.d;
    MetaFace::setClock(+[]() -> double { return 100.0 + gDriver->now(); });
    // The scopes' trace tap on a manual feed, as the app's hub gives it (AnalysisHub path feeds).
    auto tap = std::make_shared<TapRing>(4, 1u << 16, 4096);
    auto feed = std::make_shared<devices::SpectrumFeed>(*tap, devices::AnalysisHub::config(kSr), devices::SpectrumFeed::Manual{});
    const doc::Panel& panel = *doc::findDevice(*u.ctx.doc(), u.g).device->panel;
    const std::vector<doc::PanelTap> taps = doc::panelTaps(panel);
    REQUIRE(taps.size() == 1);
    u.ctx.setAnalysisSource([](doc::DeviceId) -> std::shared_ptr<TapRing> { return nullptr; }, kSr);
    REQUIRE(u.ctx.analysisHub() != nullptr);
    u.ctx.analysisHub()->setPathSource([tap](doc::DeviceId, std::string_view) { return tap; });
    u.ctx.analysisHub()->adoptPath(taps[0].device, doc::traceTapPath(taps[0]), tap, feed);
    // The canvas at the zoom, framed on the module (the ticket's two views).
    circuit::CircuitCanvas::View v;
    v.zoom = zoom;
    v.x = u.node().x - 40.0;
    v.y = u.node().y - 40.0;
    u.view().canvas().setView(v);
    u.d.tree().layoutNow();
    u.d.advance(0.1);  // painted: the scopes acquire the feed
    CHECK(feed->consumers() == 1);
    // Stream 1 s of signal in 50 ms steps; the test never polls the face itself — only the canvas does.
    const uint64_t paints0 = u.view().canvas().stats().paints;
    bool animating = true;
    uint64_t at = 0;
    double clock = 1.0;
    std::vector<float> beat(2400), a(2400), b(2400), out(2400);
    for (int step = 0; step < 20; ++step) {
      for (uint32_t j = 0; j < 2400; ++j) {
        const double t = static_cast<double>(at + j) / kSr;
        a[j] = static_cast<float>(0.8 * std::sin(2.0 * std::numbers::pi * 110.0 * t));
        b[j] = static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * 27.5 * t));
        beat[j] = static_cast<float>(t * 2.0);
        out[j] = a[j] * b[j];
      }
      const float* ch[4] = {beat.data(), a.data(), b.data(), out.data()};
      tap->write(ch, 4, 2400);
      at += 2400;
      (void)feed->step(clock += 0.05);
      u.d.advance(0.05);
      animating = animating && u.view().canvas().animatingFaces();
    }
    const uint64_t paints = u.view().canvas().stats().paints - paints0;
    MESSAGE("zoom " << zoom << ": " << paints << " paints in 1 s of streaming");
    CHECK(animating);     // the face poll stays armed while the tap streams
    CHECK(paints >= 10);  // and the scopes are repainted with it (they were frozen: 0)
    // The tap stops (the transport stopped): once the feed has settled the poll is let go (no idle repaint).
    for (int step = 0; step < 80; ++step) {
      (void)feed->step(clock += 0.05);
      u.d.advance(0.05);
    }
    CHECK_FALSE(u.view().canvas().animatingFaces());
    MetaFace::setClock(nullptr);
  }
}

TEST_CASE("render: math-face-gt / -clip / -eq / -letters (MX.6 plain face: a compare's gate, a range function, == with "
          "Tolerance, four letters; signals flowing), 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    checkImage("math-face-gt" + sfx, faceImage("A > B", s));
    checkImage("math-face-clip" + sfx, faceImage("clip(A, B)", s));
    checkImage("math-face-eq" + sfx, faceImage("A == B", s));
    checkImage("math-face-letters" + sfx, faceImage("A * (1 - B) + C * D", s));
  }
}

TEST_CASE("BR.A: a trace scope shows −1 … 1; a value beyond it widens the range slowly to what it spanned over the last "
          "~5 s, and the range relaxes back to ±1 once those extremes age out") {
  FaceRig r("A + B", 1.0f, true);  // (a scope per signal: A, B and Out)
  (void)r.render();  // the first paint acquires the feed
  std::vector<const panel::Element*> scopes;
  for (size_t i = 0; i < r.face->elementCount(); ++i)
    if (panel::test::traceRange(r.face->element(i))) scopes.push_back(&r.face->element(i));
  REQUIRE(scopes.size() == 3);  // A, B, Out
  for (const panel::Element* e : scopes) CHECK(*panel::test::traceRange(*e) == std::pair<float, float>{-1.0f, 1.0f});
  // A = ampA · sin(2π·110 t), B = 0.4 · sin, Out = A + B: `seconds` of it in 50 ms steps, the face painted at each.
  auto run = [&](double ampA, double seconds) {
    constexpr uint32_t kStep = 2400;  // 50 ms
    std::vector<float> beat(kStep), a(kStep), b(kStep), out(kStep);
    for (double done = 0.0; done < seconds - 1e-9; done += 0.05) {
      for (uint32_t j = 0; j < kStep; ++j) {
        const double t = static_cast<double>(r.at + j) / kSr;
        a[j] = static_cast<float>(ampA * std::sin(2.0 * std::numbers::pi * 110.0 * t));
        b[j] = static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * 27.5 * t));
        beat[j] = static_cast<float>(t * 2.0);
        out[j] = a[j] + b[j];
      }
      const float* ch[4] = {beat.data(), a.data(), b.data(), out.data()};
      r.tap.write(ch, 4, kStep);
      r.at += kStep;
      (void)r.feed.step(r.clock += 0.05);
      Clock::now() += 0.05;
      (void)r.face->pollVoices();  // (the host's frame tick: the feed read, a repaint asked)
      (void)r.render();
    }
  };
  auto widest = [&] {
    std::pair<float, float> w{0.0f, 0.0f};
    for (const panel::Element* e : scopes) {
      const auto x = *panel::test::traceRange(*e);
      w = {std::min(w.first, x.first), std::max(w.second, x.second)};
    }
    return w;
  };
  auto narrowest = [&] {
    float h = 1e9f;
    for (const panel::Element* e : scopes) h = std::min(h, panel::test::traceRange(*e)->second);
    return h;
  };
  run(4.0, 0.1);  // slowly: after 0.1 s well short of the peak
  CHECK(widest().second > 1.2f);
  CHECK(widest().second < 3.0f);
  run(4.0, 2.0);  // settled on the span (A's ±4, Out's ±4.4)
  CHECK(widest().second > 3.9f);
  CHECK(widest().second < 4.45f);
  CHECK(widest().first < -3.9f);
  CHECK(widest().first > -4.45f);
  CHECK(narrowest() == doctest::Approx(1.0));  // B (±0.4) never left ±1
  run(0.5, 3.0);  // quiet, but the loud part is still inside the 5 s window: held
  CHECK(widest().second > 4.0f);
  run(0.5, 14.0);  // aged out (after ~5 s), then eased back to ±1
  CHECK(widest().second == doctest::Approx(1.0).epsilon(0.01));
  CHECK(widest().first == doctest::Approx(-1.0).epsilon(0.01));
}

// ---- MX.4: the face's jacks are the closed block's pins (Q?-MX.3-a option 2) ---------------------------------------

namespace {
size_t wiresInto(const doc::Project& p, doc::DeviceId to, std::string_view param) {
  size_t n = 0;
  for (const doc::Wire& w : doc::wiresOf(p)) n += !w.normal && !w.toMixer() && w.to == to && w.param == param ? 1 : 0;  // (MX.5: not B's normal)
  return n;
}
const doc::Wire* wireFromTo(const doc::Project& p, doc::DeviceId from, doc::DeviceId to) {
  for (const doc::Wire& w : doc::wiresOf(p))
    if (!w.fromNoteSource() && !w.toMixer() && w.from == from && w.to == to) return &w;
  return nullptr;
}
}  // namespace

TEST_CASE("MX.4 math face: A, B and Out are the block's pins on its jacks — present unwired, no orbit, sockets in "
          "the scene where the jacks are") {
  MathUi u(true);
  const doc::DeviceId inB = doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[1].in;
  const Node& n = u.node();
  REQUIRE(n.groupPanel);
  const int32_t b = n.input("@" + std::to_string(inB.value));  // B's main input, unwired
  REQUIRE(b >= 0);
  CHECK(n.inputs[static_cast<size_t>(b)].jack);
  CHECK_FALSE(n.inputs[static_cast<size_t>(b)].param);  // a signal input (drawn solid)
  REQUIRE(n.mainIn >= 0);
  CHECK(n.inputs[static_cast<size_t>(n.mainIn)].jack);
  REQUIRE_FALSE(n.outputs.empty());
  CHECK(n.outputs[0].jack);
  CHECK_FALSE(n.orbitIn.on);
  CHECK_FALSE(n.orbitOut.on);
  auto near = [](graph::Point2 a, graph::Point2 e) { return std::fabs(a.x - e.x) < 0.01f && std::fabs(a.y - e.y) < 0.01f; };
  const graph::Point2 jb{n.x + kJackB.x * n.scale, n.y + kJackB.y * n.scale};
  CHECK(near(inPortPoint(n, static_cast<size_t>(b)), jb));
  CHECK(near(inPortPoint(n, static_cast<size_t>(n.mainIn)), {n.x + kJackA.x * n.scale, n.y + kJackA.y * n.scale}));
  CHECK(near(outPortPoint(n, 0), {n.x + kJackOut.x * n.scale, n.y + kJackOut.y * n.scale}));
  // The scene draws them as sockets there (the canvas's port look: hover, the plugged cable's colour).
  const ProjectScene& ps = u.view().scene();
  const uint32_t sn = ps.sceneNode[u.view().patch().nodeOf(u.g)];
  REQUIRE(sn != kNone);
  const circuit::SceneNode& node = ps.scene->nodes[sn];
  const circuit::ScenePin& pin = ps.scene->pins[node.firstPin + static_cast<uint32_t>(b)];
  CHECK(pin.socket == circuit::ScenePin::kSocketIn);
  CHECK(pin.visible);
  CHECK(near({pin.x, pin.y}, jb));
  CHECK(ps.scene->pins[node.firstPin + n.inputs.size()].socket == circuit::ScenePin::kSocketOut);
  // A press there is the pin's (not the face's frame): the canvas finds it.
  const ProjectCanvas::PinHit hit = u.view().canvas().pinAt(u.at(kJackB));
  CHECK(hit.valid());
  CHECK(hit.input);
  CHECK(hit.port == static_cast<uint32_t>(b));
}

TEST_CASE("MX.4 math face: a cable dragged onto In B on the closed face is a wire into B's input (one undo step); one "
          "from Out onto another block's input — real dispatch") {
  MathUi u(true);
  const doc::DeviceId inB = doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[1].in;
  bool docked = false;
  std::optional<Vec2> vcaOut = u.view().outputPoint(u.vca, "y", &docked);
  if (!vcaOut || !docked) {
    u.view().fitAll(false);
    u.d.tree().layoutNow();
    u.d.step();
    vcaOut = u.view().outputPoint(u.vca, "y", &docked);
  }
  REQUIRE(vcaOut);
  REQUIRE(docked);
  const size_t h0 = u.history();
  REQUIRE(wiresInto(*u.ctx.doc(), inB, doc::kMainPort) == 0);
  u.d.drag(*vcaOut, u.at(kJackB), 8);
  u.d.step();
  CHECK(wiresInto(*u.ctx.doc(), inB, doc::kMainPort) == 1);
  const doc::Wire* w = wireFromTo(*u.ctx.doc(), u.vca, inB);
  REQUIRE(w != nullptr);
  CHECK(u.history() == h0 + 1);
  // The wire draws to the jack: its edge ends there, and the scene's cable plugs into the jack's socket.
  const doc::WireId wid = w->id;
  const ProjectPatch& pp = u.view().patch();
  const Node& n = u.node();
  bool drawn = false;
  for (const Edge& e : pp.edges)
    if (e.wire == wid && !e.points.empty()) {
      drawn = true;
      CHECK(std::fabs(e.points.back().x - (n.x + kJackB.x * n.scale)) < 0.01f);
      CHECK(std::fabs(e.points.back().y - (n.y + kJackB.y * n.scale)) < 0.01f);
    }
  CHECK(drawn);
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(wiresInto(*u.ctx.doc(), inB, doc::kMainPort) == 0);
  CHECK(u.history() == h0);

  // From Out onto the VCA's main input.
  std::optional<Vec2> vcaIn = u.mainInput(u.vca, docked);
  REQUIRE(vcaIn);
  REQUIRE(docked);
  REQUIRE(u.view().canvas().pinAt(u.at(kJackOut)).valid());
  CHECK_FALSE(u.view().canvas().pinAt(u.at(kJackOut)).input);
  REQUIRE(wireFromTo(*u.ctx.doc(), u.g, u.vca) == nullptr);
  u.d.drag(u.at(kJackOut), *vcaIn, 8);
  u.d.step();
  const doc::Wire* o = wireFromTo(*u.ctx.doc(), u.g, u.vca);
  REQUIRE(o != nullptr);
  CHECK(o->port == doc::kMainPort);
  CHECK(o->param == doc::kMainPort);
  CHECK(u.history() == h0 + 1);
}

TEST_CASE("MX.5 math face: the Envelope Follower's Out jack (its output is Env) cabled onto In B — B is the cable, the typed "
          "value replaced and dimmed; and onto the B box — a unipolar Depth cable into B (Env -> a knob) — real dispatch") {
  MathUi u(false, true);
  const doc::MathInfo mi = *doc::mathInfo(*u.ctx.doc(), u.g);
  bool docked = false;
  std::optional<Vec2> efOut = u.view().outputPoint(u.vca, "y", &docked);
  if (!efOut || !docked) {
    u.view().fitAll(false);
    u.d.tree().layoutNow();
    u.d.step();
    efOut = u.view().outputPoint(u.vca, "y", &docked);
  }
  REQUIRE(efOut);
  REQUIRE(docked);
  // The follower's face shows the Out jack under Env: the closed block's output pin is on it.
  REQUIRE(u.view().canvas().pinAt(*efOut).valid());
  CHECK_FALSE(u.view().canvas().pinAt(*efOut).input);
  auto normalB = [&]() -> const doc::Wire* {
    for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc()))
      if (w.normal && w.from == mi.roles.sides[1].value) return &w;
    return nullptr;
  };
  REQUIRE(normalB() != nullptr);
  CHECK_FALSE(doc::normalOverridden(*u.ctx.doc(), *normalB()));
  const size_t h0 = u.history();
  u.d.drag(*efOut, u.at(kJackB), 8);
  u.d.step();
  const doc::Wire* w = wireFromTo(*u.ctx.doc(), u.vca, mi.roles.sides[1].in);
  REQUIRE(w != nullptr);
  CHECK(w->raw());
  CHECK(u.history() == h0 + 1);
  CHECK(doc::normalOverridden(*u.ctx.doc(), *normalB()));  // In B is the cable now: B's value is not played
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK_FALSE(doc::normalOverridden(*u.ctx.doc(), *normalB()));
  // Onto the B box: a Depth cable into B's value (the follower's Env modulating a knob), unipolar (Env is 0 … 1).
  efOut = u.view().outputPoint(u.vca, "y", &docked);
  REQUIRE(efOut);
  u.d.drag(*efOut, u.at(kValueB), 8);
  u.d.step();
  const doc::Wire* d = wireFromTo(*u.ctx.doc(), u.vca, mi.roles.sides[1].value);
  REQUIRE(d != nullptr);
  CHECK(d->param == doc::kValueParam);
  CHECK(d->depth());
  CHECK_FALSE(d->bipolar);
  CHECK(doc::depthInUnits(*u.ctx.doc(), *d));  // MX.5: in units on B's number curve
}

TEST_CASE("MX.4 math face: the scene rebuilt while a cable is drawn out of a jack (the equation set mid-drag) — no crash, "
          "the drop still wires — real dispatch") {
  MathUi u(true);
  bool docked = false;
  std::optional<Vec2> vcaIn = u.mainInput(u.vca, docked);
  if (!vcaIn || !docked) {
    u.view().fitAll(false);
    u.d.tree().layoutNow();
    u.d.step();
    vcaIn = u.mainInput(u.vca, docked);
  }
  REQUIRE(vcaIn);
  REQUIRE(docked);
  const Vec2 from = u.at(kJackOut);
  u.d.move(from);
  u.d.down(from);
  u.d.move({from.x + 10.0f, from.y + 10.0f});
  u.d.step();
  // A structural edit under the held cable: the equation's blocks replaced, the patch and scene rebuilt (deferred past
  // paint).
  const doc::ops::EditResult swap = doc::ops::setMathEquation(*u.ctx.doc(), u.ctx.store().ids(), u.g, "clip(A, B)");
  REQUIRE(swap.ok());
  REQUIRE(u.ctx.store().dispatch(swap->command).ok());
  for (int i = 0; i < 3; ++i) {
    u.d.move({from.x + 20.0f + 10.0f * static_cast<float>(i), from.y + 20.0f});
    u.d.step();
  }
  vcaIn = u.mainInput(u.vca, docked);
  REQUIRE(vcaIn);
  u.d.move(*vcaIn);
  u.d.up(*vcaIn);
  u.d.step();
  CHECK(u.equation() == "clip(A, B)");
  CHECK(wireFromTo(*u.ctx.doc(), u.g, u.vca) != nullptr);
}
