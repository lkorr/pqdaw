// MX.7 (docs/plans/MX.md "MX.6 / MX.7", "MX.7 Face"; MX.3 – MX.6 before it): the Math module's face.
//   - REAL DISPATCH in the shell's project patch view (the module spawns closed as its panel): a click on the equation
//     box types in it — Enter sets the equation (ops::setMathEquation: one undo step; the face has a row per letter;
//     undo restores the text, the sides and the blocks), a text that does not parse changes nothing and leaves the box
//     open, Esc cancels; an equation with C adds a third jack that takes a cable; a right-click opens the radial menu of
//     ready-made equations (the current one opened to; Functions and Patching among the categories): a pick by hovering
//     a category then clicking a leaf, and a pick by typing and Enter, each write that equation; the scene rebuilds
//     inside the handler and the rebuilt box answers again. A value typed into the A box is one undo step, a param write
//     (no recompile).
//   - THE EQUATION BOX on the face alone (real dispatch through the panel host): a refused equation keeps the box open
//     with the parser's message and the offending offset; a stored equation too long for the box is drawn smaller, then
//     cut with an ellipsis.
//   - WHAT THE EQUATION SHOWS: Tolerance only while it has == or !=; the Out scope on a 0 / 1 scale while it gives a
//     gate; a row (jack, letter, value, strip scope) per letter, every scope bound to the same signals (the letters in
//     order, then Out) and drawing its own slot; a five-letter face's strips each follow their own letter's signal.
//   - TRACES: the scopes are one consumer of the one trace tap; the feed is acquired at the first paint, never while
//     the face is not painted, and let go when painting stops.
//   - MX.4 JACKS: the letters and Out are the closed block's pins on the face's "jack" elements (present unwired, no
//     orbit, sockets in the scene); a cable dragged onto B wires B's input (one undo step), one from Out wires another
//     block; the scene rebuilt under a held cable (the equation set mid-drag) neither crashes nor loses the drop.
//   - GOLDENS (signals flowing through a manual feed: A a sine, B a slower sine, further letters their own sines, Out
//     the equation's result): math-face-1var (tanh(3A)), -2var (A * (1 - B)), -gate (A == B: the gate trace, Tolerance
//     shown), -4var (the face grown), -error (a refused equation in the open box), each at 1x and 2x.
//   - MX.12 FUNCTION PLOT: Out over A (a typed value through real dispatch moves it; computed once per change, never
//     before the first paint; the live dot on the curve), a gate's vertical edge, the first letter without A, a one-pole's
//     magnitude response, nonlinear / unstable labels, no plot on compact / no-equation / letterless faces; goldens
//     math-plot-steps, -response, -nocurve at 1x and 2x (the response ones in the Response view, picked on its chip).
//   - MX.14 Z-PLANE (a response setup's default view): the chips switch (real dispatch) and the choice survives the
//     panel's rebuild; a drag turns the camera (re-projects the cached grid, no H evaluated), up to the top-down plot
//     (conjugate poles mirrored about the real axis), a double-click resets; small-signal / unstable / no-rest labels;
//     the user's filter of X (bug 2026-12-08_17-25-29) plotted against X; goldens
//     math-zplane-{biquad,topdown,unstable,smallsignal,filter} at 1x and 2x.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <array>
#include <cmath>
#include <complex>
#include <functional>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/tap_ring.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_math.h"
#include "pq/document/lower.h"
#include "pq/document/math_expr.h"
#include "pq/document/math_plot.h"
#include "pq/document/serialize.h"
#include "pq/dsp/curve.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/radial_menu.h"
#include "pq/ui/test_driver.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/math_equation.h"
#include "pq/views/panel/math_plot.h"
#include "pq/views/panel/math_program_editor.h"
#include "pq/views/panel/response_display.h"
#include "pq/views/panel/trace_scope.h"
#include "pq/views/project_patch/circuit_window.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

constexpr double kSr = 48000.0;
// MX.18b: a module of ONE operation (the fresh A * B among them) has the round face on a track too; the tests of the FULL
// face (its box, rows, scopes, plot, jacks in rows) use this equation of two operations, with the same letters A and B.
constexpr std::string_view kTwoOps = "A * B + 1";
// The full face (modules.cpp mathPanel): the equation box 8, 8, 284 × 26; rows from doc::kMathRowTop,
// doc::kMathRowPitch apart — the jack's centre 13, the value box's 66, both 11 below the row's top —; Out's jack 282, 133
// + the function plot's height and gap (MX.12).
// TI.1: a click that opens the box puts the caret where it lands, so the tests that append click right of the text
// (the caret after it).
constexpr Vec2 kEquation{270.0f, 21.0f};
constexpr float kRowMid = 11.0f;
constexpr Vec2 rowAt(float x, int row) { return {x, doc::kMathRowTop + doc::kMathRowPitch * static_cast<float>(row) + kRowMid}; }
constexpr Vec2 kValueA = rowAt(66.0f, 0), kValueB = rowAt(66.0f, 1);
constexpr Vec2 kJackA = rowAt(13.0f, 0), kJackB = rowAt(13.0f, 1), kJackC = rowAt(13.0f, 2);  // (Out's: MathUi::jackOut, under the plot and area)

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

constexpr std::string_view kFresh = "A * B";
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
  // (the module these tests were written on: `A * B` with B typed 1 — MX.24's fresh module is `A`)
  doc::MathOptions o;
  o.equation = kFresh;
  o.values = {{'B', 1.0}};
  const doc::ops::Edit e = run(doc::ops::pasteBlocks(*st.current(), st.ids(), track, doc::mathBlocks(local, o, &l)));
  const doc::DeviceId g = e.devices.at(l.group.value - 1);
  if (equation != kFresh) (void)run(doc::ops::setMathEquation(*st.current(), st.ids(), g, equation));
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

  // `equation`: the module's (the fresh A * B: the round face; kTwoOps: the full one).
  // `floating` (BR20.D): the circuit in the floating Circuit window (CW.1), not in place.
  explicit MathUi(bool withVca = false, bool withEf = false, std::string_view equation = kFresh, bool floating = false) {
    ctx.setDeviceLibrary(&devLib());
    if (floating) {
      ViewPrefs p = ctx.viewPrefs();
      p.circuitMode = CircuitMode::Floating;
      ctx.setViewPrefs(p);
    }
    g = buildMath(ctx.store(), equation);
    if (withVca || withEf)
      vca = test_blocks::addModule(ctx.store(), doc::findDevice(*ctx.doc(), g).track->id, withEf ? "envelope_follower" : "vca",
                                   doc::ops::kOffPath);
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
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
  // MX.18b: whether the module shows its round face (one operation) — on a track too.
  bool round() const { return node().mathOp; }
  // The centre (panel units) of element `id` of the module's face.
  Vec2 centre(uint32_t id) const {
    const doc::PanelElement* e = doc::findDevice(*ctx.doc(), g).device->panel->find(id);
    REQUIRE(e != nullptr);
    return {e->x + e->w * 0.5f, e->y + e->h * 0.5f};
  }
  Vec2 jackOut() const { return centre(7); }
  // Where the equation answers: the full face's box (right of its text), the round face's circle.
  Vec2 equationAt() const { return round() ? centre(2) : kEquation; }
  // The equation opened for typing, its text deleted: a click on the full face's box (it opens on the stored text, the
  // caret after it); on the round face a double-click — the one-line bubble, on the stored text, the caret after it.
  void openBox() {
    const size_t n = equation().size();
    if (round()) d.doubleClick(at(equationAt()));
    else d.click(at(kEquation));
    d.step();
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
  Menu* blockMenu() const {
    OverlayLayer* o = OverlayLayer::of(view().canvas());
    return o != nullptr ? dynamic_cast<Menu*>(o->top()) : nullptr;
  }
  // Clicks the item labelled `label` of the open block menu (its rect, through the window).
  void chooseItem(std::string_view label) {
    Menu* bm = blockMenu();
    REQUIRE(bm != nullptr);
    int32_t item = -1;
    for (int32_t i = 0; i < static_cast<int32_t>(bm->items().size()); ++i)
      if (bm->items()[static_cast<size_t>(i)].label == label) item = i;
    REQUIRE_MESSAGE(item >= 0, label);
    const ui::IRect r = bm->itemRect(item);
    d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    d.step();
  }
  // The radial of ready-made equations: a right-click on the full face's box opens it; MX.22b: on the round face the
  // right-click is the block's — its menu's "Equations…" opens it.
  RadialMenu& open() {
    d.click(at(equationAt()), mod::kNone, PointerButton::Right);
    if (round()) chooseItem("Equations\xE2\x80\xA6");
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
  // `cabled` (BR.Y; may be null): while true every letter's value reads as replaced by a cable (its live value: the tap's).
  FeedTarget(std::unique_ptr<panel::PanelTarget> inner, devices::SpectrumFeed* feed, const bool* cabled = nullptr)
      : in_(std::move(inner)), feed_(feed), cabled_(cabled) {}
  const panel::BoundInfo& info(const doc::Binding& b) const override { return in_->info(b); }
  double position(const doc::Binding& b) const override { return in_->position(b); }
  std::string format(const doc::Binding& b, double p) const override { return in_->format(b, p); }
  std::string formatValue(const doc::Binding& b, double v) const override { return in_->formatValue(b, v); }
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
  void notice(std::string_view m) override { in_->notice(m); }
  const TextDraft* textDraft(doc::DeviceId d) const override { return in_->textDraft(d); }
  void setTextDraft(doc::DeviceId d, TextDraft t) override { in_->setTextDraft(d, std::move(t)); }
  void bindingsChanged() override { in_->bindingsChanged(); }
  Widget* menuHost() const noexcept override { return in_->menuHost(); }
  bool replaced(const doc::Binding& b) const override { return (cabled_ != nullptr && *cabled_) || in_->replaced(b); }
  bool run(const EditBuilder& build) override { return in_->run(build); }
  devices::SpectrumFeed* traceFeed(const doc::PanelElement& e) override { return doc::elementTraces(e).empty() ? nullptr : feed_; }

private:
  std::unique_ptr<panel::PanelTarget> in_;
  devices::SpectrumFeed* feed_;
  const bool* cabled_ = nullptr;
};

struct Clock {
  static double& now() {
    static double c = 100.0;
    return c;
  }
};

// A letter's test signal: A = 0.8·sin(2π·110 t), B = 0.4·sin(2π·27.5 t), a further letter its own sine.
double letterSignal(uint32_t l, double t) {
  if (l == 0) return 0.8 * std::sin(2.0 * std::numbers::pi * 110.0 * t);
  if (l == 1) return 0.4 * std::sin(2.0 * std::numbers::pi * 27.5 * t);
  return 0.6 * std::sin(2.0 * std::numbers::pi * 55.0 * static_cast<double>(1 + l % 4) * t + 0.7 * static_cast<double>(l));
}

// The face alone in a plain tree (as Standalone does a panel), its scopes on a manual feed of the face's trace tap: the
// beat, the equation's letters in order, Out (panel.h "Trace taps": up to three signals the 4-channel ring, the last
// signal again in a channel left over; more: a ring of 1 + n channels).
struct FaceRig {
  FakeTransport port;
  ViewContext ctx{port};
  doc::DeviceId g;
  std::vector<uint32_t> letters;  // the equation's, in order
  std::unique_ptr<TapRing> tap;
  std::unique_ptr<devices::SpectrumFeed> feed;
  std::unique_ptr<TestDriver> d;
  panel::GroupPanelFace* face = nullptr;
  float scale = 1.0f;
  panel::PanelHost* host = nullptr;
  uint64_t at = 0;
  double clock = 1.0;
  std::function<double(uint32_t, double)> signal = letterSignal;
  bool cabled = false;  // BR.Y: every letter cabled (FeedTarget)

  FaceRig(std::string_view equation, float scale_) : scale(scale_) {
    MetaFace::setClock(+[]() -> double { return Clock::now(); });
    ctx.setDeviceLibrary(&devLib());
    g = buildMath(ctx.store(), equation);
    const std::optional<doc::MathScript> expr = doc::parseMathScript(equation);  // (MX.16: one line or a program)
    REQUIRE(expr.has_value());
    letters = doc::mathLetterOrder(doc::mathInfo(*ctx.doc(), g)->roles);  // (BR17.F: the face's order — its trace slots)
    for (uint32_t l = 0; l < doc::kMathLetters; ++l) CHECK(expr->uses(l) == (std::find(letters.begin(), letters.end(), l) != letters.end()));
    const doc::Panel* p = doc::findDevice(*ctx.doc(), g).device->panel.get();
    REQUIRE(p != nullptr);
    const std::vector<doc::PanelTap> taps = doc::panelTaps(*p);
    REQUIRE(taps.size() == 1);  // the face's one tap
    const size_t signals = taps[0].traces.size() + 1;
    REQUIRE(signals == std::max<size_t>(2, letters.size() + 1));
    tap = std::make_unique<TapRing>(static_cast<uint32_t>(signals <= 3 ? 4 : 1 + signals), 1u << 16, 4096);
    feed = std::make_unique<devices::SpectrumFeed>(*tap, devices::AnalysisHub::config(kSr), devices::SpectrumFeed::Manual{});
    d = std::make_unique<TestDriver>(static_cast<uint32_t>(p->width * scale), static_cast<uint32_t>(p->height * scale), scale);
    // (TI.1: the target asks for the host whenever it needs the clipboard or a menu — a member, not a local of this
    // constructor: the lambda outlives it)
    auto f = std::make_unique<panel::GroupPanelFace>(
        panel::docPanelSource(ctx, g, false),
        std::make_unique<FeedTarget>(panel::makeDocPanelTarget(ctx, g, [this]() -> Widget* { return host; }), feed.get(), &cabled));
    face = f.get();
    host = &d->setRoot<panel::PanelHost>("panel", std::move(f));
    d->tree().layoutNow();
  }
  ~FaceRig() {
    d->tree().setRoot(std::make_unique<Widget>());
    MetaFace::setClock(nullptr);
  }
  // `seconds` of the letters' signals and Out = the equation's reference of them, in steps of `step` frames; `each`
  // (optional) runs after every step (a test that polls and paints as it streams).
  void stream(std::string_view equation, double seconds, uint32_t step = 4096, const std::function<void()>& each = {}) {
    const std::optional<doc::MathScript> expr = doc::parseMathScript(equation);
    REQUIRE(expr.has_value());
    REQUIRE(step <= 4096);
    std::array<double, doc::kMathLetters> v{};
    doc::MathScriptSimulator sim(*expr);  // (MX.12: an equation with delays streams its true Out; MX.16: a program)
    const uint32_t channels = tap->channels();
    const auto n = static_cast<uint32_t>(seconds * kSr + 0.5);
    std::vector<std::vector<float>> x(channels, std::vector<float>(step));
    std::vector<const float*> ch(channels);
    for (uint32_t c = 0; c < channels; ++c) ch[c] = x[c].data();
    for (uint32_t i = 0; i < n; i += step) {
      const uint32_t k = std::min<uint32_t>(step, n - i);
      for (uint32_t j = 0; j < k; ++j) {
        const double t = static_cast<double>(at + j) / kSr;
        x[0][j] = static_cast<float>(t * 2.0);
        for (size_t s = 0; s < letters.size(); ++s) {
          x[1 + s][j] = static_cast<float>(signal(letters[s], t));
          v[letters[s]] = x[1 + s][j];
        }
        const auto out = static_cast<float>(sim.step(v, doc::kMathDefaultTolerance));
        for (size_t c = 1 + letters.size(); c < channels; ++c) x[c][j] = out;
      }
      tap->write(ch.data(), channels, k);
      at += k;
      const double dt = static_cast<double>(k) / kSr;
      (void)feed->step(clock += dt);
      if (each) {
        Clock::now() += dt;
        each();
      }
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
  // A face position (panel units) in the driver's device px.
  Vec2 px(Vec2 local) const { return {local.x * scale, local.y * scale}; }
  int32_t index(uint32_t id) const { return face->indexOf(id); }
  bool shown(uint32_t id) const { return face->shown(static_cast<size_t>(index(id))); }
  const panel::Element& element(uint32_t id) const {
    REQUIRE(index(id) >= 0);
    return face->element(static_cast<size_t>(index(id)));
  }
  panel::test::EquationState box() const { return *panel::test::equationState(element(2)); }
};

Image faceImage(std::string_view equation, float scale, const std::function<void(FaceRig&)>& before = {}) {
  FaceRig r(equation, scale);
  (void)r.render();          // the first paint acquires the feed (the tap gets a reader)
  if (before) before(r);     // (MX.14: a view picked, the camera turned — real dispatch)
  r.stream(equation, 0.5);   // then the signals flow
  CHECK(r.face->pollVoices());
  return r.render();
}

}  // namespace

TEST_CASE("math face: a click on the equation box types in it; Enter sets the equation — one undo step, the circuit "
          "changed, a row per letter, undo restores — real dispatch") {
  MathUi u(false, false, kTwoOps);
  CHECK_FALSE(u.view().groupOpen(u.g));
  CHECK(u.node().groupPanel);
  CHECK_FALSE(u.round());
  REQUIRE(u.equation() == kTwoOps);
  const doc::MathInfo before = *doc::mathInfo(*u.ctx.doc(), u.g);
  const size_t h0 = u.history();
  // The rows of the face now: the letters whose jack, value box and strip scope the panel has.
  auto rows = [&] {
    std::string r;
    const doc::Panel& p = *doc::findDevice(*u.ctx.doc(), u.g).device->panel;
    for (uint32_t l = 0; l < doc::kMathLetters; ++l) {
      int parts = 0;
      for (const doc::PanelElement& e : p.elements)
        parts += (e.id == 10 + 3 * l && e.kind == "jack") || (e.id == 12 + 3 * l && e.kind == "number") ||
                 (e.id == doc::kMathStripId + l && e.kind == "scope");
      CHECK((parts == 0 || parts == 3));
      if (parts == 3) r.push_back(static_cast<char>('A' + l));
    }
    return r;
  };
  CHECK(rows() == "AB");
  u.openBox();
  u.d.type("A*(1-B)");
  CHECK(u.equation() == kTwoOps);  // nothing until Enter
  CHECK(u.history() == h0);
  u.d.press("Enter");
  u.d.step();
  CHECK(u.equation() == "A * (1 - B)");
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural >= 1);
  CHECK(rows() == "AB");  // two rows
  const doc::MathInfo duck = *doc::mathInfo(*u.ctx.doc(), u.g);
  CHECK(duck.roles.op != before.roles.op);  // the circuit changed: a sub under the mul in place of the mul under the add
  CHECK(duck.roles.sides[0].in == before.roles.sides[0].in);  // A, B and Tolerance kept
  CHECK(duck.roles.sides[1].value == before.roles.sides[1].value);
  CHECK(duck.roles.tolerance == before.roles.tolerance);
  // The rebuilt box answers again: append to the stored text — C is a third row and a pin of the closed block.
  u.d.click(u.at(kEquation));
  u.d.type(" + c * 2");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.equation() == "A * (1 - B) + c * 2");  // (BR21.C: as typed, never capitalised)
  CHECK(u.history() == h0 + 2);
  CHECK(rows() == "ABC");
  const doc::MathInfo after = *doc::mathInfo(*u.ctx.doc(), u.g);
  CHECK(after.roles.sides[2].valid());
  const Node& n = u.node();
  const int32_t c = n.input("@" + std::to_string(after.roles.sides[2].in.value));
  REQUIRE(c >= 0);
  CHECK(n.inputs[static_cast<size_t>(c)].jack);
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == "A * (1 - B)");
  CHECK(rows() == "AB");
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == kTwoOps);
  CHECK(rows() == "AB");
  CHECK(doc::mathInfo(*u.ctx.doc(), u.g)->roles.op == before.roles.op);
  CHECK_FALSE(doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[2].valid());
  CHECK(u.history() == h0);
}

TEST_CASE("math face: an equation that does not parse changes nothing and the box stays open (fix it, Enter); Esc cancels; "
          "the same equation again is no edit — real dispatch (MX.18b: a fresh A * B on the track is round — its one-line "
          "bubble, opened by a double-click, is the box)") {
  MathUi u;
  REQUIRE(u.round());
  const size_t h0 = u.history();
  const doc::Snapshot was = u.ctx.doc();
  u.openBox();
  u.d.type("A + (B");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.ctx.doc() == was);  // refused: nothing changed
  CHECK(u.history() == h0);
  REQUIRE(panel::mathProgramEditorOf(u.view().canvas()) != nullptr);  // the bubble stays open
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
  // After Esc the keys are the canvas's again; typing the stored equation in another spelling is no edit (BR21.C: the
  // same letters' case — a lower-case a is typed as such and would be an edit).
  u.openBox();
  u.d.type("A+(B)");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.history() == h0 + 1);
}

TEST_CASE("math face: a right-click on the equation box opens the radial menu of ready-made equations; hover a category, "
          "click one — one undo step, undo restores — real dispatch") {
  MathUi u;  // (MX.18b: the round face on the track; a right-click on its circle opens the same menu)
  REQUIRE(u.equation() == "A * B");
  REQUIRE(u.round());
  const doc::MathInfo before = *doc::mathInfo(*u.ctx.doc(), u.g);
  const size_t h0 = u.history();
  RadialMenu& m = u.open();
  CHECK(m.labelOf(m.openItem(0)) == "Arithmetic");  // the current equation opened to
  CHECK(m.find("hypot(A, B)") >= 0);
  CHECK(m.find("Geometry") >= 0);
  CHECK(m.find("Functions") >= 0);  // MX.7
  CHECK(m.find("Patching") >= 0);
  CHECK(m.find("sin(A)") >= 0);
  CHECK(m.find("lerp(A, B, C)") >= 0);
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

TEST_CASE("MX.22b math face: a right-click on the ROUND face opens the block menu (Copy, Reset State, Delete …) with "
          "Equations…, which opens the radial of ready-made equations; a pick is one undo step — real dispatch") {
  MathUi u;
  REQUIRE(u.round());
  const size_t h0 = u.history();
  u.d.click(u.at(u.equationAt()), mod::kNone, PointerButton::Right);
  CHECK(u.menu() == nullptr);  // (no radial at once: the block's menu)
  Menu* bm = u.blockMenu();
  REQUIRE(bm != nullptr);
  std::vector<std::string> labels;
  for (const MenuItem& it : bm->items()) labels.push_back(it.label);
  for (const char* want : {"Equations\xE2\x80\xA6", "Copy", "Save as Group Preset", "Reset State", "Delete", "Delete and Unwire"})
    CHECK_MESSAGE(std::find(labels.begin(), labels.end(), want) != labels.end(), want);
  u.chooseItem("Equations\xE2\x80\xA6");
  CHECK(u.blockMenu() == nullptr);
  RadialMenu* m = u.menu();
  REQUIRE(m != nullptr);
  u.d.advance(0.2);
  CHECK(m->labelOf(m->openItem(0)) == "Arithmetic");  // (opened to the current A * B)
  u.d.move(u.bubble("Range"));
  const Vec2 max = u.bubble("max(A, B)");
  u.d.move(max);
  u.d.click(max);
  u.d.step();
  CHECK(u.menu() == nullptr);
  CHECK(u.equation() == "max(A, B)");
  CHECK(u.history() == h0 + 1);
  CHECK(u.round());  // (still one operation)
  // The full face: a right-click on its box still opens the radial directly (no block menu).
  MathUi f(false, false, kTwoOps);
  REQUIRE_FALSE(f.round());
  f.d.click(f.at(kEquation), mod::kNone, PointerButton::Right);
  CHECK(f.menu() != nullptr);
  CHECK(f.blockMenu() == nullptr);
}

TEST_CASE("math face: typing filters the menu and Enter picks; the scene rebuilds inside the pick handler and the "
          "rebuilt box opens the menu again — real dispatch") {
  MathUi u;
  const size_t h0 = u.history();
  RadialMenu& m = u.open();
  u.d.type("hypo");  // ("hyp" also finds MX.8's hyperbolic sinh and cosh)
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

TEST_CASE("MX.7 math face: the radial menu's Patching category — the crossfade by hovering the category and clicking the "
          "leaf (a third letter: a third row), ring mod by typing — each writes its equation — real dispatch") {
  MathUi u;
  const size_t h0 = u.history();
  RadialMenu& m = u.open();
  u.d.move(u.bubble("Patching"));
  CHECK(m.labelOf(m.openItem(0)) == "Patching");
  const Vec2 xfade = u.bubble("lerp(A, B, C)");
  u.d.move(xfade);
  u.d.click(xfade);
  u.d.step();
  CHECK(u.menu() == nullptr);
  CHECK(u.equation() == "lerp(A, B, C)");
  CHECK(u.history() == h0 + 1);
  CHECK(doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[2].valid());
  // Ring mod is A * B (the equation × writes too: its leaf has a key of its own).
  RadialMenu& m2 = u.open();
  u.d.type("ring");
  REQUIRE(m2.resultCount() == 1);
  u.d.press("Enter");
  u.d.step();
  CHECK(u.menu() == nullptr);
  CHECK(u.equation() == "A * B");
  CHECK(u.history() == h0 + 2);
  CHECK_FALSE(doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[2].valid());
  // A function from Functions.
  RadialMenu& m3 = u.open();
  u.d.move(u.bubble("Functions"));
  CHECK(m3.labelOf(m3.openItem(0)) == "Functions");
  const Vec2 tanh = u.bubble("tanh(A)");
  u.d.move(tanh);
  u.d.click(tanh);
  u.d.step();
  CHECK(u.equation() == "tanh(A)");
  CHECK(u.history() == h0 + 3);
}

TEST_CASE("math face: a value typed into the A box is one undo step, a param write (no recompile) — real dispatch") {
  MathUi u(false, false, kTwoOps);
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

// BR17.F (user 2026-12-18): the variables are an ordered list; dragging a variable's name on the face moves it — the
// rows and ports follow and the first row is the module's first port (where the group's In goes). One undo step.
TEST_CASE("BR17.F math face (real dispatch): B's name dragged above A — B is the first row and the first port; one undo "
          "step; Ctrl+Z puts A back first") {
  MathUi u(false, false, kTwoOps);
  auto order = [&] { return doc::mathLetterOrder(doc::mathInfo(*u.ctx.doc(), u.g)->roles); };
  auto inFeeds = [&] {  // the side the group's In feeds
    for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc()))
      if (w.from == u.g && w.port == doc::kGroupInPort) return w.to;
    return doc::DeviceId{};
  };
  const doc::MathRoles before = doc::mathInfo(*u.ctx.doc(), u.g)->roles;
  REQUIRE(order() == std::vector<uint32_t>{0u, 1u});
  CHECK(inFeeds() == before.sides[0].in);
  constexpr uint32_t kNameB = 10 + 3 * 1 + 1;  // (modules.cpp mathPanel: a row's ids 10 + 3·letter …, its name + 1)
  const doc::PanelElement* name = doc::findDevice(*u.ctx.doc(), u.g).device->panel->find(kNameB);
  REQUIRE(name != nullptr);
  CHECK(name->kind == doc::kMathLetterKind);
  const size_t h0 = u.history();
  const Vec2 from = u.centre(kNameB);
  u.d.drag(u.at(from), u.at({from.x, from.y - doc::kMathRowPitch}), 6);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(order() == std::vector<uint32_t>{1u, 0u});
  CHECK(inFeeds() == before.sides[1].in);
  // The face: B's row on top now (its name and jack at the first row's place).
  CHECK(u.centre(kNameB).y == doctest::Approx(from.y - doc::kMathRowPitch));
  // A short drag (less than half a row) changes nothing.
  const Vec2 b = u.centre(kNameB);
  u.d.drag(u.at(b), u.at({b.x, b.y + 0.3f * doc::kMathRowPitch}), 4);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  u.d.press("Ctrl+Z");
  u.d.step();
  CHECK(order() == std::vector<uint32_t>{0u, 1u});
  CHECK(inFeeds() == before.sides[0].in);
}

TEST_CASE("math face: Tolerance only while the equation has == or !=; the Out scope on a 0 / 1 scale while it gives a "
          "gate; a jack, a value box and a strip scope per letter — every scope bound to the same signals (the letters "
          "in order, then Out), each drawing its own slot") {
  std::vector<std::string> equations;
  for (const doc::MathTemplate& t : doc::mathTemplates()) equations.emplace_back(t.equation);
  for (const char* e : {"A * (A == B)", "if(A != B, C, D)", "x + Y + Z", "1 + 1", "A + B * C - D / F", "2.718 * A + 1.618", "B"}) equations.emplace_back(e);
  size_t full = 0, rounds = 0;
  for (const std::string& text : equations) {
    CAPTURE(text);
    const doc::MathExpr expr = *doc::parseMathExpr(text);
    {  // MX.18b: a template of one operation is the round face on the track too — no rows, no scopes, no tap
      doc::DocumentStore st;
      st.setDeviceLibrary(&devLib());
      const doc::DeviceId g = buildMath(st, text);
      const doc::Panel& p = *doc::findDevice(*st.current(), g).device->panel;
      if (doc::mathPanelOp(p)) {
        CHECK(doc::mathSingleOp(expr).has_value());
        CHECK(doc::panelTaps(p).empty());
        CHECK(p.find(3) == nullptr);  // (no Out scope)
        ++rounds;
        continue;
      }
    }
    ++full;
    FaceRig r(text, 1.0f);
    (void)r.face->worldSize();
    const doc::MathInfo mi = *doc::mathInfo(*r.ctx.doc(), r.g);
    CHECK((r.index(5) >= 0) == expr.tolerance);  // Tolerance
    if (expr.tolerance) CHECK(r.shown(5));
    REQUIRE(r.index(3) >= 0);  // the Out scope
    CHECK(r.shown(3));
    const doc::PanelElement& out = r.element(3).desc();
    CHECK(out.text("scale", "") == (expr.gate ? "gate" : "auto"));
    // The one tap's signals: every letter's side in order, then the group's output (the output twice without a letter).
    std::vector<doc::DeviceId> signals;
    for (const uint32_t l : r.letters) signals.push_back(mi.roles.sides[l].in);
    if (signals.empty()) signals.push_back(r.g);
    signals.push_back(r.g);
    auto bound = [&](const doc::PanelElement& e) {
      std::vector<doc::DeviceId> b;
      for (const doc::Binding& x : e.bindings) {
        CHECK(x.kind == doc::BindingKind::Signal);
        b.push_back(x.device);
      }
      return b;
    };
    CHECK(bound(out) == signals);
    CHECK(out.number("slot", -1.0) == static_cast<double>(signals.size() - 1));
    REQUIRE(r.index(2) >= 0);  // the equation box, showing the canonical text
    CHECK(r.element(2).desc().text(doc::kMathEquationField, "") == doc::mathExprText(expr));
    size_t row = 0;
    for (uint32_t l = 0; l < doc::kMathLetters; ++l) {
      CAPTURE(l);
      CHECK((r.index(10 + 3 * l) >= 0) == expr.uses(l));  // its jack
      CHECK((r.index(12 + 3 * l) >= 0) == expr.uses(l));  // its value box
      CHECK((r.index(doc::kMathStripId + l) >= 0) == expr.uses(l));  // its strip scope
      if (!expr.uses(l)) continue;
      const doc::PanelElement& strip = r.element(doc::kMathStripId + l).desc();
      CHECK(strip.kind == "scope");
      CHECK(bound(strip) == signals);
      CHECK(strip.number("slot", -1.0) == static_cast<double>(row));  // the row's own signal
      CHECK(strip.text("scale", "") == "auto");
      // The row's parts sit on its line, the strip beside the value box.
      const float y = doc::kMathRowTop + doc::kMathRowPitch * static_cast<float>(row);
      const doc::PanelElement& jack = r.element(10 + 3 * l).desc();
      const doc::PanelElement& box = r.element(12 + 3 * l).desc();
      CHECK(jack.y + jack.h * 0.5f == doctest::Approx(y + kRowMid));
      CHECK(box.y + box.h * 0.5f == doctest::Approx(y + kRowMid));
      CHECK(strip.y + strip.h * 0.5f == doctest::Approx(y + kRowMid));
      CHECK(strip.x >= box.x + box.w);
      CHECK(strip.x + strip.w <= out.x);
      ++row;
    }
    // The face is as tall as its rows need, and everything is inside it.
    const doc::Panel& p = *doc::findDevice(*r.ctx.doc(), r.g).device->panel;
    for (const doc::PanelElement& e : p.elements) {
      CHECK(e.x >= 0.0f);
      CHECK(e.y >= 0.0f);
      CHECK(e.x + e.w <= p.width);
      CHECK(e.y + e.h <= p.height);
    }
  }
  CHECK(full >= 4);  // (both kinds in the set)
  CHECK(rounds >= 4);
}

TEST_CASE("MX.7 math face: five letters — five rows, and each row's strip follows its own letter's signal (its auto "
          "range settles on that signal's amplitude), Out's on the sum") {
  const std::string eq = "A + B + C + D + F";  // (E is not a letter: e is Euler's number, MX.8)
  FaceRig r(eq, 1.0f);
  // Letter i: amplitude 2 + i (past the scopes' default ±1, so each strip's range tells which signal it draws), all in
  // phase: Out peaks at their sum, 21.
  r.signal = [](uint32_t l, double t) { return (2.0 + l) * std::sin(2.0 * std::numbers::pi * 110.0 * t); };
  REQUIRE(r.letters.size() == 5);
  REQUIRE(r.tap->channels() == 7);  // the beat, five letters, Out
  CHECK(r.feed->consumers() == 0);
  (void)r.render();
  CHECK(r.feed->consumers() == 1);  // six scopes, one window on the tap
  r.stream(eq, 3.0, 2400, [&] {
    (void)r.face->pollVoices();
    (void)r.render();
  });
  for (const uint32_t l : r.letters) {
    CAPTURE(l);
    const auto range = panel::test::traceRange(r.element(doc::kMathStripId + l));
    REQUIRE(range.has_value());
    const float amp = 2.0f + static_cast<float>(l);
    CHECK(range->second == doctest::Approx(amp).epsilon(0.03));
    CHECK(range->first == doctest::Approx(-amp).epsilon(0.03));
  }
  const auto out = panel::test::traceRange(r.element(3));
  REQUIRE(out.has_value());
  CHECK(out->second == doctest::Approx(21.0).epsilon(0.03));
  CHECK(out->first == doctest::Approx(-21.0).epsilon(0.03));
  CHECK(r.feed->consumers() == 1);
}

TEST_CASE("MX.7 equation box on the face: a refused equation keeps the box open with the parser's message and the "
          "offending offset, the module untouched; fixed and entered it is set; a stored equation too long for the box "
          "is drawn smaller, then cut with an ellipsis — real dispatch through the panel host") {
  FaceRig r(kTwoOps, 1.0f);
  (void)r.render();
  CHECK_FALSE(r.box().typing);
  CHECK(r.box().drawn == kTwoOps);
  CHECK(r.box().drawnPx == doctest::Approx(12.0));
  const doc::Snapshot was = r.ctx.doc();
  r.d->click(r.px(kEquation));
  REQUIRE(r.box().typing);
  CHECK(r.box().text == kTwoOps);  // opens on the stored text
  r.d->type(" + (C");
  r.d->press("Enter");
  r.d->step();
  CHECK(r.ctx.doc() == was);  // refused
  panel::test::EquationState st = r.box();
  REQUIRE(st.typing);  // still open
  CHECK(st.text == "A * B + 1 + (C");
  CHECK_FALSE(st.error.empty());
  doc::MathExprError err;
  REQUIRE_FALSE(doc::parseMathExpr("A * B + 1 + (C", &err).has_value());
  CHECK(st.error.find(err.message) != std::string::npos);
  CHECK(st.errorAt == err.offset);
  (void)r.render();  // (the message and the mark are painted: golden math-face-error)
  // Typing clears the message; the fixed text is set.
  r.d->type(")");
  CHECK(r.box().error.empty());
  r.d->press("Enter");
  r.d->step();
  CHECK(equationOf(*r.ctx.doc(), r.g) == "A * B + 1 + C");
  (void)r.render();
  CHECK_FALSE(r.box().typing);  // (the rebuilt element)
  CHECK(r.box().drawn == "A * B + 1 + C");
  // A longer equation is drawn smaller …
  const std::string longer = "A * (1 - B) + C * (1 - D) + F * (1 - G) + H * (1 - I) + J";
  auto set = [&](const std::string& text) {
    const doc::ops::EditResult e = doc::ops::setMathEquation(*r.ctx.doc(), r.ctx.store().ids(), r.g, text);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(r.ctx.store().dispatch(e->command).ok());
    // (The host's window grows with the face — MX.11: an equation of several operations adds the circuit area — so the
    // panel is drawn at its own size, as on the canvas at zoom 1, not shrunk into the first face's window.)
    const doc::Panel* p = doc::findDevice(*r.ctx.doc(), r.g).device->panel.get();
    REQUIRE(p != nullptr);
    r.d->resize(static_cast<uint32_t>(p->width), static_cast<uint32_t>(p->height), 1.0f);
    r.d->tree().layoutNow();
  };
  set(longer);
  r.d->step();
  (void)r.render();
  CHECK(r.box().drawn == longer);
  CHECK(r.box().drawnPx < 12.0f);
  CHECK(r.box().drawnPx >= 8.0f);
  // … and one that does not fit at the smallest size is cut with an ellipsis (the hover info has all of it).
  std::string huge = "A";
  for (char c = 'B'; c <= 'Z'; ++c)
    if (c != 'E') huge += std::string(" + ") + c + " * " + c;
  set(huge);
  r.d->step();
  (void)r.render();
  const std::string drawn = r.box().drawn;
  CHECK(r.box().drawnPx == doctest::Approx(8.0));
  REQUIRE(drawn.size() > 3);
  CHECK(drawn.substr(drawn.size() - 3) == "\xE2\x80\xA6");
  CHECK(huge.rfind(drawn.substr(0, drawn.size() - 3), 0) == 0);  // a prefix of the text
  CHECK(drawn.size() > 40);                                      // (most of the box's width used)
  std::string title, body;
  r.element(2).describe(r.face->target(), title, body);
  CHECK(body.find(huge) != std::string::npos);
}

// TI.1: where byte boundary x (element-local, from EquationState::stops) of the equation box is, in the rig's device px.
Vec2 boxAt(const FaceRig& r, float x) {
  const ui::Rect er = r.element(2).rect();
  return r.px({er.x0 + x, er.y0 + 13.0f});
}

TEST_CASE("TI.1 equation box as a text field: the opening click puts the caret where it lands; a drag selects and typing "
          "replaces; undo / redo inside the box (the project's history untouched); Ctrl+arrows (Shift: select), "
          "Shift+Home / End, Ctrl+Backspace / Delete; double-click a word, triple-click all, Shift+click extends; Esc "
          "drops the whole edit — real dispatch through the panel host") {
  FaceRig r(kTwoOps, 1.0f);  // ("A * B + 1": the full face's box; MX.18b: A * B alone is round)
  (void)r.render();
  panel::test::EquationState st = r.box();
  REQUIRE_FALSE(st.typing);
  REQUIRE(st.stops.size() == 10);  // the closed box's layout: the stored text, whole
  const std::vector<float> closed = st.stops;
  const size_t h0 = r.ctx.store().history().cursor();
  r.d->click(boxAt(r, closed[3] + 0.4f));  // between "A *" and " B"
  st = r.box();
  REQUIRE(st.typing);
  CHECK(st.text == kTwoOps);
  CHECK(st.caret == 3);
  CHECK(st.anchor == 3);
  CHECK(st.caretShown);
  (void)r.render();
  st = r.box();
  REQUIRE(st.stops.size() == 10);
  for (size_t i = 0; i < 10; ++i) CHECK(st.stops[i] == doctest::Approx(closed[i]));  // nothing moved when it opened
  // A drag from the start to byte 3 selects "A *"; typing replaces the selection.
  r.d->drag(boxAt(r, st.stops[0]), boxAt(r, st.stops[3]), 4);
  st = r.box();
  CHECK(st.anchor == 0);
  CHECK(st.caret == 3);
  r.d->type("C");
  CHECK(r.box().text == "C B + 1");
  // Undo / redo inside the box.
  r.d->press("Ctrl+Z");
  st = r.box();
  CHECK(st.text == kTwoOps);
  CHECK(st.anchor == 0);  // the selection as it was
  CHECK(st.caret == 3);
  r.d->press("Ctrl+Y");
  CHECK(r.box().text == "C B + 1");
  r.d->press("Ctrl+Shift+Z");  // nothing more to redo
  CHECK(r.box().text == "C B + 1");
  r.d->press("Ctrl+Z");
  CHECK(r.box().text == kTwoOps);
  CHECK(r.ctx.store().history().cursor() == h0);
  REQUIRE(r.box().typing);
  // Keys by word.
  r.d->press("End");
  CHECK(r.box().caret == 9);
  r.d->press("Ctrl+Left");
  CHECK(r.box().caret == 8);  // before 1
  r.d->press("Ctrl+Left");
  CHECK(r.box().caret == 6);  // before +
  r.d->press("Ctrl+Shift+Right");
  st = r.box();
  CHECK(st.anchor == 6);
  CHECK(st.caret == 8);
  r.d->press("Shift+Home");
  CHECK(r.box().caret == 0);
  CHECK(r.box().anchor == 6);
  r.d->press("Shift+End");
  CHECK(r.box().caret == 9);
  r.d->press("End");
  r.d->press("Ctrl+Backspace");
  CHECK(r.box().text == "A * B + ");
  r.d->press("Home");
  r.d->press("Ctrl+Delete");
  CHECK(r.box().text == "* B + ");
  r.d->press("Ctrl+Z");
  CHECK(r.box().text == "A * B + ");
  r.d->press("Ctrl+Z");
  CHECK(r.box().text == kTwoOps);
  (void)r.render();
  st = r.box();
  REQUIRE(st.stops.size() == 10);
  // A double-click on B selects the word; a triple-click all; Shift+click extends.
  r.d->doubleClick(boxAt(r, (st.stops[4] + st.stops[5]) * 0.5f));
  CHECK(r.box().anchor == 4);
  CHECK(r.box().caret == 5);
  r.d->down(boxAt(r, st.stops[1]), PointerButton::Left, mod::kNone, 3);
  r.d->up(boxAt(r, st.stops[1]), PointerButton::Left, mod::kNone, 3);
  CHECK(r.box().anchor == 0);
  CHECK(r.box().caret == 9);
  r.d->click(boxAt(r, st.stops[1]));
  CHECK(r.box().caret == 1);
  r.d->click(boxAt(r, st.stops[4]), mod::kShift);
  CHECK(r.box().anchor == 1);
  CHECK(r.box().caret == 4);
  // Esc drops the whole edit.
  r.d->type("x");
  r.d->press("Escape");
  CHECK_FALSE(r.box().typing);
  CHECK(equationOf(*r.ctx.doc(), r.g) == kTwoOps);
  CHECK(r.ctx.store().history().cursor() == h0);
}

TEST_CASE("TI.1 equation box: the caret blinks at ui::kCaretBlinkSeconds while typing (a repaint per blink, never per "
          "frame), a key shows it again, and nothing is pending once the box closes") {
  FaceRig r(kTwoOps, 1.0f);
  (void)r.render();
  CHECK(r.face->nextWake() == std::numeric_limits<double>::infinity());
  r.d->click(r.px(kEquation));
  REQUIRE(r.box().typing);
  CHECK(r.box().caretShown);
  CHECK(r.face->nextWake() < std::numeric_limits<double>::infinity());
  r.d->advance(0.1);
  CHECK(r.box().caretShown);
  r.d->advance(0.6);
  CHECK_FALSE(r.box().caretShown);
  r.d->advance(0.53);
  CHECK(r.box().caretShown);
  r.d->advance(0.45);  // (the periods: off 0.53 … 1.06 s after the click, on 1.06 … 1.59, off from 1.59)
  CHECK_FALSE(r.box().caretShown);
  r.d->type("+");
  CHECK(r.box().caretShown);  // a key shows it
  r.d->advance(0.1);
  CHECK(r.box().caretShown);
  const uint64_t f0 = r.d->framesDrawn();
  r.d->advance(2.12);
  const uint64_t frames = r.d->framesDrawn() - f0;
  CHECK(frames >= 3);
  CHECK(frames <= 6);  // ≈ 2.12 / 0.53
  r.d->press("Escape");
  r.d->advance(0.1);
  CHECK(r.face->nextWake() == std::numeric_limits<double>::infinity());
  const uint64_t f1 = r.d->framesDrawn();
  r.d->advance(2.0);
  CHECK(r.d->framesDrawn() == f1);
}

TEST_CASE("bug 2026-12-08_17-25-29: a Math face whose circuit stops being an expression (the cable into Out taken off) "
          "shows ? and the reason; put back, the equation shows again (the fit is redone for the new text)") {
  FaceRig r("A * (1 - B)", 1.0f);
  (void)r.render();
  CHECK(r.box().drawn == "A * (1 - B)");
  auto dispatch = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(r.ctx.store().dispatch(e->command).ok());
    r.d->step();
  };
  doc::Wire out{};
  size_t n = 0;
  for (const doc::Wire& w : doc::wiresOf(*r.ctx.doc()))
    if (w.to == r.g && w.param == doc::kGroupOutPort && !w.normal) {
      out = w;
      ++n;
    }
  REQUIRE(n == 1);
  const doc::WireId gone[] = {out.id};
  dispatch(doc::ops::deleteWires(*r.ctx.doc(), gone));
  const std::optional<doc::MathInfo> mi = doc::mathInfo(*r.ctx.doc(), r.g);
  REQUIRE(mi.has_value());
  REQUIRE(mi->equation.empty());
  REQUIRE_FALSE(mi->reason.empty());
  (void)r.render();
  const std::string drawn = r.box().drawn;
  CHECK(drawn.rfind("? ", 0) == 0);
  CHECK(drawn.find(mi->reason) != std::string::npos);
  CHECK(r.box().drawnPx <= 8.0f);  // small text
  std::string title, body;
  r.element(2).describe(r.face->target(), title, body);
  CHECK(body.find(mi->reason) != std::string::npos);
  dispatch(doc::ops::connectWire(*r.ctx.doc(), r.ctx.store().ids(), out.from, out.port, r.g, std::string(doc::kGroupOutPort)));
  CHECK(equationOf(*r.ctx.doc(), r.g) == "A * (1 - B)");
  (void)r.render();
  CHECK(r.box().drawn == "A * (1 - B)");
  CHECK(r.box().drawnPx == doctest::Approx(12.0));
}

TEST_CASE("math face: the scopes are ONE consumer of the trace tap — acquired at the first paint, never while unpainted, "
          "let go when painting stops") {
  FaceRig r("A > B * 2", 1.0f);  // (MX.18b: two operations — the full face; A > B alone is round, no scopes)
  for (int k = 0; k < 3; ++k) (void)r.face->pollVoices();
  CHECK(r.feed->consumers() == 0);  // never painted: nothing read
  CHECK_FALSE(r.tap->wanted());
  (void)r.render();
  CHECK(r.feed->consumers() == 1);  // the Out scope (a gate) and the two strips: one window on the tap
  CHECK(r.tap->wanted());
  r.stream("A > B * 2", 0.1);
  CHECK(r.face->pollVoices());
  // Not painted any more (the host hidden): a poll after 0.5 s asks for one repaint; none comes — let go.
  Clock::now() += 1.0;
  CHECK(r.face->pollVoices());
  Clock::now() += 0.1;
  CHECK_FALSE(r.face->pollVoices());
  CHECK(r.feed->consumers() == 0);
  CHECK_FALSE(r.tap->wanted());
}

TEST_CASE("MX.5 math face on the canvas (bug 2026-12-06_10-03-18): while the trace tap streams, the canvas keeps "
          "polling and repainting the scopes by itself — at the ticket's zoom 0.7856 and zoomed in (1.0) — with no other "
          "live face on screen") {
  for (const double zoom : {0.7856, 1.0}) {
    CAPTURE(zoom);
    MathUi u(false, false, kTwoOps);  // (the full face: its scopes and their tap)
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
    const auto stream = [&](int steps) {
      for (int step = 0; step < steps; ++step) {
        for (uint32_t j = 0; j < 2400; ++j) {
          const double t = static_cast<double>(at + j) / kSr;
          a[j] = static_cast<float>(0.8 * std::sin(2.0 * std::numbers::pi * 110.0 * t));
          b[j] = static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * 27.5 * t));
          beat[j] = static_cast<float>(t * 2.0);
          out[j] = a[j] * b[j] + 1.0f;  // (kTwoOps)
        }
        const float* ch[4] = {beat.data(), a.data(), b.data(), out.data()};
        tap->write(ch, 4, 2400);
        at += 2400;
        (void)feed->step(clock += 0.05);
        u.d.advance(0.05);
        animating = animating && u.view().canvas().animatingFaces();
      }
    };
    stream(20);
    const uint64_t paints = u.view().canvas().stats().paints - paints0;
    MESSAGE("zoom " << zoom << ": " << paints << " paints in 1 s of streaming");
    CHECK(animating);     // the face poll stays armed while the tap streams
    CHECK(paints >= 10);  // and the scopes are repainted with it (they were frozen: 0)
    // AQ.9: scrolled out of the view, or the circuit closed, the scopes let the tap go; back, they take it again.
    circuit::CircuitCanvas::View away = v;
    away.x += 20000.0;
    u.view().canvas().setView(away);
    stream(4);
    CHECK(feed->consumers() == 0);
    u.view().canvas().setView(v);
    stream(4);
    CHECK(feed->consumers() == 1);
    u.view().setShown(false, false);
    stream(4);
    CHECK(feed->consumers() == 0);
    u.view().setShown(true, false);
    u.view().canvas().setView(v);
    stream(4);
    CHECK(feed->consumers() == 1);
    // The tap stops (the transport stopped): once the feed has settled the poll is let go (no idle repaint).
    for (int step = 0; step < 80; ++step) {
      (void)feed->step(clock += 0.05);
      u.d.advance(0.05);
    }
    CHECK_FALSE(u.view().canvas().animatingFaces());
    MetaFace::setClock(nullptr);
  }
}

TEST_CASE("render: math-face-1var / -2var / -gate / -4var / -error (MX.7 face: one, two and four rows with their strips, "
          "a compare's gate with Tolerance, a refused equation in the open box; signals flowing), 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    checkImage("math-face-1var" + sfx, faceImage("tanh(3A)", s));
    checkImage("math-face-2var" + sfx, faceImage("A * (1 - B)", s));
    checkImage("math-face-gate" + sfx, faceImage("A == B * 2", s));  // (MX.18b: A == B alone is round)
    checkImage("math-face-4var" + sfx, faceImage("A * (1 - B) + C * D", s));
    // The error state: typed through the host, Enter refused.
    FaceRig r("A * (1 - B)", s);
    (void)r.render();
    r.stream("A * (1 - B)", 0.5);
    CHECK(r.face->pollVoices());
    r.d->click(r.px(kEquation));
    r.d->type(" + sin(C");
    r.d->press("Enter");
    r.d->step();
    REQUIRE(r.box().typing);
    REQUIRE_FALSE(r.box().error.empty());
    checkImage("math-face-error" + sfx, r.render());
  }
}

TEST_CASE("render: math-face-typing (TI.1: the open equation box with a selection and the caret bar), 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    FaceRig r("A * (1 - B)", s);
    (void)r.render();
    r.stream("A * (1 - B)", 0.5);
    CHECK(r.face->pollVoices());
    r.d->click(r.px(kEquation));  // the caret after the text
    r.d->press("Ctrl+Shift+Left");
    r.d->press("Ctrl+Shift+Left");  // "B)" selected, the caret before B
    REQUIRE(r.box().typing);
    REQUIRE(r.box().anchor == 11);
    REQUIRE(r.box().caret == 9);
    checkImage(std::string("math-face-typing") + (s == 1.0f ? "-1x" : "-2x"), r.render());
    CHECK(r.box().caretShown);
  }
}

TEST_CASE("TI.1 equation box on the canvas (the shell's window): Ctrl+Left and Ctrl+Z reach the open box — the box's "
          "typing is undone, never the project — Enter sets the text; Ctrl+Z after it undoes the project — real dispatch") {
  MathUi u(false, false, kTwoOps);
  const size_t h0 = u.history();
  u.d.click(u.at(kEquation));  // the caret after "A * B + 1"
  u.d.press("Ctrl+Left");      // before 1
  u.d.type("C * ");
  u.d.press("Ctrl+Z");  // the box's typing
  CHECK(u.equation() == kTwoOps);
  CHECK(u.history() == h0);
  u.d.type("(C - ");
  u.d.press("End");
  u.d.type(")");
  u.d.press("Enter");
  u.d.step();
  CHECK(u.equation() == "A * B + (C - 1)");
  CHECK(u.history() == h0 + 1);
  u.d.press("Ctrl+Z");  // the box closed: the project's undo
  u.d.step();
  CHECK(u.equation() == kTwoOps);
}

TEST_CASE("BR.A: a trace scope shows −1 … 1; a value beyond it widens the range slowly to what it spanned over the last "
          "~5 s, and the range relaxes back to ±1 once those extremes age out") {
  FaceRig r("A + 2 * B", 1.0f);  // (a scope per signal: A's and B's strips, Out; MX.18b: A + B alone is round)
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
      r.tap->write(ch, 4, kStep);
      r.at += kStep;
      (void)r.feed->step(r.clock += 0.05);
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
  MathUi u(true, false, kTwoOps);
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
  CHECK(near(outPortPoint(n, 0), {n.x + u.jackOut().x * n.scale, n.y + u.jackOut().y * n.scale}));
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
  MathUi u(true, false, kTwoOps);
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
  REQUIRE(u.view().canvas().pinAt(u.at(u.jackOut())).valid());
  CHECK_FALSE(u.view().canvas().pinAt(u.at(u.jackOut())).input);
  REQUIRE(wireFromTo(*u.ctx.doc(), u.g, u.vca) == nullptr);
  u.d.drag(u.at(u.jackOut()), *vcaIn, 8);
  u.d.step();
  const doc::Wire* o = wireFromTo(*u.ctx.doc(), u.g, u.vca);
  REQUIRE(o != nullptr);
  CHECK(o->port == doc::kMainPort);
  CHECK(o->param == doc::kMainPort);
  CHECK(u.history() == h0 + 1);
}

TEST_CASE("MX.5 math face: the Envelope Follower's Out jack (its output is Env) cabled onto In B — B is the cable, the typed "
          "value replaced and dimmed; and onto the B box — a unipolar Depth cable into B (Env -> a knob) — real dispatch") {
  MathUi u(false, true, kTwoOps);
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

TEST_CASE("MX.21 math face on the canvas (real dispatch): a cable dragged onto In B — B's value box shows the cable's live "
          "value (the trace tap's newest B, in the signal colour), not B's typed value; it follows the signal as the canvas "
          "polls; the cable taken off (undo): the typed value again") {
  MathUi u(true, false, kTwoOps);
  REQUIRE(u.d.enableGpu().ok());
  static TestDriver* gDriver = nullptr;
  gDriver = &u.d;
  MetaFace::setClock(+[]() -> double { return 100.0 + gDriver->now(); });
  const doc::MathInfo mi = *doc::mathInfo(*u.ctx.doc(), u.g);
  // The face's trace tap on a manual feed (as the app's hub gives it): the beat, A, B, Out.
  auto tap = std::make_shared<TapRing>(4, 1u << 16, 4096);
  auto feed = std::make_shared<devices::SpectrumFeed>(*tap, devices::AnalysisHub::config(kSr), devices::SpectrumFeed::Manual{});
  const std::vector<doc::PanelTap> taps = doc::panelTaps(*doc::findDevice(*u.ctx.doc(), u.g).device->panel);
  REQUIRE(taps.size() == 1);
  u.ctx.setAnalysisSource([](doc::DeviceId) -> std::shared_ptr<TapRing> { return nullptr; }, kSr);
  REQUIRE(u.ctx.analysisHub() != nullptr);
  u.ctx.analysisHub()->setPathSource([tap](doc::DeviceId, std::string_view) { return tap; });
  u.ctx.analysisHub()->adoptPath(taps[0].device, doc::traceTapPath(taps[0]), tap, feed);
  // B's value box as the canvas's face draws it.
  auto boxB = [&]() -> std::string {
    const uint32_t v = u.view().scene().sceneNode[u.view().patch().nodeOf(u.g)];
    auto* f = dynamic_cast<panel::GroupPanelFace*>(u.view().canvas().hostedFace(v));
    REQUIRE(f != nullptr);
    const int32_t i = f->indexOf(12 + 3 * 1);
    REQUIRE(i >= 0);
    const std::optional<std::string> s = panel::test::numberText(f->element(static_cast<size_t>(i)), f->target());
    REQUIRE(s.has_value());
    return *s;
  };
  uint64_t at = 0;
  double clock = 1.0;
  // `steps` × 50 ms of A = 0.5 and B = b(t), Out = A * B + 1.
  auto stream = [&](int steps, const std::function<double(double)>& b) {
    std::vector<float> beat(2400), xa(2400), xb(2400), out(2400);
    for (int step = 0; step < steps; ++step) {
      for (uint32_t j = 0; j < 2400; ++j) {
        const double t = static_cast<double>(at + j) / kSr;
        beat[j] = static_cast<float>(t * 2.0);
        xa[j] = 0.5f;
        xb[j] = static_cast<float>(b(t));
        out[j] = xa[j] * xb[j] + 1.0f;
      }
      const float* ch[4] = {beat.data(), xa.data(), xb.data(), out.data()};
      tap->write(ch, 4, 2400);
      at += 2400;
      (void)feed->step(clock += 0.05);
      u.d.advance(0.05);
    }
  };
  u.d.advance(0.1);
  CHECK(boxB() == "1.00");  // B typed 1, no cable: the typed value
  stream(4, [](double) { return 0.37; });
  CHECK(boxB() == "1.00");  // (the tap streams, but nothing replaces B: still the typed value)
  // A cable from the VCA's output onto In B (real dispatch).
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
  u.d.drag(*vcaOut, u.at(kJackB), 8);
  u.d.step();
  REQUIRE(wireFromTo(*u.ctx.doc(), u.vca, mi.roles.sides[1].in) != nullptr);
  REQUIRE(doc::panelTaps(*doc::findDevice(*u.ctx.doc(), u.g).device->panel).size() == 1);
  CHECK(doc::traceTapPath(doc::panelTaps(*doc::findDevice(*u.ctx.doc(), u.g).device->panel)[0]) == doc::traceTapPath(taps[0]));
  stream(4, [](double) { return 0.37; });
  CHECK(boxB() == "0.37");  // the cable's value, not B's typed 1
  CHECK(u.view().canvas().animatingFaces());  // (polled while the tap streams)
  // It follows the signal as the canvas polls (no poll of the test's own).
  stream(4, [](double) { return -2.5; });
  CHECK(boxB() == "-2.50");
  // AQ.9: … also after it stood still for two seconds (box and plot let the tap go after half a second of that).
  auto dotY = [&]() -> double {
    const uint32_t v = u.view().scene().sceneNode[u.view().patch().nodeOf(u.g)];
    auto* f = dynamic_cast<panel::GroupPanelFace*>(u.view().canvas().hostedFace(v));
    REQUIRE(f != nullptr);
    const int32_t i = f->indexOf(doc::kMathPlotId);
    REQUIRE(i >= 0);
    const std::optional<panel::test::MathPlotState> s = panel::test::mathPlotState(f->element(static_cast<size_t>(i)));
    REQUIRE(s.has_value());
    REQUIRE(s->dot);
    return s->dotAt.y;
  };
  stream(40, [](double) { return -2.5; });
  CHECK(boxB() == "-2.50");
  const double stood = dotY();  // Out = 0.5 · −2.5 + 1 = −0.25
  stream(4, [](double) { return -0.5; });
  CHECK(boxB() == "-0.50");
  CHECK(dotY() < stood - 2.0);  // Out = 0.75: higher on the plot (its view is −1 … 1)
  stream(4, [](double t) { return 2.0 * t; });
  {
    const double want = 2.0 * static_cast<double>(at - 1) / kSr;
    CHECK(std::stod(boxB()) == doctest::Approx(want).epsilon(0.01));
  }
  // Undo: no cable — the typed value again.
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  u.d.advance(0.1);
  CHECK(wireFromTo(*u.ctx.doc(), u.vca, mi.roles.sides[1].in) == nullptr);
  CHECK(boxB() == "1.00");
  MetaFace::setClock(nullptr);
}

TEST_CASE("MX.7 math face: an equation typed with C adds a third jack on the closed face, and a cable dragged onto it is "
          "a wire into C's input (one undo step; C's typed value replaced) — real dispatch") {
  MathUi u(true, false, kTwoOps);
  const size_t h0 = u.history();
  u.d.click(u.at(kEquation));  // (the caret after the stored A * B + 1)
  u.d.type(" + C");
  u.d.press("Enter");
  u.d.step();
  REQUIRE(u.equation() == "A * B + 1 + C");
  REQUIRE(u.history() == h0 + 1);
  const doc::MathSide c = doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[2];
  REQUIRE(c.valid());
  // C's pin sits on its jack, in the third row.
  const Node& n = u.node();
  const int32_t pin = n.input("@" + std::to_string(c.in.value));
  REQUIRE(pin >= 0);
  CHECK(n.inputs[static_cast<size_t>(pin)].jack);
  const graph::Point2 at = inPortPoint(n, static_cast<size_t>(pin));
  CHECK(std::fabs(at.x - (n.x + kJackC.x * n.scale)) < 0.01f);
  CHECK(std::fabs(at.y - (n.y + kJackC.y * n.scale)) < 0.01f);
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
  REQUIRE(u.view().canvas().pinAt(u.at(kJackC)).valid());
  CHECK(u.view().canvas().pinAt(u.at(kJackC)).input);
  REQUIRE(wiresInto(*u.ctx.doc(), c.in, doc::kMainPort) == 0);
  u.d.drag(*vcaOut, u.at(kJackC), 8);
  u.d.step();
  CHECK(wiresInto(*u.ctx.doc(), c.in, doc::kMainPort) == 1);
  const doc::Wire* w = wireFromTo(*u.ctx.doc(), u.vca, c.in);
  REQUIRE(w != nullptr);
  CHECK(u.history() == h0 + 2);
  for (const doc::Wire& x : doc::wiresOf(*u.ctx.doc()))
    if (x.normal && x.from == c.value) CHECK(doc::normalOverridden(*u.ctx.doc(), x));  // C is the cable now
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(wiresInto(*u.ctx.doc(), c.in, doc::kMainPort) == 0);
  CHECK(u.equation() == "A * B + 1 + C");
}

TEST_CASE("MX.4 math face: the scene rebuilt while a cable is drawn out of a jack (the equation set mid-drag) — no crash, "
          "the drop still wires — real dispatch") {
  MathUi u(true, false, kTwoOps);  // (the full face; the edit mid-drag turns it round)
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
  const Vec2 from = u.at(u.jackOut());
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

// ---- MX.7: crash evidence for this executable ------------------------------------------------------------------------
// `render: math-face-*` has segfaulted in a few full runs of pq_tests_views under load (MX.6: ~7 of 25, MX.7a: once) and
// never when looked for (MX.7: 0 of 12 full and 100 single-file runs under a debugger, CPU load and a build), so nobody has a stack. A first-chance handler
// for the whole executable: on the first access violation / illegal instruction / divide by zero it prints the faulting
// address and the stack as module+offset, and whether the thread is the one that runs the tests (a driver thread is
// not), then lets the exception go on to doctest's own handler. One print per process; no cost until a fault.
// Also where that thread began, which says whose it is, and what lies on its stack: a call to nothing (address 0) has no
// frames to walk, but whoever made it has left its return address there, on top.
// Any other exception (doctest calls it "Unhandled SEH exception" and names no code) gets one line, the first eight of a process:
// most are caught by who raised them. Not C++ ones, a thread's name or debug text.
#include <windows.h>  // (WIN32_LEAN_AND_MEAN, NOMINMAX: the build's)

#include <atomic>
#include <cstdio>
#include <cstring>

namespace {

void crashWhere(const void* addr, char* out, size_t n) {
  HMODULE m = nullptr;
  char path[MAX_PATH] = "?";
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(addr), &m) != 0 &&
      m != nullptr && GetModuleFileNameA(m, path, MAX_PATH) != 0) {
    const char* base = std::strrchr(path, 0x5C);  // the last backslash
    std::snprintf(out, n, "%s+0x%llx", base != nullptr ? base + 1 : path,
                  static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(addr) - reinterpret_cast<uintptr_t>(m)));
  } else {
    std::snprintf(out, n, "%p (no module)", addr);
  }
}

// The Win32 start address of this thread (null: not told).
const void* threadStart() {
  using Query = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
  const HMODULE nt = GetModuleHandleA("ntdll.dll");
  const auto query = nt != nullptr ? reinterpret_cast<Query>(reinterpret_cast<void*>(GetProcAddress(nt, "NtQueryInformationThread"))) : nullptr;
  constexpr int kWin32StartAddress = 9;  // ThreadQuerySetWin32StartAddress
  const void* at = nullptr;
  return query != nullptr && query(GetCurrentThread(), kWin32StartAddress, &at, sizeof at, nullptr) >= 0 ? at : nullptr;
}

const DWORD gTestThread = GetCurrentThreadId();  // (static initialisation runs on the thread that runs the tests)

LONG CALLBACK crashTrace(EXCEPTION_POINTERS* x) {
  const EXCEPTION_RECORD& r = *x->ExceptionRecord;
  if (r.ExceptionCode != EXCEPTION_ACCESS_VIOLATION && r.ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION &&
      r.ExceptionCode != EXCEPTION_INT_DIVIDE_BY_ZERO && r.ExceptionCode != EXCEPTION_PRIV_INSTRUCTION) {
    constexpr DWORD kCpp = 0xE06D7363, kThreadName = 0x406D1388, kDebugText = 0x40010006, kDebugTextWide = 0x4001000A;
    static std::atomic<int> others{0};
    if (r.ExceptionCode == kCpp || r.ExceptionCode == kThreadName || r.ExceptionCode == kDebugText || r.ExceptionCode == kDebugTextWide || others.fetch_add(1) >= 8)
      return EXCEPTION_CONTINUE_SEARCH;
    char at[MAX_PATH + 32], began[MAX_PATH + 32];
    crashWhere(r.ExceptionAddress, at, sizeof at), crashWhere(threadStart(), began, sizeof began);
    std::fprintf(stderr, "\n[crash trace] exception 0x%08lX at %s on thread %lu, which began at %s (%s)\n", r.ExceptionCode, at, GetCurrentThreadId(), began,
                 GetCurrentThreadId() == gTestThread ? "the thread running the tests" : "ANOTHER thread, not the tests'");
    std::fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
  }
  static std::atomic<bool> printed{false};
  if (printed.exchange(true)) return EXCEPTION_CONTINUE_SEARCH;
  char w[MAX_PATH + 32];
  crashWhere(r.ExceptionAddress, w, sizeof w);
  std::fprintf(stderr, "\n[crash trace] first-chance exception 0x%08lX at %s on thread %lu (%s)\n", r.ExceptionCode, w, GetCurrentThreadId(),
               GetCurrentThreadId() == gTestThread ? "the thread running the tests" : "ANOTHER thread, not the tests'");
  if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2)
    std::fprintf(stderr, "[crash trace] %s address 0x%llx\n", r.ExceptionInformation[0] == 0 ? "reading" : r.ExceptionInformation[0] == 1 ? "writing" : "executing",
                 static_cast<unsigned long long>(r.ExceptionInformation[1]));
  void* frames[62];
  const USHORT n = CaptureStackBackTrace(0, 62, frames, nullptr);
  for (USHORT i = 0; i < n; ++i) {
    crashWhere(frames[i], w, sizeof w);
    std::fprintf(stderr, "[crash trace]   #%u %s\n", static_cast<unsigned>(i), w);
  }
  crashWhere(threadStart(), w, sizeof w);
  std::fprintf(stderr, "[crash trace] the thread began at %s\n", w);
  ULONG_PTR low = 0, high = 0;
  GetCurrentThreadStackLimits(&low, &high);
  int told = 0;
  for (ULONG_PTR at = x->ContextRecord->Rsp, k = 0; k < 512 && told < 24 && at >= low && at + sizeof(void*) <= high; ++k, at += sizeof(void*)) {
    const void* word = nullptr;
    std::memcpy(&word, reinterpret_cast<const void*>(at), sizeof word);
    HMODULE m = nullptr;
    if (word == nullptr || GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCSTR>(word), &m) == 0) continue;
    crashWhere(word, w, sizeof w);
    std::fprintf(stderr, "[crash trace]   on its stack, +%u: %s\n", static_cast<unsigned>(8 * k), w), ++told;
  }
  std::fflush(stderr);
  return EXCEPTION_CONTINUE_SEARCH;
}

const PVOID gCrashTrace = AddVectoredExceptionHandler(1, &crashTrace);

}  // namespace

// ---- MX.12: the function plot ---------------------------------------------------------------------------------------
namespace {

panel::test::MathPlotState plotOf(const FaceRig& r) {
  REQUIRE(r.index(doc::kMathPlotId) >= 0);
  return *panel::test::mathPlotState(r.element(doc::kMathPlotId));
}
// The value a plot point stands for (its y back through the plot's axis: element rect inset 4).
double plotValue(const FaceRig& r, const panel::test::MathPlotState& s, float y) {
  const doc::PanelElement& e = r.element(doc::kMathPlotId).desc();
  const double y0 = 4.0, y1 = e.h - 4.0;
  return s.lo + (y1 - y) / (y1 - y0) * (s.hi - s.lo);
}
// MX.14: a click on the plot's chip (0 Response, 1 z-plane), through the host; the chips are laid out at a paint.
void showView(FaceRig& r, int chip) {
  (void)r.render();
  const panel::test::MathPlotState s = plotOf(r);
  const Rect e = r.element(doc::kMathPlotId).rect(), c = s.chips[chip];
  REQUIRE(c.x1 > c.x0);
  r.d->click(r.px({e.x0 + (c.x0 + c.x1) * 0.5f, e.y0 + (c.y0 + c.y1) * 0.5f}));
  r.d->step();
}
// The plot's centre (face units), and a drag from it by `by` (face units) — through the host.
Vec2 plotCentre(const FaceRig& r) {
  const Rect e = r.element(doc::kMathPlotId).rect();
  return {(e.x0 + e.x1) * 0.5f, (e.y0 + e.y1) * 0.5f};
}
void turn(FaceRig& r, Vec2 by) {
  const Vec2 c = plotCentre(r);
  r.d->drag(r.px(c), r.px({c.x + by.x, c.y + by.y}), 6);
  r.d->step();
}
// Types `text` into the value box of the face's row `row` (Ctrl+click: SW.7), through the host.
void typeValue(FaceRig& r, int row, std::string_view text) {
  r.d->click(r.px(rowAt(66.0f, row)), mod::kCtrl);
  r.d->type(text);
  r.d->press("Enter");
  r.d->step();
}

}  // namespace

TEST_CASE("MX.12 math face: the plot is Out over A from −1 to 1; a value typed into B's box (real dispatch) moves it; "
          "the curve is computed only when a value changes, never per paint, and not before the face is painted") {
  FaceRig r("A * (1 - B)", 1.0f);
  REQUIRE(r.index(doc::kMathPlotId) >= 0);
  CHECK(plotOf(r).evaluations == 0);  // (made, never painted: nothing computed)
  (void)r.render();
  panel::test::MathPlotState s = plotOf(r);
  CHECK(s.mode == panel::test::MathPlotState::Mode::Static);
  REQUIRE(s.curve);
  CHECK(s.evaluations == 1);
  // B = 1 (the fresh module's A * B kept B's typed 1): Out = 0 everywhere — a flat line, the axis ±1 about it.
  REQUIRE(s.points.size() >= 2);
  CHECK(plotValue(r, s, s.points.front().y) == doctest::Approx(0.0).scale(1.0));
  CHECK(plotValue(r, s, s.points.back().y) == doctest::Approx(0.0).scale(1.0));
  CHECK(s.hi == doctest::Approx(1.0));
  CHECK(s.lo == doctest::Approx(-1.0));
  for (int k = 0; k < 3; ++k) (void)r.render();
  CHECK(plotOf(r).evaluations == 1);  // repaints draw the cached curve
  typeValue(r, 1, "0.75");
  (void)r.render();
  s = plotOf(r);
  CHECK(s.evaluations == 2);
  CHECK(plotValue(r, s, s.points.back().y) == doctest::Approx(0.25).epsilon(1e-3));
  CHECK(plotValue(r, s, s.points.front().y) == doctest::Approx(-0.25).epsilon(1e-3));
  CHECK(s.hi == 1.0);  // (MX.24: the view is fixed at ±1 — never fitted to the curve)
  CHECK(s.lo == -1.0);
  // The live dot: the tap's newest (A, Out) sample — B streamed at its typed 0.75 — on the curve.
  r.signal = [](uint32_t l, double t) { return l == 0 ? 0.8 * std::sin(2.0 * std::numbers::pi * 110.0 * t) : 0.75; };
  r.stream("A * (1 - B)", 0.2);
  CHECK(r.face->pollVoices());
  (void)r.render();
  s = plotOf(r);
  REQUIRE(s.dot);
  CHECK(s.evaluations == 2);  // (B is typed, not cabled: the live samples do not move the curve)
  // The curve's y at the dot's x (linear between the points).
  const auto it = std::lower_bound(s.points.begin(), s.points.end(), s.dotAt.x, [](const Vec2& p, float x) { return p.x < x; });
  REQUIRE(it != s.points.begin());
  REQUIRE(it != s.points.end());
  const Vec2 a = *(it - 1), b = *it;
  const float yAt = a.y + (b.y - a.y) * (s.dotAt.x - a.x) / std::max(1e-6f, b.x - a.x);
  CHECK(std::fabs(s.dotAt.y - yAt) < 0.3f);
}

TEST_CASE("MX.12 math face: a gate's plot steps cleanly (one vertical edge at the threshold); an equation without A plots "
          "against its first letter") {
  {
    FaceRig r("A > B * 2", 1.0f);  // (MX.18b: A > B alone is round — no plot)
    typeValue(r, 1, "0.25");
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    REQUIRE(s.curve);
    size_t rises = 0;
    for (size_t k = 0; k + 1 < s.points.size(); ++k)
      if (std::fabs(s.points[k + 1].y - s.points[k].y) > 0.5f) {
        ++rises;
        CHECK(std::fabs(s.points[k + 1].x - s.points[k].x) < 0.01f);  // vertical: no slanted segment across a cell
      }
    CHECK(rises == 1);
  }
  {
    FaceRig r("C * 2 + B", 1.0f);
    (void)r.render();
    CHECK(plotOf(r).letter == 1);  // B
  }
}

TEST_CASE("MX.12 math face: an equation with delays plots its magnitude response (a typed one-pole: 0 dB at 20 Hz, "
          "falling); nonlinear with memory: MX.20's local curve at the operating point, none across a step; unstable — "
          "no curve, the reason instead; no plot without an equation's letter, none on the compact face") {
  {
    FaceRig r("A * B + y[-1] * (1 - B)", 1.0f);
    typeValue(r, 1, "0.05");
    showView(r, 0);
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.mode == panel::test::MathPlotState::Mode::Response);
    REQUIRE(s.curve);
    CHECK(s.label.empty());
    CHECK(plotValue(r, s, s.points.front().y) == doctest::Approx(0.0).epsilon(0.05).scale(1.0));
    CHECK(plotValue(r, s, s.points.back().y) < -20.0);  // (B / (2 − B) at Nyquist: −32 dB)
    for (size_t k = 0; k + 1 < s.points.size(); ++k) CHECK(s.points[k + 1].y >= s.points[k].y - 1e-3f);  // falling
  }
  {
    // MX.20: the z-plane's linearisation (A typed 0: tanh's slope 1 at rest, the one-pole 0.9 — 20 dB at 20 Hz), named.
    FaceRig r("tanh(A + 0.9 * y[-1])", 1.0f);
    showView(r, 0);
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    REQUIRE(s.curve);
    CHECK(std::find(s.labels.begin(), s.labels.end(), "small-signal at A = 0, y = 0") != s.labels.end());
    CHECK(plotValue(r, s, s.points.front().y) == doctest::Approx(20.0).epsilon(0.02));
  }
  {
    FaceRig r("(A > 0) + 0.5 * y[-1]", 1.0f);  // (a step at the operating point: no slope to linearise)
    showView(r, 0);
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK_FALSE(s.curve);
    CHECK(s.label == "nonlinear with memory: no single curve");
  }
  {
    FaceRig r("A + y[-1]", 1.0f);
    showView(r, 0);
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK_FALSE(s.curve);
    CHECK(s.label == "unstable: the response does not decay");
  }
  // The panel model: no letter, the compact face, the round face (MX.18b: one operation, on a track too), the
  // no-equation state — no plot.
  doc::MathRoles roles;
  doc::IdSource ids;
  (void)doc::mathBlocks(ids, {}, *doc::parseMathExpr("A * B"), &roles);
  auto plots = [](const doc::Panel& p) {
    return std::count_if(p.elements.begin(), p.elements.end(), [](const doc::PanelElement& e) { return e.kind == doc::kMathPlotKind; });
  };
  CHECK(plots(doc::mathPanel(*doc::parseMathExpr("A * B"), roles, false)) == 0);
  CHECK(plots(doc::mathPanel(*doc::parseMathExpr("A * B"), roles, true)) == 0);
  {
    doc::MathRoles two;
    doc::IdSource ids3;
    (void)doc::mathBlocks(ids3, {}, *doc::parseMathExpr("A * B + 1"), &two);
    CHECK(plots(doc::mathPanel(*doc::parseMathExpr("A * B + 1"), two, false)) == 1);
    CHECK(plots(doc::mathPanel(*doc::parseMathExpr("A * B + 1"), two, true)) == 0);
  }
  CHECK(plots(doc::mathPanel(doc::MathExpr{}, roles, false, "nothing reaches Out", "A * B")) == 0);
  doc::MathRoles none;
  doc::IdSource ids2;
  (void)doc::mathBlocks(ids2, {}, *doc::parseMathExpr("0.5"), &none);
  CHECK(plots(doc::mathPanel(*doc::parseMathExpr("0.5"), none, false)) == 0);
}

TEST_CASE("render: math-plot-steps / -response / -nocurve (MX.12: a staircase's clean edges, a one-pole's magnitude "
          "response, nonlinear with memory's label — MX.20: a step at the operating point, tanh's loop has its local "
          "curve now; signals flowing), 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    checkImage("math-plot-steps" + sfx, faceImage("floor(4 * A) / 4", s));
    checkImage("math-plot-response" + sfx, faceImage("0.1 * A + 0.9 * y[-1]", s, [](FaceRig& r) { showView(r, 0); }));
    checkImage("math-plot-nocurve" + sfx, faceImage("(A > 0) + 0.5 * y[-1]", s, [](FaceRig& r) { showView(r, 0); }));
  }
}

// ---- MX.14: the z-plane ---------------------------------------------------------------------------------------------
namespace {
constexpr const char* kBiquad = "0.2 * A + 0.3 * A[-1] + 0.2 * A[-2] + 1.6 * y[-1] - 0.81 * y[-2]";  // poles 0.9 at ±27°
}  // namespace

TEST_CASE("MX.14 math face: a response setup opens on the z-plane; the chips switch (real dispatch) and the choice "
          "survives the panel's rebuild; a static setup has neither chips nor surface") {
  FaceRig r(kBiquad, 1.0f);
  (void)r.render();
  panel::test::MathPlotState s = plotOf(r);
  CHECK(s.zplane);
  REQUIRE(s.surface);
  CHECK(s.zkind == static_cast<uint8_t>(doc::MathZKind::Exact));
  CHECK(s.poles == 2);
  CHECK(s.zeros == 2);
  CHECK(s.poleAt.size() == 2);
  CHECK(s.az == doctest::Approx(-35.0f));
  CHECK(s.el == doctest::Approx(35.0f));
  CHECK_FALSE(s.curve);
  const uint64_t ev = s.evaluations;
  showView(r, 0);
  (void)r.render();
  s = plotOf(r);
  CHECK_FALSE(s.zplane);
  CHECK(s.curve);  // (the magnitude response)
  CHECK(s.evaluations == ev + 1);
  // The panel rebuilt (a new equation, as the box writes it): still the Response view.
  const doc::ops::EditResult edit = doc::ops::setMathEquation(*r.ctx.doc(), r.ctx.store().ids(), r.g, "0.5 * A + 0.5 * y[-1]");
  REQUIRE(edit.ok());
  REQUIRE(r.ctx.store().dispatch(edit->command).ok());
  (void)r.render();
  (void)r.render();
  s = plotOf(r);
  CHECK(s.mode == panel::test::MathPlotState::Mode::Response);
  CHECK_FALSE(s.zplane);
  CHECK(s.curve);
  showView(r, 1);
  (void)r.render();
  CHECK(plotOf(r).zplane);
  CHECK(plotOf(r).surface);
  // Static: no chips, no surface.
  FaceRig st("A * (1 - B)", 1.0f);
  (void)st.render();
  const panel::test::MathPlotState ss = plotOf(st);
  CHECK_FALSE(ss.zplane);
  CHECK_FALSE(ss.surface);
  CHECK(ss.chips[0].x1 == ss.chips[0].x0);  // (never laid out: not drawn)
}

TEST_CASE("MX.14 math face: a drag turns the z-plane (the cached grid re-projected, no H evaluated) up to the top-down "
          "plot; a double-click resets the camera — real dispatch") {
  FaceRig r(kBiquad, 1.0f);
  (void)r.render();
  panel::test::MathPlotState s = plotOf(r);
  const uint64_t ev = s.evaluations, pr = s.projections;
  turn(r, {40.0f, 30.0f});  // +20° azimuth, +15° elevation
  (void)r.render();
  s = plotOf(r);
  CHECK(s.az == doctest::Approx(-15.0f));
  CHECK(s.el == doctest::Approx(50.0f));
  CHECK(s.evaluations == ev);      // (a turn evaluates nothing …)
  CHECK(s.projections == pr + 1);  // (… one re-projection for the paint)
  (void)r.render();
  CHECK(plotOf(r).projections == pr + 1);  // (a repaint at rest: none)
  // Up past the top: elevation stops at 90°; azimuth to 0 — the classic plot: Re to the right, Im up.
  turn(r, {30.0f, 200.0f});
  (void)r.render();
  s = plotOf(r);
  CHECK(s.el == doctest::Approx(90.0f));
  CHECK(s.az == doctest::Approx(0.0f));
  REQUIRE(s.poleAt.size() == 2);
  REQUIRE(s.zeroAt.size() == 2);
  const Vec2 a = s.poleAt[0], b = s.poleAt[1];
  CHECK(std::fabs(a.x - b.x) < 0.01f);  // (conjugates: one x, mirrored about the real axis)
  CHECK(std::fabs(a.y - b.y) > 10.0f);
  CHECK(std::fabs((a.y + b.y) * 0.5f - (s.zeroAt[0].y + s.zeroAt[1].y) * 0.5f) < 0.01f);  // (one real axis)
  CHECK(a.x > s.zeroAt[0].x + 20.0f);  // (poles at Re 0.8 to the right of the zeros at Re −0.75)
  CHECK(s.evaluations == ev);
  // A double-click: the default camera.
  r.d->doubleClick(r.px(plotCentre(r)));
  r.d->step();
  (void)r.render();
  s = plotOf(r);
  CHECK(s.az == doctest::Approx(-35.0f));
  CHECK(s.el == doctest::Approx(35.0f));
}

TEST_CASE("MX.14 math face: small-signal at the operating point (MX.20), unstable, no rest (MX.20: Runaway, its pole "
          "drawn); the user's filter of X "
          "(bug 2026-12-08_17-25-29: plotted against X, exact)") {
  auto has = [](const panel::test::MathPlotState& s, std::string_view l) { return std::find(s.labels.begin(), s.labels.end(), l) != s.labels.end(); };
  {
    FaceRig r("tanh(A + 0.9 * y[-1])", 1.0f);
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.surface);
    CHECK(s.zkind == static_cast<uint8_t>(doc::MathZKind::SmallSignal));
    CHECK(has(s, "small-signal at A = 0, y = 0"));
  }
  {
    FaceRig r("A + 1.1 * y[-1]", 1.0f);
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.surface);
    CHECK(s.unstable);
    CHECK(s.poleAt.size() == 1);  // (1.1: inside the rim, drawn)
    CHECK(has(s, "unstable"));
  }
  {
    // y = y + 1 at rest: no fixed point. MX.20: the surface and the pole where the loop comes closest (z = 1), said so
    // (it was an empty plot).
    FaceRig r("softclip(A) + y[-1] + 1", 1.0f);
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.surface);
    CHECK(s.zkind == static_cast<uint8_t>(doc::MathZKind::Runaway));
    CHECK(has(s, "no stable rest: unstable at this level"));
    CHECK_FALSE(has(s, "unstable"));  // (once is enough)
    CHECK(s.unstable);
    CHECK(s.poleAt.size() == 1);
  }
  {
    FaceRig r("X - (A * X + X[-1] - A * y[-1])", 1.0f);
    typeValue(r, 0, "0.6");  // (A's row)
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.letter == static_cast<uint32_t>('X' - 'A'));
    CHECK(s.surface);
    CHECK(s.zkind == static_cast<uint8_t>(doc::MathZKind::Exact));
    CHECK(s.poles == 1);
    CHECK(s.zeros == 1);
    CHECK(s.zeroAt.empty());                     // (the zero at 2.5: past the rim …)
    CHECK(has(s, "1 zero beyond |z| 1.3"));      // (… counted)
    showView(r, 0);
    (void)r.render();
    CHECK(plotOf(r).curve);  // (the response too: linear in X)
  }
}

TEST_CASE("render: math-zplane-biquad / -topdown / -unstable / -smallsignal / -filter (MX.14: a resonant biquad's "
          "surface at the default camera and from the top, an unstable pole, a nonlinear loop's small-signal pole, the "
          "user's filter of X), 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    checkImage("math-zplane-biquad" + sfx, faceImage(kBiquad, s));
    checkImage("math-zplane-topdown" + sfx, faceImage(kBiquad, s, [](FaceRig& r) { turn(r, {70.0f, 200.0f}); }));
    {
      FaceRig r("A + 1.1 * y[-1]", s);  // (no stream: its Out runs away)
      checkImage("math-zplane-unstable" + sfx, r.render());
    }
    checkImage("math-zplane-smallsignal" + sfx, faceImage("tanh(A + 0.9 * y[-1])", s));
    checkImage("math-zplane-filter" + sfx, faceImage("X - (A * X + X[-1] - A * y[-1])", s, [](FaceRig& r) { typeValue(r, 0, "0.6"); }));
  }
}

// ---- MX.15: long delays ---------------------------------------------------------------------------------------------
namespace {
constexpr const char* kComb = "A + 0.5 * y[-100]";  // 100 poles on radius 0.5^(1/100), 100 peaks
}  // namespace

TEST_CASE("MX.15 math face: a comb of 100 samples — its poles come from the background job (\"computing poles ...\" until "
          "they land at a later paint), the mesh has 256 spokes; a newer equation supersedes a running job; the response "
          "is a curve at once (stable by its coefficients); past kMathMaxRoots no poles but a surface") {
  auto has = [](const panel::test::MathPlotState& s, std::string_view l) { return std::find(s.labels.begin(), s.labels.end(), l) != s.labels.end(); };
  {
    FaceRig r(kComb, 1.0f);
    (void)r.render();
    panel::test::MathPlotState s = plotOf(r);
    CHECK(s.zplane);
    REQUIRE(s.surface);
    CHECK(s.order == 100);
    CHECK(s.spokes == 256);
    CHECK(s.jobs == 1);
    if (s.computing) CHECK(has(s, "computing poles ..."));  // (the job may have landed already: a fast machine)
    REQUIRE(panel::test::mathPlotWaitRoots(r.element(doc::kMathPlotId)));
    (void)r.render();
    s = plotOf(r);
    CHECK_FALSE(s.computing);
    CHECK_FALSE(has(s, "computing poles ..."));
    CHECK(s.poles == 100);
    CHECK(s.zeros == 100);
    CHECK(s.poleAt.size() == 100);
    CHECK_FALSE(s.unstable);
    const uint64_t ev = s.evaluations;
    // The response: a curve without a job.
    showView(r, 0);
    (void)r.render();
    s = plotOf(r);
    CHECK(s.curve);
    CHECK(s.label.empty());
    CHECK(s.evaluations == ev + 1);
    CHECK(s.jobs == 1);
  }
  {
    // A comb past the inline order whose stability needs its poles: the response curve shows "checking stability ..."
    // until the job says unstable — then the curve goes.
    FaceRig r("A + 0.6 * y[-100] + 0.5 * y[-99]", 1.0f);
    showView(r, 0);
    (void)r.render();
    REQUIRE(panel::test::mathPlotWaitRoots(r.element(doc::kMathPlotId)));
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.jobs >= 1);
    CHECK_FALSE(s.computing);
    CHECK_FALSE(s.curve);
    CHECK(s.label == "unstable: the response does not decay");
  }
  {
    // A newer equation (the panel rebuilt: a new element) — its own job; the old plot's job was cancelled with it.
    FaceRig r(kComb, 1.0f);
    (void)r.render();
    const doc::ops::EditResult edit = doc::ops::setMathEquation(*r.ctx.doc(), r.ctx.store().ids(), r.g, "A + 0.5 * y[-200]");
    REQUIRE(edit.ok());
    REQUIRE(r.ctx.store().dispatch(edit->command).ok());
    (void)r.render();
    (void)r.render();
    REQUIRE(panel::test::mathPlotWaitRoots(r.element(doc::kMathPlotId)));
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.order == 200);
    CHECK(s.spokes == 512);
    CHECK(s.poles == 200);
  }
  {
    FaceRig r("A + 0.5 * y[-5000]", 1.0f);
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.surface);
    CHECK(s.spokes == 1024);
    CHECK(s.jobs == 0);
    CHECK(s.poles == 0);
    CHECK(has(s, "order 5000: too many poles to draw"));
  }
}

TEST_CASE("MX.15 math face: turning a 1024-spoke z-plane re-sorts 26k quads (reported, not asserted: wall clock)") {
  FaceRig r("A + 0.5 * y[-65536]", 1.0f);
  (void)r.render();
  REQUIRE(plotOf(r).spokes == 1024);
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 10; ++i) {
    turn(r, {4.0f, 0.0f});
    (void)r.render();
  }
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() / 10.0;
  MESSAGE("a turn step at 1024 spokes (re-project, sort, paint, render): " << ms << " ms");
  CHECK(plotOf(r).projections >= 10);
}

TEST_CASE("render: math-zplane-comb / math-plot-comb (MX.15: a 100-sample comb's 100 poles round the circle, its 100 "
          "response peaks), 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    checkImage("math-zplane-comb" + sfx, faceImage(kComb, s, [](FaceRig& r) {
                 REQUIRE(panel::test::mathPlotWaitRoots(r.element(doc::kMathPlotId)));
               }));
    checkImage("math-plot-comb" + sfx, faceImage(kComb, s, [](FaceRig& r) { showView(r, 0); }));
  }
}

// ---- BR.Y: the response's phase; cabled values move the plot at every poll ------------------------------------------
namespace {
constexpr const char* kUserAllpass = "A * X + X[-1] - A * y[-1]";                         // bug 2026-12-08_17-07-55
constexpr const char* kUserBiquad = "A * X + B * X[-1] + X[-2] - B * y[-1] - A * y[-2]";  // bug 2026-12-08_20-36-25

// The phase (degrees) a point of the plot's phase curve stands for, and the frequency of the response's point k of n.
double phaseValue(const FaceRig& r, const panel::test::MathPlotState& s, float y) {
  const doc::PanelElement& e = r.element(doc::kMathPlotId).desc();
  const double y0 = 4.0, y1 = e.h - 4.0;
  return s.phaseLo + (y1 - y) / (y1 - y0) * (s.phaseHi - s.phaseLo);
}
double responseHz(size_t k, size_t n) { return 20.0 * std::pow(kSr * 0.5 / 20.0, static_cast<double>(k) / static_cast<double>(n - 1)); }
// arg of (a + z^-1) / (1 + a z^-1) at `hz`, degrees (0 … −180: the first-order allpass).
double allpassPhase(double a, double hz) {
  const std::complex<double> z1 = std::polar(1.0, -2.0 * std::numbers::pi * hz / kSr);
  return std::arg((a + z1) / (1.0 + a * z1)) * 180.0 / std::numbers::pi;
}
bool hasLabel(const panel::test::MathPlotState& s, std::string_view text) {
  return std::find(s.labels.begin(), s.labels.end(), text) != s.labels.end();
}
}  // namespace

TEST_CASE("BR.Y math face (bug 2026-12-08_17-07-55): the allpass A * X + X[-1] - A * y[-1] in the Response view — the "
          "magnitude flat at 0 dB (correct: an allpass) and, new, its PHASE curve: 0 falling to -180 degrees, the "
          "analytic allpass; at A = 0.97 the turn sits just under Nyquist (why nothing was heard), at -0.97 at 232 Hz") {
  FaceRig r(kUserAllpass, 1.0f);
  typeValue(r, 0, "0.97");
  showView(r, 0);
  (void)r.render();
  panel::test::MathPlotState s = plotOf(r);
  CHECK(s.letter == static_cast<uint32_t>('X' - 'A'));  // (the signal the filter filters)
  REQUIRE(s.curve);
  for (const Vec2 p : s.points) CHECK(std::fabs(plotValue(r, s, p.y)) < 0.05);  // 0 dB everywhere
  REQUIRE(s.phase);
  CHECK_FALSE(s.phaseWrapped);
  CHECK(s.phaseHi == doctest::Approx(0.0));
  CHECK(s.phaseLo == doctest::Approx(-180.0));
  CHECK(hasLabel(s, "phase 0 ... -180 deg"));
  REQUIRE(s.phasePoints.size() == s.points.size());
  double worst = 0.0;
  for (size_t k = 0; k < s.phasePoints.size(); ++k)
    worst = std::max(worst, std::fabs(phaseValue(r, s, s.phasePoints[k].y) - allpassPhase(0.97, responseHz(k, s.phasePoints.size()))));
  CHECK(worst < 0.5);
  // A = 0.97: the quarter turn (-90 degrees) is at 23.77 kHz — at 1 kHz the phase has moved 0.1 degree, at 10 kHz 1.3.
  CHECK(allpassPhase(0.97, 1000.0) > -0.2);
  CHECK(allpassPhase(0.97, 10000.0) > -2.0);
  CHECK(phaseValue(r, s, s.phasePoints.back().y) == doctest::Approx(-180.0).epsilon(0.01));
  const size_t mid = s.phasePoints.size() * 3 / 4;  // (about 4 kHz)
  CHECK(phaseValue(r, s, s.phasePoints[mid].y) > -2.0);
  // A = -0.97: the same equation turns at 232 Hz (the phase passes -90 there).
  typeValue(r, 0, "-0.97");
  (void)r.render();
  s = plotOf(r);
  REQUIRE(s.phase);
  size_t at = 0;
  for (size_t k = 0; k < s.phasePoints.size(); ++k)
    if (std::fabs(responseHz(k, s.phasePoints.size()) - 232.0) < std::fabs(responseHz(at, s.phasePoints.size()) - 232.0)) at = k;
  CHECK(phaseValue(r, s, s.phasePoints[at].y) == doctest::Approx(allpassPhase(-0.97, responseHz(at, s.phasePoints.size()))).epsilon(0.01));
  CHECK(phaseValue(r, s, s.phasePoints[at].y) < -80.0);
  CHECK(phaseValue(r, s, s.phasePoints[at].y) > -100.0);
  for (const Vec2 p : s.points) CHECK(std::fabs(plotValue(r, s, p.y)) < 0.05);
  // The z-plane view draws no phase; a dense comb (its phase turns faster than the plot has points) neither.
  showView(r, 1);
  (void)r.render();
  CHECK_FALSE(plotOf(r).phase);
  FaceRig comb("A + 0.5 * y[-100]", 1.0f);
  showView(comb, 0);
  (void)comb.render();
  CHECK(plotOf(comb).curve);
  CHECK_FALSE(plotOf(comb).phase);
}

TEST_CASE("BR.Y math face (bug 2026-12-08_20-36-25): a biquad with its coefficients on cables — the z-plane and the "
          "response are computed again at EVERY poll that moved a value (60 a second here; it was held to 15), never "
          "while the values stand still; what an evaluation costs (reported)") {
  FaceRig r(kUserBiquad, 1.0f);
  r.cabled = true;
  auto moving = [](uint32_t l, double t) {
    if (l == 0) return 0.6 + 0.3 * std::sin(2.0 * std::numbers::pi * 0.7 * t);    // A: the poles' radius squared, 0.3 … 0.9
    if (l == 1) return -1.0 + 0.5 * std::sin(2.0 * std::numbers::pi * 0.45 * t);  // B
    return 0.5 * std::sin(2.0 * std::numbers::pi * 220.0 * t);                    // X
  };
  (void)r.render();
  for (const int view : {1, 0}) {
    CAPTURE(view);
    showView(r, view);
    r.signal = moving;
    r.stream(kUserBiquad, 0.05, 800);  // (the tap's newest values in)
    (void)r.face->pollVoices();
    (void)r.render();
    const uint64_t ev = plotOf(r).evaluations;
    int polls = 0;
    std::vector<double> evalUs, projUs;
    r.stream(kUserBiquad, 0.5, 800, [&] {  // 800 frames: a poll every 1/60 s
      (void)r.face->pollVoices();
      (void)r.render();
      ++polls;
      const panel::test::MathPlotState s = plotOf(r);
      evalUs.push_back(s.evalMicros);
      projUs.push_back(s.projectMicros);
    });
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(polls == 30);
    CHECK(s.evaluations == ev + static_cast<uint64_t>(polls));  // one per poll (at 15 a second: 8)
    if (view == 1) {
      CHECK(s.surface);
      CHECK(s.poles == 2);
    } else {
      CHECK(s.curve);
      CHECK(s.phase);
    }
    std::sort(evalUs.begin(), evalUs.end());
    std::sort(projUs.begin(), projUs.end());
    if (view == 1)
      MESSAGE("z-plane per poll: evaluation median " << evalUs[evalUs.size() / 2] << " us, worst " << evalUs.back()
                                                     << " us; projection + sort median " << projUs[projUs.size() / 2] << " us, worst "
                                                     << projUs.back() << " us");
    else
      MESSAGE("response per poll: evaluation median " << evalUs[evalUs.size() / 2] << " us, worst " << evalUs.back() << " us");
    // The values standing still: polls and paints, no evaluation.
    r.signal = [](uint32_t l, double) { return l == 0 ? 0.5 : l == 1 ? -0.8 : 0.25; };
    r.stream(kUserBiquad, 0.1, 800, [&] {
      (void)r.face->pollVoices();
      (void)r.render();
    });
    const uint64_t still = plotOf(r).evaluations;
    r.stream(kUserBiquad, 0.2, 800, [&] {
      (void)r.face->pollVoices();
      (void)r.render();
    });
    CHECK(plotOf(r).evaluations == still);
  }
}

TEST_CASE("BR.Y math face: the phase curve does not cross out its legend") {
  constexpr float kS = 4.0f;
  FaceRig r("0.1 * A + 0.9 * y[-1]", kS);
  showView(r, 0);
  const Image img = r.render();
  const panel::test::MathPlotState s = plotOf(r);
  REQUIRE(s.phase);
  // The legend stands right under the chips, its right end at theirs; the curve climbs through it to 0 at Nyquist.
  const Rect e = r.element(doc::kMathPlotId).rect();
  const float right = s.chips[1].x1, mid = s.chips[0].y0 + 13.0f;
  auto mint = [&](Vec2 at) {  // how much of the response's ink is at `at` (element units): green over red
    const Vec2 p = r.px({e.x0 + at.x, e.y0 + at.y});
    const uint8_t* q = &img.rgba[(static_cast<size_t>(p.y) * img.width + static_cast<size_t>(p.x)) * 4];
    return int{q[1]} - int{q[0]};
  };
  // Where the curve passes the line `y` last: on the legend's upper edge (above its letters), and well below the legend.
  auto crossing = [&](float y) -> std::optional<Vec2> {
    for (size_t k = s.phasePoints.size(); k-- > 1;) {
      const Vec2 a = s.phasePoints[k - 1], b = s.phasePoints[k];
      if ((a.y - y) * (b.y - y) <= 0.0f && a.y != b.y) return Vec2{a.x + (b.x - a.x) * (y - a.y) / (b.y - a.y), y};
    }
    return std::nullopt;
  };
  const std::optional<Vec2> under = crossing(mid - 2.8f), open = crossing(mid + 9.0f);
  REQUIRE(under.has_value());
  REQUIRE(open.has_value());
  REQUIRE(under->x < right);
  REQUIRE(under->x > right - 40.0f);  // (behind the legend, not left of it)
  const int full = mint(*open), behind = mint(*under);
  MESSAGE("the curve's ink: " << full << " in the open, " << behind << " behind the legend");
  CHECK(full > 60);
  CHECK(behind * 2 < full);
}

TEST_CASE("render: math-plot-allpass (BR.Y: the allpass in the Response view — the flat magnitude and the phase curve "
          "with its legend), 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    checkImage("math-plot-allpass" + sfx, faceImage(kUserAllpass, s, [](FaceRig& r) {
                 typeValue(r, 0, "-0.9");
                 showView(r, 0);
               }));
  }
}

// ---- MX.16: programs on the face — the editor bubble; the plot at display rate -----------------------------------------
namespace {
constexpr Vec2 kExpandMark{285.0f, 21.0f};  // the equation box's expand mark (the bars at its right end)
constexpr const char* kTypedProgram = "g = A * 2\ng + B[-1]";
}  // namespace

TEST_CASE("MX.16 program editor (real dispatch): the expand mark opens the bubble on the module's text; lines typed with "
          "Enter, Ctrl+Enter sets the program — one undo step; the box shows the last line; a click on the box opens the "
          "bubble again; a refused text keeps it open with the reason at its place; Esc cancels; a press outside commits") {
  MathUi u(false, false, kTwoOps);  // (the full face's box and its expand mark)
  REQUIRE(u.equation() == kTwoOps);
  u.d.click(u.at(kExpandMark));
  u.d.step();
  panel::MathProgramEditor* ed = panel::mathProgramEditorOf(u.view().canvas());
  REQUIRE(ed != nullptr);
  CHECK(ed->text() == kTwoOps);
  // Its own undo: typed characters are one step.
  u.d.press("Ctrl+A");
  u.d.type("g = A * 2");
  CHECK(ed->text() == "g = A * 2");
  u.d.press("Ctrl+Z");
  CHECK(ed->text() == kTwoOps);  // (the typed run and the selection it replaced: one step)
  CHECK_FALSE(ed->canUndo());
  u.d.press("Ctrl+Y");
  CHECK(ed->text() == "g = A * 2");
  u.d.press("Enter");  // a new line, not a commit
  REQUIRE(panel::mathProgramEditorOf(u.view().canvas()) == ed);
  u.d.type("g + B[-1]");
  CHECK(ed->text() == std::string(kTypedProgram));
  REQUIRE(u.d.enableGpu().ok());
  {  // the bubble under the box (golden math-program-editor-1x)
    u.d.advance(0.1);
    auto img = u.d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    const ui::IRect er = ed->rect();
    CHECK(er.w == static_cast<int32_t>(panel::MathProgramEditor::kWidth));
    CHECK(er.h == static_cast<int32_t>(panel::MathProgramEditor::kHeight));
    const int32_t x0 = std::max(0, er.x - 8), y0 = std::max(0, er.y - 48);
    const int32_t x1 = std::min<int32_t>(static_cast<int32_t>(img->width), er.right() + 8), y1 = std::min<int32_t>(static_cast<int32_t>(img->height), er.bottom() + 8);
    Image out;
    out.width = static_cast<uint32_t>(x1 - x0);
    out.height = static_cast<uint32_t>(y1 - y0);
    out.rgba.resize(size_t{out.width} * out.height * 4);
    for (uint32_t y = 0; y < out.height; ++y)
      for (uint32_t x = 0; x < out.width; ++x) {
        const uint8_t* px = img->pixel(static_cast<uint32_t>(x0) + x, static_cast<uint32_t>(y0) + y);
        std::copy(px, px + 4, out.pixel(x, y));
      }
    checkImage("math-program-editor-1x", out);
  }
  const size_t history = u.history();
  u.d.press("Ctrl+Enter");
  u.d.step();
  CHECK(panel::mathProgramEditorOf(u.view().canvas()) == nullptr);
  CHECK(u.equation() == "g = A * 2\ng + B[-1]");
  CHECK(u.history() == history + 1);  // one undo step
  // The box: the last line after an ellipsis; its lines.
  u.d.advance(0.1);
  {
    const uint32_t v = u.view().scene().sceneNode[u.view().patch().nodeOf(u.g)];
    auto* f = dynamic_cast<panel::GroupPanelFace*>(u.view().canvas().hostedFace(v));
    REQUIRE(f != nullptr);
    REQUIRE(u.d.render().ok());
    const panel::test::EquationState s = *panel::test::equationState(f->element(static_cast<size_t>(f->indexOf(2))));
    CHECK(s.lines == 2);
    CHECK(s.drawn == "\xE2\x80\xA6 g + B[-1]");
    CHECK_FALSE(s.typing);
  }
  // A click anywhere on a program's box: the bubble, with all of it.
  u.d.click(u.at({100.0f, 21.0f}));
  u.d.step();
  ed = panel::mathProgramEditorOf(u.view().canvas());
  REQUIRE(ed != nullptr);
  CHECK(ed->text() == "g = A * 2\ng + B[-1]");
  // Refused: the bubble stays, the reason at the offending place.
  u.d.press("Ctrl+A");
  u.d.type("g = A * 2");
  u.d.press("Enter");
  u.d.type("foo + g");
  u.d.press("Ctrl+Enter");
  u.d.step();
  REQUIRE(panel::mathProgramEditorOf(u.view().canvas()) == ed);
  CHECK(ed->error() == "'foo' is not defined: a line foo = ... above gives it a value");
  CHECK(ed->errorAt() == 10);
  REQUIRE(ed->marks().size() == 1);
  CHECK(ed->marks()[0].begin == 10);
  CHECK(u.equation() == "g = A * 2\ng + B[-1]");
  // Esc: gone, nothing changed.
  u.d.press("Escape");
  u.d.step();
  CHECK(panel::mathProgramEditorOf(u.view().canvas()) == nullptr);
  CHECK(u.equation() == "g = A * 2\ng + B[-1]");
  // Ctrl+Enter in the open one-line box goes on into the bubble with what was typed; a press outside commits.
  REQUIRE(u.ctx.store().undo());
  REQUIRE(u.equation() == kTwoOps);
  u.d.step();
  u.openBox();
  u.d.type("A + 1");
  u.d.press("Ctrl+Enter");
  u.d.step();
  ed = panel::mathProgramEditorOf(u.view().canvas());
  REQUIRE(ed != nullptr);
  CHECK(ed->text() == "A + 1");
  u.d.click({1500.0f, 850.0f});  // far from the bubble and the module
  u.d.step();
  CHECK(panel::mathProgramEditorOf(u.view().canvas()) == nullptr);
  CHECK(u.equation() == "A + 1");
}

TEST_CASE("MX.16 math face: a program's face — the box with the last line, the plot of a feed-forward program (its one "
          "expression), the circuit area with one module per line; render math-program-face, 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    FaceRig r(kTypedProgram, s);
    REQUIRE(r.index(doc::kMathPlotId) >= 0);  // feed-forward: one expression, plotted
    (void)r.render();
    const panel::test::MathPlotState ps = plotOf(r);
    CHECK(ps.mode == panel::test::MathPlotState::Mode::Static);  // (Out over A; B's delay holds a held letter)
    CHECK(ps.curve);
    CHECK(r.box().lines == 2);
    CHECK(r.box().drawn == "\xE2\x80\xA6 g + B[-1]");
    checkImage("math-program-face" + sfx, r.render());
  }
}

TEST_CASE("MX.16 math face: a cabled coefficient moves the z-plane at DISPLAY rate — the plot's own frame tick polls the "
          "tap and a paint follows every frame the value moved (not only on the readout grid); nothing while it stands "
          "still") {
  FaceRig r(kUserBiquad, 1.0f);
  r.cabled = true;
  r.signal = [](uint32_t l, double t) {
    if (l == 0) return 0.6 + 0.3 * std::sin(2.0 * std::numbers::pi * 0.7 * t);
    if (l == 1) return -1.0 + 0.5 * std::sin(2.0 * std::numbers::pi * 0.45 * t);
    return 0.5 * std::sin(2.0 * std::numbers::pi * 220.0 * t);
  };
  (void)r.render();
  r.stream(kUserBiquad, 0.05, 800);
  (void)r.face->pollVoices();
  (void)r.render();
  // From here NO readout poll (pollVoices is not called): only the face's frame tick (Face::update), as a host runs it
  // every frame while Face::nextWake is due.
  const uint64_t ev = plotOf(r).evaluations, fu = plotOf(r).frameUpdates;
  int frames = 0;
  r.stream(kUserBiquad, 0.25, 200, [&] {  // 200 frames of audio: a display frame every 1/240 s
    CHECK(r.face->nextWake() <= 0.0);
    if (r.face->update(Clock::now())) (void)r.render();
    ++frames;
  });
  CHECK(frames == 60);
  CHECK(plotOf(r).frameUpdates >= fu + 60);  // (the rig's host runs the tick too)
  CHECK(plotOf(r).evaluations == ev + 60);  // a new surface every frame
  // Standing still: the tick finds nothing; no paint, no evaluation.
  r.signal = [](uint32_t l, double) { return l == 0 ? 0.5 : l == 1 ? -0.8 : 0.25; };
  r.stream(kUserBiquad, 0.05, 200, [&] {
    if (r.face->update(Clock::now())) (void)r.render();
  });
  const uint64_t still = plotOf(r).evaluations, stillTicks = plotOf(r).frameUpdates;
  r.stream(kUserBiquad, 0.1, 200, [&] {
    if (r.face->update(Clock::now())) (void)r.render();
  });
  CHECK(plotOf(r).evaluations == still);
  CHECK(plotOf(r).frameUpdates == stillTicks);
}

TEST_CASE("AQ.9 math face in a panel host (the Device view's): a cabled value that moves repaints the displays that show it, "
          "not the whole panel at every poll") {
  FaceRig r(kUserBiquad, 1.0f);
  r.cabled = true;
  r.signal = [](uint32_t l, double t) {
    if (l == 0) return 0.6 + 0.3 * std::sin(2.0 * std::numbers::pi * 0.7 * t);
    if (l == 1) return -1.0 + 0.5 * std::sin(2.0 * std::numbers::pi * 0.45 * t);
    return 0.5 * std::sin(2.0 * std::numbers::pi * 220.0 * t);
  };
  (void)r.render();
  constexpr double kFrame = 1.0 / 60.0;
  r.stream(kUserBiquad, 0.3, 800, [&] { r.d->advance(kFrame); });  // (the host polls by itself)
  const IRect hr = r.host->rect();
  const int64_t all = int64_t(hr.w) * hr.h;
  int64_t worst = 0;
  int moved = 0;
  r.stream(kUserBiquad, 0.5, 800, [&] {
    r.d->tree().update(r.d->now() + kFrame);  // the poll and the tick of this frame; its damage waits for the paint
    if (r.d->tree().damage().needsFrame()) {
      ++moved;
      worst = std::max(worst, r.d->tree().damage().full() ? all : r.d->tree().damage().area());
    }
    r.d->advance(kFrame);
  });
  MESSAGE("a live Math panel: " << moved << " of 30 frames repaint, at most " << 100.0 * static_cast<double>(worst) / static_cast<double>(all)
                                << " % of it");
  CHECK(moved >= 25);  // (every frame: the plot follows at the display's rate)
  CHECK(worst < all * 9 / 10);
}

// BR22.F (ticket 2026-12-21_21-33-32: "all flat until I press play"): the stream ends when the engine sleeps, and its
// feed went on with zeros: a cabled coefficient became 0 and its poles went.
TEST_CASE("BR22.F math face: the z-plane keeps the function when the stream ends (the cabled coefficient holds its value) "
          "and follows a knob turned while stopped") {
  const char* text = "sin(tanh(X)) + y[-10] * B";
  FaceRig r(text, 1.0f);
  r.cabled = true;
  double b = 0.67;
  r.signal = [&](uint32_t l, double) { return l == 1 ? b : 0.0; };
  (void)r.render();
  auto settle = [&](double seconds) {  // nothing is written: the engine sleeps
    for (double t = 0.0; t < seconds; t += 0.05) {
      Clock::now() += 0.05;
      (void)r.feed->step(r.clock += 0.05);
      (void)r.face->pollVoices();
      if (r.face->update(Clock::now())) (void)r.render();
      (void)r.render();
    }
  };
  r.stream(text, 0.3, 480);
  (void)r.face->pollVoices();
  (void)r.render();
  const panel::test::MathPlotState playing = plotOf(r);
  REQUIRE(playing.surface);
  REQUIRE(playing.poles == 10);
  settle(4.0);
  CHECK(r.feed->settled());
  CHECK(plotOf(r).surface);
  CHECK(plotOf(r).poles == 10);
  CHECK(plotOf(r).evaluations == playing.evaluations);  // the same function: not even computed again
  // The knob on B while stopped: a few blocks of its new value, X and Out silent.
  b = 0.3;
  const uint64_t ev = plotOf(r).evaluations;
  r.stream(text, 0.1, 480);
  settle(0.3);
  CHECK(plotOf(r).evaluations > ev);
  CHECK(plotOf(r).poles == 10);
  b = 0.0;  // (the check itself: without B there is no pole to see)
  r.stream(text, 0.1, 480);
  settle(4.0);
  CHECK(plotOf(r).poles != 10);
}

// ---- MX.17: the plot of a program with a feedback line ---------------------------------------------------------------
namespace {
constexpr const char* kBandpassProgramText =
    "W = 6.283185307179586 * A / sr\n"
    "alpha = sin(W) / (2 * Q)\n"
    "b1 = -2 * cos(W) / (1 + alpha)\n"
    "a2 = (1 - alpha) / (1 + alpha)\n"
    "ap = a2 * X + b1 * X[-1] + X[-2] - b1 * ap[-1] - a2 * ap[-2]\n"
    "X - ap";
}  // namespace

TEST_CASE("MX.17 math face: the band-pass PROGRAM (a line that feeds back on itself) has its plot — the z-plane with its "
          "two poles and the zeros at 1 and -1, the Response peaking +6 dB at the typed cutoff; a new cutoff typed moves "
          "it; render math-program-bandpass (z-plane) and math-program-bandpass-response, 1x and 2x") {
  for (const float sc : {1.0f, 2.0f}) {
    const std::string sfx = sc == 1.0f ? "-1x" : "-2x";
    FaceRig r(kBandpassProgramText, sc);
    REQUIRE(r.index(doc::kMathPlotId) >= 0);
    typeValue(r, 0, "1000");  // A: the cutoff
    typeValue(r, 1, "2");     // Q
    (void)r.render();
    panel::test::MathPlotState s = plotOf(r);
    CHECK(s.mode == panel::test::MathPlotState::Mode::Response);
    CHECK(s.letter == static_cast<uint32_t>('X' - 'A'));
    CHECK(s.zplane);
    REQUIRE(s.surface);
    CHECK(s.zkind == static_cast<uint8_t>(doc::MathZKind::Exact));
    CHECK(s.poles == 2);
    CHECK(s.zeros == 2);
    CHECK_FALSE(s.unstable);
    CHECK(s.order == 2);
    checkImage("math-program-bandpass" + sfx, r.render());
    showView(r, 0);
    (void)r.render();
    s = plotOf(r);
    REQUIRE(s.curve);
    // The peak: +6.02 dB (X − allpass is twice the unity band-pass) at the response point nearest 1 kHz.
    size_t top = 0;
    for (size_t k = 0; k < s.points.size(); ++k)
      if (s.points[k].y < s.points[top].y) top = k;
    CHECK(responseHz(top, s.points.size()) == doctest::Approx(1000.0).epsilon(0.05));
    CHECK(plotValue(r, s, s.points[top].y) == doctest::Approx(6.02).epsilon(0.02));
    checkImage("math-program-bandpass-response" + sfx, r.render());
    // The cutoff typed again: the coefficient lines are numbers at the held values — the peak follows.
    typeValue(r, 0, "4000");
    (void)r.render();
    s = plotOf(r);
    top = 0;
    for (size_t k = 0; k < s.points.size(); ++k)
      if (s.points[k].y < s.points[top].y) top = k;
    CHECK(responseHz(top, s.points.size()) == doctest::Approx(4000.0).epsilon(0.05));
  }
}

// ---- MX.17b: what the band-pass program's plot costs per update --------------------------------------------------------
TEST_CASE("MX.17b math face: the band-pass PROGRAM with its cutoff on a cable — the z-plane is computed again at every "
          "poll the cutoff moved; what an update costs beside the one-line biquad's (reported)") {
  auto perUpdate = [](const char* text, const std::function<double(uint32_t, double)>& signal, double& evalUs, double& projUs) {
    FaceRig r(text, 1.0f);
    r.cabled = true;
    r.signal = signal;
    (void)r.render();
    r.stream(text, 0.05, 800);
    (void)r.face->pollVoices();
    (void)r.render();
    const uint64_t ev = plotOf(r).evaluations;
    std::vector<double> e, p;
    int polls = 0;
    r.stream(text, 0.5, 800, [&] {
      (void)r.face->pollVoices();
      (void)r.render();
      ++polls;
      e.push_back(plotOf(r).evalMicros);
      p.push_back(plotOf(r).projectMicros);
    });
    CHECK(plotOf(r).surface);
    CHECK(plotOf(r).poles == 2);
    CHECK(plotOf(r).evaluations >= ev + static_cast<uint64_t>(polls));
    std::sort(e.begin(), e.end());
    std::sort(p.begin(), p.end());
    evalUs = e[e.size() / 2];
    projUs = p[p.size() / 2];
  };
  double pe = 0.0, pp = 0.0, be = 0.0, bp = 0.0;
  perUpdate(kBandpassProgramText, [](uint32_t l, double t) {
    if (l == 0) return 1500.0 + 1000.0 * std::sin(2.0 * std::numbers::pi * 0.7 * t);  // A: the cutoff, moving
    if (l == static_cast<uint32_t>('Q' - 'A')) return 2.0;
    return 0.5 * std::sin(2.0 * std::numbers::pi * 220.0 * t);
  }, pe, pp);
  perUpdate(kUserBiquad, [](uint32_t l, double t) {
    if (l == 0) return 0.6 + 0.3 * std::sin(2.0 * std::numbers::pi * 0.7 * t);
    if (l == 1) return -1.0 + 0.5 * std::sin(2.0 * std::numbers::pi * 0.45 * t);
    return 0.5 * std::sin(2.0 * std::numbers::pi * 220.0 * t);
  }, be, bp);
  MESSAGE("z-plane update, median: band-pass program " << pe << " us evaluate + " << pp << " us project; one-line biquad " << be
                                                       << " us + " << bp << " us");
}

// ---- MX.20 (bug 2026-12-09_09-27-16): a circuit non-linear in its feedback, at its operating point --------------------
namespace {
constexpr const char* kSquareLoop = "A + y[-1] * B * y[-1]";  // the user's: y = A + B y[-1]²
// The stable rest of y = a + b y² and its pole 2 b y*.
double squareRest(double a, double b) { return (1.0 - std::sqrt(1.0 - 4.0 * b * a)) / (2.0 * b); }
// A: a 220 Hz sine of `amp` (its level: the RMS amp / sqrt 2); B: `b` — both on cables.
void squareSignals(FaceRig& r, double amp, double b) {
  r.signal = [amp, b](uint32_t l, double t) { return l == 0 ? amp * std::sin(2.0 * std::numbers::pi * 220.0 * t) : b; };
}
// Streams `seconds` with a poll and a paint per 800 frames (60 a second).
void flow(FaceRig& r, double seconds) {
  r.stream(kSquareLoop, seconds, 800, [&] {
    (void)r.face->pollVoices();
    (void)r.render();
  });
}
}  // namespace

TEST_CASE("MX.20 math face (bug 2026-12-09_09-27-16): A + y[-1] * B * y[-1] with A and B on cables — the z-plane is "
          "linearised at A's live level (its RMS) and the rest there; moving B moves the drawn pole (2 B y*); a steady "
          "level re-evaluates nothing, a new level re-linearises; past the rest's existence 'no stable rest'; the "
          "Response view the same H; typed values when nothing is live; what an update costs (reported)") {
  FaceRig r(kSquareLoop, 1.0f);
  auto has = [](const panel::test::MathPlotState& s, std::string_view l) {
    return std::any_of(s.labels.begin(), s.labels.end(), [&](const std::string& x) { return x.starts_with(l); });
  };
  {
    // Nothing live (not cabled): the typed values — A 0.2, B 0.59.
    typeValue(r, 0, "0.2");
    typeValue(r, 1, "0.59");
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    REQUIRE(s.zkind == static_cast<uint8_t>(doc::MathZKind::SmallSignal));
    CHECK_FALSE(s.levelLive);
    CHECK(s.level == doctest::Approx(0.2));
    REQUIRE(s.poleZ.size() == 1);
    CHECK(s.poleZ[0].real() == doctest::Approx(2.0 * 0.59 * squareRest(0.2, 0.59)).epsilon(1e-6));
    CHECK(has(s, "small-signal at A = 0.2, y = 0.23"));
  }
  r.cabled = true;
  squareSignals(r, 0.3, 0.3);
  (void)r.render();
  flow(r, 0.1);
  const double level = 0.3 / std::sqrt(2.0);
  std::vector<float> drawn;
  for (const double b : {0.3, 0.59, 0.8}) {
    CAPTURE(b);
    squareSignals(r, 0.3, b);
    flow(r, 0.1);
    const panel::test::MathPlotState s = plotOf(r);
    REQUIRE(s.zkind == static_cast<uint8_t>(doc::MathZKind::SmallSignal));
    CHECK(s.levelLive);
    CHECK(s.level == doctest::Approx(level).epsilon(0.03));  // (the RMS over 2048 frames: within the 3 % it re-arms at)
    REQUIRE(s.poleZ.size() == 1);
    CHECK(s.poleZ[0].real() == doctest::Approx(2.0 * b * squareRest(s.level, b)).epsilon(1e-6));  // the analytic Jacobian
    CHECK(has(s, "small-signal at A level 0.21 (live), y = "));
    REQUIRE(s.poleAt.size() == 1);
    drawn.push_back(s.poleAt[0].x);
  }
  CHECK(drawn[0] != drawn[1]);  // the drawn pole moves with B
  CHECK(drawn[1] != drawn[2]);
  {
    // A steady level: polls and paints, no evaluation (the RMS wobbles well under 3 %).
    const uint64_t still = plotOf(r).evaluations;
    flow(r, 0.3);
    CHECK(plotOf(r).evaluations == still);
    // A new level (A at half the amplitude): linearised again, the pole moves.
    const std::complex<double> was = plotOf(r).poleZ.at(0);
    squareSignals(r, 0.15, 0.8);
    std::vector<double> us;
    r.stream(kSquareLoop, 0.2, 800, [&] {
      (void)r.face->pollVoices();
      const uint64_t before = plotOf(r).evaluations;
      (void)r.render();
      if (plotOf(r).evaluations != before) us.push_back(plotOf(r).evalMicros);
    });
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.evaluations > still);
    CHECK(s.level == doctest::Approx(0.15 / std::sqrt(2.0)).epsilon(0.03));
    CHECK(s.poleZ.at(0).real() < was.real() - 0.05);
    REQUIRE_FALSE(us.empty());
    std::sort(us.begin(), us.end());
    MESSAGE("re-linearised z-plane per level step: " << us.size() << " evaluations in 0.2 s, median " << us[us.size() / 2]
                                                      << " us, worst " << us.back() << " us");
  }
  {
    // The Response view: the same linearisation (one pole at 2 B y*: |H(1)| = 1 / (1 − p) at 20 Hz), named the same.
    showView(r, 0);
    flow(r, 0.05);
    const panel::test::MathPlotState s = plotOf(r);
    REQUIRE(s.curve);
    const double p = 2.0 * 0.8 * squareRest(s.level, 0.8);
    CHECK(plotValue(r, s, s.points.front().y) == doctest::Approx(-20.0 * std::log10(1.0 - p)).epsilon(0.02));
    CHECK(has(s, "small-signal at A level"));
    showView(r, 1);
  }
  {
    // A level past the rest's existence (4 B A > 1): "no stable rest", the pole where the loop comes closest — z = 1.
    squareSignals(r, 0.9, 0.8);
    flow(r, 0.1);
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.zkind == static_cast<uint8_t>(doc::MathZKind::Runaway));
    CHECK(s.surface);
    CHECK(has(s, "no stable rest: unstable at this level"));
    REQUIRE(s.poleZ.size() == 1);
    CHECK(s.poleZ[0].real() == doctest::Approx(1.0).epsilon(1e-4));
  }
}

TEST_CASE("MX.20 math face: the live level follows at display rate — the plot's own frame tick re-linearises when A's "
          "level moves by more than 3 %, nothing while it holds; a LINEAR circuit never reads the level") {
  {
    FaceRig r(kSquareLoop, 1.0f);
    r.cabled = true;
    squareSignals(r, 0.3, 0.59);
    (void)r.render();
    r.stream(kSquareLoop, 0.05, 800);
    (void)r.face->pollVoices();
    (void)r.render();
    // A swelling note (0.1 → 0.35 over 0.25 s): frame ticks only (no readout poll).
    const double t0 = static_cast<double>(r.at) / kSr;
    r.signal = [t0](uint32_t l, double t) {
      const double amp = 0.1 + 0.25 * std::clamp((t - t0) / 0.25, 0.0, 1.0);
      return l == 0 ? amp * std::sin(2.0 * std::numbers::pi * 220.0 * t) : 0.59;
    };
    const uint64_t ev = plotOf(r).evaluations, fu = plotOf(r).frameUpdates;
    int frames = 0;
    r.stream(kSquareLoop, 0.25, 200, [&] {
      if (r.face->update(Clock::now())) (void)r.render();
      ++frames;
    });
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.frameUpdates > fu);
    CHECK(s.evaluations > ev + 5);
    CHECK(s.evaluations < ev + static_cast<uint64_t>(frames));  // (a 3 % step re-arms it: not one per frame)
    // Held: nothing.
    r.signal = [](uint32_t l, double t) { return l == 0 ? 0.35 * std::sin(2.0 * std::numbers::pi * 220.0 * t) : 0.59; };
    r.stream(kSquareLoop, 0.1, 200, [&] {
      if (r.face->update(Clock::now())) (void)r.render();
    });
    const uint64_t still = plotOf(r).evaluations;
    r.stream(kSquareLoop, 0.2, 200, [&] {
      if (r.face->update(Clock::now())) (void)r.render();
    });
    CHECK(plotOf(r).evaluations == still);
  }
  {
    // Linear in A (a one-pole of A): A's level moving re-evaluates nothing (Exact: the level is never read).
    constexpr const char* kOnePole = "0.1 * A + 0.9 * y[-1]";
    FaceRig r(kOnePole, 1.0f);
    r.cabled = true;
    r.signal = [](uint32_t, double t) { return (0.1 + t) * std::sin(2.0 * std::numbers::pi * 220.0 * t); };
    (void)r.render();
    r.stream(kOnePole, 0.05, 800);
    (void)r.face->pollVoices();
    (void)r.render();
    const uint64_t ev = plotOf(r).evaluations;
    r.stream(kOnePole, 0.3, 800, [&] {
      (void)r.face->pollVoices();
      (void)r.render();
      CHECK_FALSE(r.face->update(Clock::now()));
    });
    CHECK(plotOf(r).evaluations == ev);
    CHECK(plotOf(r).zkind == static_cast<uint8_t>(doc::MathZKind::Exact));
  }
}

TEST_CASE("render: math-zplane-square-loop / math-plot-square-loop (MX.20: the user's A + y[-1] * B * y[-1] with A a "
          "220 Hz sine of 0.3 and B 0.59 on cables — the pole at 2 B y* labelled with the live operating point; the "
          "Response view's local curve), 1x and 2x") {
  for (const float sc : {1.0f, 2.0f}) {
    const std::string sfx = sc == 1.0f ? "-1x" : "-2x";
    for (const int view : {1, 0}) {
      FaceRig r(kSquareLoop, sc);
      r.cabled = true;
      squareSignals(r, 0.3, 0.59);
      (void)r.render();
      if (view == 0) showView(r, 0);
      r.stream(kSquareLoop, 0.5);
      CHECK(r.face->pollVoices());
      checkImage((view == 1 ? "math-zplane-square-loop" : "math-plot-square-loop") + sfx, r.render());
    }
  }
}

// ---- MX.22: the Impulse view ------------------------------------------------------------------------------------------
namespace {
constexpr int kChipImpulse = 2;  // (chips by view: 0 Response, 1 z-plane, 2 Impulse; laid out Response, Impulse, z-plane)
constexpr const char* kTicket = "tanh(A) + y[-1] * B";  // ticket 2026-12-09_17-18-09
}  // namespace

TEST_CASE("MX.22 math face: the Impulse chip (real dispatch) shows h[n] — a one-pole A + y[-1] * B is B^n, drawn as "
          "stems at their values; computed once, not per paint; the chips laid out Response, Impulse, z-plane; an "
          "unstable circuit says so") {
  FaceRig r("A + y[-1] * B", 1.0f);
  typeValue(r, 1, "0.7");
  showView(r, kChipImpulse);
  (void)r.render();
  panel::test::MathPlotState s = plotOf(r);
  CHECK(s.chips[0].x1 < s.chips[2].x0);  // Response | Impulse | z-plane
  CHECK(s.chips[2].x1 < s.chips[1].x0);
  REQUIRE(s.impulse);
  CHECK_FALSE(s.zplane);
  CHECK(s.ikind == static_cast<uint8_t>(doc::MathImpulseKind::Exact));
  CHECK(s.steps == 0);
  CHECK(s.decayed);
  REQUIRE(s.curve);
  REQUIRE(s.stems);
  REQUIRE(s.h.size() == 24);  // (0.7^19 ≥ −60 dB, 0.7^20 not: 20 samples and 4 more)
  REQUIRE(s.points.size() == s.h.size());
  for (size_t n = 0; n < s.h.size(); ++n) {
    CHECK(s.h[n] == doctest::Approx(std::pow(0.7, static_cast<double>(n))).epsilon(1e-12));
    CHECK(plotValue(r, s, s.points[n].y) == doctest::Approx(s.h[n]).epsilon(0.01).scale(1.0));
    if (n > 0) CHECK(s.points[n].x > s.points[n - 1].x);
  }
  CHECK(std::find(s.labels.begin(), s.labels.end(), "24 smp = 0.5 ms") != s.labels.end());
  const uint64_t ev = s.evaluations;
  (void)r.render();
  (void)r.render();
  CHECK(plotOf(r).evaluations == ev);
  // A new coefficient: a new response (the length follows: 0.95^n takes 148 samples — a curve, not stems).
  typeValue(r, 1, "0.95");
  (void)r.render();
  s = plotOf(r);
  CHECK(s.evaluations == ev + 1);
  CHECK(s.h.size() == 148);
  CHECK_FALSE(s.stems);
  CHECK(s.curve);
  // Unstable: no curve, the reason.
  typeValue(r, 1, "1.1");
  (void)r.render();
  s = plotOf(r);
  CHECK(s.ikind == static_cast<uint8_t>(doc::MathImpulseKind::Unstable));
  CHECK_FALSE(s.curve);
  CHECK(s.label == "unstable: the response does not decay");
}

TEST_CASE("MX.22 math face (ticket 2026-12-09_17-18-09): tanh(A) + y[-1] * B with A and B on cables — the Impulse view "
          "RUNS the circuit at A's live level (tanh'(level) · B^n), labelled with the point; nothing re-run while the "
          "level holds, run again when it moves by more than 3 %") {
  FaceRig r(kTicket, 1.0f);
  r.cabled = true;
  squareSignals(r, 0.3, 0.93);  // (A: a 220 Hz sine of 0.3, B: 0.93)
  (void)r.render();
  showView(r, kChipImpulse);
  // (a simulated response is re-run for a moved cabled value at most 15 times a second: past that before the check)
  r.stream(kTicket, 0.2, 800, [&] {
    (void)r.face->pollVoices();
    (void)r.render();
  });
  panel::test::MathPlotState s = plotOf(r);
  REQUIRE(s.impulse);
  REQUIRE(s.ikind == static_cast<uint8_t>(doc::MathImpulseKind::Local));
  CHECK(s.levelLive);
  CHECK(s.steps > 0);
  REQUIRE(s.curve);
  CHECK(s.level == doctest::Approx(0.3 / std::sqrt(2.0)).epsilon(0.03));
  const double slope = 1.0 - std::tanh(s.level) * std::tanh(s.level);
  REQUIRE(s.h.size() > 90);
  for (size_t n = 0; n < s.h.size(); ++n) CHECK(std::fabs(s.h[n] - slope * std::pow(0.93, static_cast<double>(n))) < 1e-6);
  char want[96];
  std::snprintf(want, sizeof want, "small impulse at A level %.2g (live), y = %.2g", s.level, s.restY);
  CHECK(std::find(s.labels.begin(), s.labels.end(), want) != s.labels.end());
  // The level holds: polls and frame ticks run nothing.
  const uint64_t ev = s.evaluations;
  r.stream(kTicket, 0.3, 800, [&] {
    (void)r.face->pollVoices();
    (void)r.render();
    (void)r.face->update(Clock::now());
  });
  CHECK(plotOf(r).evaluations == ev);
  // A louder A (0.3 → 0.6): run again at the new level.
  squareSignals(r, 0.6, 0.93);
  r.stream(kTicket, 0.3, 800, [&] {
    (void)r.face->pollVoices();
    (void)r.render();
  });
  s = plotOf(r);
  CHECK(s.evaluations > ev);
  CHECK(s.level == doctest::Approx(0.6 / std::sqrt(2.0)).epsilon(0.03));
  CHECK(s.h.front() == doctest::Approx(1.0 - std::tanh(s.level) * std::tanh(s.level)).epsilon(1e-6));
}

TEST_CASE("BR.AA math face (ticket 2026-12-10_16-44-20): X + y[-1] * B with X live audio and B on a cable — the Impulse view "
          "plots X (the signal): the exact one-pole B^n, the same at every poll (it flipped sign with X's sample)") {
  constexpr const char* kEq = "X + y[-1] * B";
  FaceRig r(kEq, 1.0f);
  r.cabled = true;
  r.signal = [](uint32_t l, double t) { return l == 1 ? 0.47 : 0.3 * std::sin(2.0 * std::numbers::pi * 220.0 * t); };
  (void)r.render();
  showView(r, kChipImpulse);
  r.stream(kEq, 0.2, 800, [&] {
    (void)r.face->pollVoices();
    (void)r.render();
  });
  const panel::test::MathPlotState s0 = plotOf(r);
  REQUIRE(s0.impulse);
  REQUIRE(s0.ikind == static_cast<uint8_t>(doc::MathImpulseKind::Exact));
  REQUIRE(s0.h.size() >= 16);
  for (size_t n = 0; n < s0.h.size(); ++n) CHECK(s0.h[n] == doctest::Approx(std::pow(0.47, static_cast<double>(n))).epsilon(1e-6));
  // 30 more polls, X swinging through both signs: the same h every time.
  int polls = 0;
  r.stream(kEq, 0.5, 800, [&] {
    (void)r.face->pollVoices();
    (void)r.render();
    const panel::test::MathPlotState s = plotOf(r);
    CHECK(s.h == s0.h);
    ++polls;
  });
  CHECK(polls >= 25);
}

TEST_CASE("render: math-plot-impulse / -impulse-long / -impulse-local (MX.22: the biquad's ringing as stems' curve, a "
          "comb's 100-sample echoes, the ticket's tanh(A) + y[-1] * B run at A's live level, labelled), 1x and 2x") {
  for (const float sc : {1.0f, 2.0f}) {
    const std::string sfx = sc == 1.0f ? "-1x" : "-2x";
    checkImage("math-plot-impulse" + sfx, faceImage(kBiquad, sc, [](FaceRig& r) { showView(r, kChipImpulse); }));
    checkImage("math-plot-impulse-long" + sfx, faceImage("A + 0.5 * y[-100]", sc, [](FaceRig& r) { showView(r, kChipImpulse); }));
    FaceRig r(kTicket, sc);
    r.cabled = true;
    squareSignals(r, 0.3, 0.93);
    (void)r.render();
    showView(r, kChipImpulse);
    r.stream(kTicket, 0.5, 800, [&] {  // (painted as the app paints it: the simulated response follows the live values)
      (void)r.face->pollVoices();
      (void)r.render();
    });
    CHECK(r.face->pollVoices());
    CHECK(plotOf(r).levelLive);
    checkImage("math-plot-impulse-local" + sfx, r.render());
  }
}

// AQ.7: (freed memory is poisoned while the press runs: a read of an element that went faults)
TEST_CASE("math face (AQ.7): pressing another control while a shorter equation is typed commits it; the press finds the "
          "new panel's controls") {
  MathUi u(false, false, kTwoOps);
  const doc::TrackId track = doc::findDevice(*u.ctx.doc(), u.g).track->id;
  const doc::ops::EditResult in = doc::ops::insertOnPath(*u.ctx.doc(), u.ctx.store().ids(), u.g, 0);
  REQUIRE_MESSAGE(in.ok(), (in.ok() ? std::string() : in.error().message));
  REQUIRE(u.ctx.store().dispatch(in->command).ok());
  u.ctx.setSelectedTrack(track);
  u.ctx.setDetailVisible(true);
  u.ctx.setDetailMode(DetailMode::Device);
  u.d.tree().layoutNow();
  u.d.step();
  DeviceChainView* chain = findDeviceChain(*u.shell);
  REQUIRE(chain != nullptr);
  Widget* frame = chain->frameOf(u.g);
  REQUIRE(frame != nullptr);
  auto* host = dynamic_cast<panel::PanelHost*>(frame->find("panel[" + std::to_string(u.g.value) + "]"));
  REQUIRE(host != nullptr);
  auto& face = static_cast<panel::GroupPanelFace&>(host->face());
  const auto centre = [&](size_t i) {
    const doc::PanelElement& x = face.element(i).desc();
    return host->transform().map({x.x + x.w * 0.5f, x.y + x.h * 0.5f});
  };
  const size_t n = face.elementCount();
  REQUIRE(n > 8);
  // B's value box: the last control that edits a value.
  size_t box = n;
  for (size_t i = 0; i < n; ++i)
    if (const doc::Binding* b = face.element(i).binding(); b != nullptr && b->name == doc::kValueParam) box = i;
  REQUIRE(box < n);
  const Vec2 at = centre(box);
  u.d.click(centre(static_cast<size_t>(face.indexOf(2))));  // the equation
  u.d.step();
  u.d.press("Ctrl+A");
  u.d.type("A * 2");
  CHECK(u.equation() == kTwoOps);
  const size_t h = u.history();
  {
    alloc_trap::PoisonFrees poison;
    u.d.click(at);
  }
  CHECK(u.equation() == "A * 2");
  CHECK(u.history() == h + 1);
  u.d.step();
  CHECK(static_cast<panel::GroupPanelFace&>(host->face()).elementCount() <= box);
}

// ---- MX.24: spawned / simple Math modules; the canvas while typing; the plot's fixed view -------------------------------
namespace {
// The Math groups on the tracks (not inside another group) but `except` (the module the node menu just placed).
std::vector<doc::DeviceId> otherMath(const doc::Project& p, doc::DeviceId except) {
  std::vector<doc::DeviceId> out;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    for (const doc::DevicePtr& d : t.devices)
      if (d->id != except && !d->group.valid() && doc::isGroupDevice(*d) && doc::mathInfo(p, d->id)) out.push_back(d->id);
  });
  return out;
}
panel::GroupPanelFace* faceOn(MathUi& u, doc::DeviceId g) {
  const uint32_t n = u.view().patch().nodeOf(g);
  REQUIRE(n != kNone);
  const uint32_t v = u.view().scene().sceneNode[n];
  return dynamic_cast<panel::GroupPanelFace*>(u.view().canvas().hostedFace(v));
}
// The round face's label strip / circle centre / chevron (panel units: the equation element covers strip and circle).
constexpr Vec2 kLabel{(doc::kMathOpDiameter + 2.0f * doc::kMathOpMargin) * 0.5f, doc::kMathOpLabelH * 0.5f};
constexpr Vec2 kCircle{kLabel.x, doc::kMathOpLabelH + doc::kMathOpDiameter * 0.5f};
constexpr Vec2 kChevron{kLabel.x, doc::kMathOpLabelH + doc::kMathOpDiameter - 5.5f};
constexpr Vec2 kCollapse{8.0f + 6.5f, 8.0f + 13.0f};  // the full face's box, its left end
bool opened(const doc::Project& p, doc::DeviceId g) {
  const doc::DeviceValue* v = doc::findDevice(p, g).device->setting(doc::kMathOpenSetting);
  return v != nullptr && v->value != 0.0;
}
}  // namespace

TEST_CASE("MX.24 insert Math (real dispatch: Tab, the node menu, Return): the identity `A` on the full face, its box "
          "typing with the text selected — `a + b` typed replaces it, Enter sets A + B") {
  MathUi u(false, false, kTwoOps);
  const Node& n = u.node();
  const Vec2 spot = u.view().canvas().toDevice({n.x + n.w + 160.0f, n.y + 60.0f});
  u.d.move(spot);
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  circuit::NodeMenu* m = nullptr;
  for (size_t i = u.shell->overlay().childCount(); i-- > 0 && m == nullptr;) m = dynamic_cast<circuit::NodeMenu*>(&u.shell->overlay().child(i));
  REQUIRE(m != nullptr);
  int32_t row = -1;
  for (int32_t i = 0; i < static_cast<int32_t>(m->rows().size()) && row < 0; ++i) {
    const circuit::NodeMenu::Row& r = m->rows()[static_cast<size_t>(i)];
    if (r.kind == circuit::NodeMenu::Row::Kind::Entry && m->catalog().entries[r.entry].name == "Math") row = i;
  }
  REQUIRE(row >= 0);
  m->setHighlighted(row);
  const size_t h = u.history();
  REQUIRE(u.d.press("Return") == KeyResult::Widget);
  u.d.step();
  CHECK(u.history() == h + 1);
  const std::vector<doc::DeviceId> made = otherMath(*u.ctx.doc(), u.g);
  REQUIRE(made.size() == 1);
  const doc::DeviceId g = made[0];
  CHECK(equationOf(*u.ctx.doc(), g) == "X");  // (BR17.F: the default letter)
  const uint32_t node = u.view().patch().nodeOf(g);
  REQUIRE(node != kNone);
  CHECK_FALSE(u.view().patch().nodes[node].mathOp);  // the full face, never the round `×`
  panel::GroupPanelFace* f = faceOn(u, g);
  REQUIRE(f != nullptr);
  {
    const panel::test::EquationState s = *panel::test::equationState(f->element(static_cast<size_t>(f->indexOf(2))));
    REQUIRE(s.typing);
    CHECK(s.text == "X");
    CHECK(std::min(s.caret, s.anchor) == 0);
    CHECK(std::max(s.caret, s.anchor) == 1);  // all of it selected
  }
  u.d.type("a + b");
  u.d.press("Return");
  u.d.step();
  CHECK(equationOf(*u.ctx.doc(), g) == "a + b");  // (BR21.C: as typed)
  CHECK(u.history() == h + 2);
}

// BR20.D (bug 2026-12-20_13-22-02): the ticket's steps in the FLOATING Circuit window — Math placed with Tab (its box opens
// typing), a click elsewhere on its face and on the canvas, the window moved by its title, then a click on the box.
TEST_CASE("BR20.D (bug 2026-12-20_13-22-02, real dispatch): a Math module placed at zoom 16 in the floating Circuit "
          "window (and in place) — its equation box types after clicks elsewhere and a window move: click, type, Enter") {
  // The ticket's canvas was at zoom 16: a block placed there is scaled to 1/16 (its usual size on screen) — it was a
  // miniature (CircuitCanvas::kFaceMiniatureScale) with no controls. In place the same.
  for (const auto& [floating, zoom] : {std::pair{true, 1.0}, std::pair{true, 16.0}, std::pair{false, 16.0}}) {
  CAPTURE(floating);
  CAPTURE(zoom);
  MathUi u(false, false, kTwoOps, floating);
  REQUIRE(u.view().floating() == floating);
  const Node& n0 = u.node();
  {
    circuit::CircuitCanvas::View v;
    v.zoom = zoom;
    const IRect cr = u.view().canvas().rect();
    const float s = u.d.tree().scale();
    v.x = n0.x + n0.w + 160.0 - 0.5 * cr.w / (s * zoom);
    v.y = n0.y + 60.0 - 0.5 * cr.h / (s * zoom);
    u.view().canvas().setView(v);
    u.d.tree().layoutNow();
    u.d.step();
  }
  u.d.move(u.view().canvas().toDevice({n0.x + n0.w + 160.0f, n0.y + 60.0f}));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  circuit::NodeMenu* m = nullptr;
  for (size_t i = u.shell->overlay().childCount(); i-- > 0 && m == nullptr;) m = dynamic_cast<circuit::NodeMenu*>(&u.shell->overlay().child(i));
  REQUIRE(m != nullptr);
  u.d.type("math");
  REQUIRE(u.d.press("Return") == KeyResult::Widget);
  u.d.step();
  const std::vector<doc::DeviceId> made = otherMath(*u.ctx.doc(), u.g);
  REQUIRE(made.size() == 1);
  const doc::DeviceId g = made[0];
  const auto at = [&](Vec2 l) {
    const uint32_t n = u.view().patch().nodeOf(g);
    REQUIRE(n != kNone);
    const Node& nd = u.view().patch().nodes[n];
    return u.view().canvas().toDevice({nd.x + l.x * nd.scale, nd.y + l.y * nd.scale});
  };
  const auto typing = [&] {
    panel::GroupPanelFace* f = faceOn(u, g);
    REQUIRE(f != nullptr);
    return panel::test::equationState(f->element(static_cast<size_t>(f->indexOf(2))))->typing;
  };
  CHECK(typing());  // MX.24: the new module's box takes the keys
  u.d.click(at({150.0f, 150.0f}));  // its face, off the box (the plot)
  u.d.step();
  CHECK_FALSE(typing());
  const IRect cv = u.view().canvas().rect();
  u.d.click({static_cast<float>(cv.x) + 30.0f, static_cast<float>(cv.bottom()) - 30.0f});  // the canvas
  u.d.step();
  if (floating) {
    CircuitWindow* w = circuitWindows(*u.shell)->window();
    REQUIRE(w != nullptr);
    const Vec2 title{static_cast<float>(w->rect().x) + 80.0f, static_cast<float>(w->rect().y) + 0.5f * FloatingWindow::kTitleH};
    u.d.drag(title, {title.x - 120.0f, title.y - 60.0f});
    u.d.step();
  }
  const size_t h0 = u.history();
  const Vec2 box = at(kEquation);
  REQUIRE(u.d.tree().hitTest(box) == &u.view().canvas());
  u.d.click(box);
  u.d.step();
  CHECK(typing());
  REQUIRE(u.d.tree().focus() != nullptr);
  CHECK(u.d.tree().focus()->acceptsTextInput());  // (the app turns the OS's text input on for it)
  u.d.press("Ctrl+A");
  u.d.type("x * 2");
  u.d.press("Return");
  u.d.step();
  CHECK(equationOf(*u.ctx.doc(), g) == "x * 2");  // (BR21.C: as typed)
  CHECK(u.history() == h0 + 1);
  }
}

TEST_CASE("MX.24 the round face's label (real dispatch): the equation over the circle, a text cursor while hovered; a "
          "click on it opens the one-line bubble over it; Esc keeps the equation") {
  MathUi u;
  REQUIRE(u.round());
  u.d.move(u.at(kLabel));
  u.d.step();
  CHECK(u.d.tree().cursor() == Cursor::Text);
  u.d.move(u.at(kCircle));
  u.d.step();
  CHECK(u.d.tree().cursor() != Cursor::Text);
  const size_t h = u.history();
  u.d.click(u.at(kLabel));
  u.d.step();
  panel::MathProgramEditor* ed = panel::mathProgramEditorOf(u.view().canvas());
  REQUIRE(ed != nullptr);
  CHECK(ed->oneLine());
  CHECK(ed->anchor() == panel::MathProgramEditor::Anchor::Label);
  CHECK(ed->text() == "A * B");
  const Vec2 top = u.at({0.0f, 0.0f});
  CHECK(std::abs(static_cast<float>(ed->rect().x) - top.x) <= 2.0f);  // over the label: its top-left there
  CHECK(std::abs(static_cast<float>(ed->rect().y) - top.y) <= 2.0f);
  u.d.press("Escape");
  u.d.step();
  CHECK(panel::mathProgramEditorOf(u.view().canvas()) == nullptr);
  CHECK(u.equation() == "A * B");
  CHECK(u.history() == h);
}

TEST_CASE("MX.24 open / collapse (real dispatch): Shift+click on the round face, or its chevron, shows the full face (rows, "
          "scopes, plot, the operation in its circuit area) — one undo step each; the box's collapse control returns it "
          "to round; the flag is saved and loaded") {
  MathUi u;
  REQUIRE(u.round());
  const size_t h = u.history();
  u.d.click(u.at(kCircle), mod::kShift);
  u.d.step();
  CHECK(u.history() == h + 1);
  CHECK(opened(*u.ctx.doc(), u.g));
  CHECK_FALSE(u.round());
  CHECK(u.node().circuit);  // its circuit area, the operation inside
  CHECK(u.equation() == "A * B");
  CHECK(doc::panelTaps(*doc::findDevice(*u.ctx.doc(), u.g).device->panel).size() == 1);
  {  // saved and loaded: still open, the same face
    pq::Result<std::string> text = doc::serializeProject(*u.ctx.doc());
    REQUIRE(text.ok());
    pq::Result<doc::LoadedProject> back = doc::parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(opened(*back->project, u.g));
    CHECK(*doc::findDevice(*back->project, u.g).device->panel == *doc::findDevice(*u.ctx.doc(), u.g).device->panel);
  }
  // The collapse control at the box's left end: round again.
  u.frame();
  u.d.click(u.at(kCollapse));
  u.d.step();
  CHECK(u.history() == h + 2);
  CHECK_FALSE(opened(*u.ctx.doc(), u.g));
  CHECK(u.round());
  // The chevron at the circle's bottom: open.
  u.frame();
  u.d.click(u.at(kChevron));
  u.d.step();
  CHECK(u.history() == h + 3);
  CHECK_FALSE(u.round());
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(u.round());
  // A plain click on the circle is still the block's (no flag).
  u.frame();
  u.d.click(u.at(kCircle));
  u.d.step();
  CHECK(u.round());
  CHECK_FALSE(opened(*u.ctx.doc(), u.g));
}

TEST_CASE("MX.24 the canvas while an equation is being typed (real dispatch): Ctrl+wheel and a middle-button drag — over "
          "the canvas and over the bubble — zoom and pan the view; the bubble keeps the keys, its text, and follows its "
          "module") {
  MathUi u;
  REQUIRE(u.round());
  REQUIRE(u.d.enableGpu().ok());  // (faces paint — the bubble re-anchors at its module's paint)
  u.d.advance(0.1);
  u.d.doubleClick(u.at(kCircle));
  u.d.step();
  panel::MathProgramEditor* ed = panel::mathProgramEditorOf(u.view().canvas());
  REQUIRE(ed != nullptr);
  u.d.type(" + C");
  REQUIRE(ed->text() == "A * B + C");
  const Vec2 away = u.at({60.0f, 200.0f});  // the canvas, outside the bubble
  // Ctrl+wheel over the canvas: zoomed; the bubble still open, focused, its text kept — and it moved with the module.
  double z = u.view().canvas().view().zoom;
  u.d.wheel(away, 1.0f, 0.0f, mod::kCtrl);
  u.d.step();
  u.d.step();
  CHECK(u.view().canvas().view().zoom > z);
  REQUIRE(panel::mathProgramEditorOf(u.view().canvas()) == ed);
  CHECK(u.d.tree().focus() == ed);
  CHECK(ed->text() == "A * B + C");
  auto anchoredAt = [&] {  // the bubble's top-left at the label's
    u.d.step();  // (painted: it re-anchored; the next frame lays it out there)
    u.d.tree().layoutNow();
    const Vec2 top = u.at({0.0f, 0.0f});
    return std::abs(static_cast<float>(ed->rect().x) - top.x) <= 2.0f && std::abs(static_cast<float>(ed->rect().y) - top.y) <= 2.0f;
  };
  CHECK(anchoredAt());
  // Ctrl+wheel over the bubble itself.
  z = u.view().canvas().view().zoom;
  const ui::IRect er = ed->rect();
  u.d.wheel({static_cast<float>(er.x + er.w / 2), static_cast<float>(er.y + er.h / 2)}, -1.0f, 0.0f, mod::kCtrl);
  u.d.step();
  u.d.step();
  CHECK(u.view().canvas().view().zoom < z);
  REQUIRE(panel::mathProgramEditorOf(u.view().canvas()) == ed);
  CHECK(anchoredAt());
  // A middle-button drag over the canvas, then one that starts on the bubble: the view pans.
  double x = u.view().canvas().view().x;
  u.d.drag(away, {away.x + 80.0f, away.y + 30.0f}, 4, mod::kNone, PointerButton::Middle);
  u.d.step();
  u.d.step();
  CHECK(u.view().canvas().view().x != doctest::Approx(x));
  REQUIRE(panel::mathProgramEditorOf(u.view().canvas()) == ed);
  CHECK(anchoredAt());
  x = u.view().canvas().view().x;
  const ui::IRect er2 = ed->rect();
  const Vec2 on{static_cast<float>(er2.x + er2.w / 2), static_cast<float>(er2.y + er2.h / 2)};
  u.d.drag(on, {on.x - 60.0f, on.y}, 4, mod::kNone, PointerButton::Middle);
  u.d.step();
  u.d.step();
  CHECK(u.view().canvas().view().x != doctest::Approx(x));
  REQUIRE(panel::mathProgramEditorOf(u.view().canvas()) == ed);
  CHECK(u.d.tree().focus() == ed);
  CHECK(anchoredAt());
  // Still typing into it: Enter sets.
  u.d.type(" + 1");
  u.d.press("Enter");
  u.d.step();
  CHECK(panel::mathProgramEditorOf(u.view().canvas()) == nullptr);
  CHECK(u.equation() == "A * B + C + 1");
}

TEST_CASE("BR22.L equation box on the canvas (real dispatch): a text that does not parse stays, with its message, when the focus "
          "goes elsewhere — the old equation plays on; a click goes on typing it; Esc returns to the last valid one") {
  MathUi u(false, false, kTwoOps);
  const size_t h0 = u.history();
  auto box = [&] {
    panel::GroupPanelFace* f = faceOn(u, u.g);
    REQUIRE(f != nullptr);
    return *panel::test::equationState(f->element(static_cast<size_t>(f->indexOf(2))));
  };
  REQUIRE(u.d.enableGpu().ok());
  auto elsewhere = [&] {  // the click on empty canvas, and a frame
    const ui::IRect c = u.view().canvas().rect();
    u.d.click({static_cast<float>(c.right() - 30), static_cast<float>(c.bottom() - 30)});
    u.d.step();
    REQUIRE(u.d.render().ok());
  };
  u.d.click(u.at(kEquation));
  u.d.press("End");
  u.d.type(" + (C");
  elsewhere();
  CHECK_FALSE(box().typing);
  CHECK(box().drawn == "A * B + 1 + (C");  // (it was dropped: "A * B + 1")
  CHECK_FALSE(box().error.empty());
  CHECK(u.equation() == kTwoOps);
  CHECK(u.history() == h0);
  CHECK(u.ctx.status().find("still plays") != std::string::npos);
  // It outlives the face's elements: another edit rebuilds the scene.
  REQUIRE(u.ctx.store().dispatch(doc::SetTempoMap{{{0, 90.0}}}).ok());
  u.d.step();
  REQUIRE(u.d.render().ok());
  CHECK(box().drawn == "A * B + 1 + (C");
  // Typed on: the bracket closed, it is set.
  u.d.click(u.at(kEquation));
  REQUIRE(box().typing);
  CHECK(box().text == "A * B + 1 + (C");
  u.d.press("End");
  u.d.type(")");
  elsewhere();
  CHECK(u.equation() == "A * B + 1 + C");
  CHECK(box().error.empty());
  CHECK(box().drawn == "A * B + 1 + C");
  CHECK(u.history() == h0 + 2);
  // Esc: the last valid one.
  u.d.click(u.at(kEquation));
  u.d.press("End");
  u.d.type(" *");
  elsewhere();
  CHECK(box().drawn == "A * B + 1 + C *");
  u.d.click(u.at(kEquation));
  u.d.press("Escape");
  u.d.step();
  REQUIRE(u.d.render().ok());
  CHECK(box().drawn == "A * B + 1 + C");
  CHECK(box().error.empty());
  // Another equation set meanwhile (here an undo): the draft typed over the old one goes.
  u.d.click(u.at(kEquation));
  u.d.press("End");
  u.d.type(" *");
  elsewhere();
  REQUIRE(u.ctx.undo());
  u.d.step();
  REQUIRE(u.d.render().ok());
  CHECK(box().drawn == kTwoOps);
  CHECK(u.history() == h0 + 1);
}

TEST_CASE("MX.24 the full face's box while typing (real dispatch): Ctrl+wheel and a middle-button drag move the view; "
          "the box stays open with its text") {
  MathUi u(false, false, kTwoOps);
  u.d.click(u.at(kEquation));
  u.d.step();
  auto box = [&] {
    panel::GroupPanelFace* f = faceOn(u, u.g);
    REQUIRE(f != nullptr);
    return *panel::test::equationState(f->element(static_cast<size_t>(f->indexOf(2))));
  };
  REQUIRE(box().typing);
  u.d.type("+1");
  const std::string typed = box().text;
  const double z = u.view().canvas().view().zoom;
  u.d.wheel(u.at({150.0f, 300.0f}), 1.0f, 0.0f, mod::kCtrl);
  u.d.step();
  CHECK(u.view().canvas().view().zoom > z);
  CHECK(box().typing);
  CHECK(box().text == typed);
  const double x = u.view().canvas().view().x;
  const Vec2 from = u.at({150.0f, 300.0f});
  u.d.drag(from, {from.x + 50.0f, from.y}, 4, mod::kNone, PointerButton::Middle);
  u.d.step();
  CHECK(u.view().canvas().view().x != doctest::Approx(x));
  CHECK(box().typing);
  CHECK(box().text == typed);
}

TEST_CASE("MX.24 the function plot's static view is fixed at ±1 on both axes — a typed value moving the curve does not "
          "move it; the zoom chips (real dispatch) halve / double it and the range chip resets it, each one undo step") {
  FaceRig r("A * (1 - B) + 0.5", 1.0f);
  (void)r.render();
  auto plot = [&] { return *panel::test::mathPlotState(r.element(doc::kMathPlotId)); };
  REQUIRE(plot().mode == panel::test::MathPlotState::Mode::Static);
  CHECK(plot().lo == -1.0);
  CHECK(plot().hi == 1.0);
  // B typed 3: the curve moves (out of view at the top), the view stays.
  {
    const doc::MathInfo mi = *doc::mathInfo(*r.ctx.doc(), r.g);
    const doc::DeviceId b = mi.roles.sides[1].value;
    const dsp::Curve& c = *doc::findDevice(*r.ctx.doc(), b).device->curve(doc::kValueParam);
    REQUIRE(r.ctx.store().dispatch(doc::SetDeviceParam{b, std::string(doc::kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, 3.0), 0.5)}).ok());
  }
  (void)r.render();
  CHECK(plot().lo == -1.0);
  CHECK(plot().hi == 1.0);
  const size_t h = r.ctx.store().history().cursor();
  auto chip = [&](int k) {
    const doc::PanelElement& e = r.element(doc::kMathPlotId).desc();
    const ui::Rect c = plot().zoomChips[k];
    return r.px({e.x + (c.x0 + c.x1) * 0.5f, e.y + (c.y0 + c.y1) * 0.5f});
  };
  r.d->click(chip(1));  // + : in
  (void)r.render();
  CHECK(r.ctx.store().history().cursor() == h + 1);
  CHECK(plot().range == 0.5);
  CHECK(plot().lo == -0.5);
  CHECK(plot().hi == 0.5);
  r.d->click(chip(0));  // − : out
  (void)r.render();
  r.d->click(chip(0));
  (void)r.render();
  CHECK(plot().range == 2.0);
  CHECK(r.ctx.store().history().cursor() == h + 3);
  r.d->click(chip(2));  // ±2 → ±1
  (void)r.render();
  CHECK(plot().range == 1.0);
  CHECK(plot().hi == 1.0);
  CHECK(r.ctx.store().history().cursor() == h + 4);
}

TEST_CASE("render: math-face-opened-1x (MX.24: A * B opened by Shift+click on the project patch — the full face, its "
          "rows and scopes, the plot, the operation's atom in its circuit area)") {
  MathUi u;
  REQUIRE(u.d.enableGpu().ok());
  u.d.click(u.at(kCircle), mod::kShift);
  u.d.step();
  REQUIRE_FALSE(u.round());
  u.frame();
  {
    circuit::CircuitCanvas::View v = u.view().canvas().view();  // (zoomed: the operation inside its area legible)
    v.zoom = 1.6;
    u.view().canvas().setView(v);
    u.d.tree().layoutNow();
  }
  u.d.advance(0.3);
  auto img = u.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const Node& n = u.node();
  const Vec2 a = u.view().canvas().toDevice({n.x - 6.0f, n.y - 6.0f}), b = u.view().canvas().toDevice({n.x + n.w + 6.0f, n.y + n.h + 6.0f});
  const ui::IRect cr = u.view().canvas().rect();
  const int32_t x0 = std::clamp(static_cast<int32_t>(std::floor(a.x)), cr.x, cr.right()), y0 = std::clamp(static_cast<int32_t>(std::floor(a.y)), cr.y, cr.bottom());
  const int32_t x1 = std::clamp(static_cast<int32_t>(std::ceil(b.x)), x0 + 1, cr.right()), y1 = std::clamp(static_cast<int32_t>(std::ceil(b.y)), y0 + 1, cr.bottom());
  Image out;
  out.width = static_cast<uint32_t>(x1 - x0);
  out.height = static_cast<uint32_t>(y1 - y0);
  out.rgba.resize(size_t{out.width} * out.height * 4);
  for (uint32_t y = 0; y < out.height; ++y)
    for (uint32_t x = 0; x < out.width; ++x) {
      const uint8_t* px = img->pixel(static_cast<uint32_t>(x0) + x, static_cast<uint32_t>(y0) + y);
      std::copy(px, px + 4, out.pixel(x, y));
    }
  checkImage("math-face-opened-1x", out);
}

// BR21.C (ticket 2026-12-21_08-44-01): the Impulse view zooms out past its automatic length with the wheel (×2 per
// notch, 8 … 1024 samples; a decayed response goes on as its zeros), back by a double-click; its stems carry the traced
// waveform — the band-limited signal through those samples (exact at every sample, a curve between). Real dispatch.
TEST_CASE("BR21.C math face: the Impulse view's wheel zoom (8 … 1024 samples) and the traced waveform through its stems") {
  FaceRig r("A + y[-1] * B", 1.0f);
  typeValue(r, 1, "0.5");
  showView(r, kChipImpulse);
  (void)r.render();
  panel::test::MathPlotState s = plotOf(r);
  REQUIRE(s.impulse);
  REQUIRE(s.stems);
  const size_t n0 = s.h.size();
  CHECK(s.shown == n0);
  REQUIRE(s.trace.size() == (n0 - 1) * 8 + 1);
  double offLine = 0.0;
  for (size_t k = 0; k < n0; ++k) CHECK(s.trace[k * 8] == doctest::Approx(s.h[k]).epsilon(1e-9).scale(1.0));
  for (size_t k = 0; k + 1 < n0; ++k) offLine = std::max(offLine, std::fabs(s.trace[k * 8 + 4] - 0.5 * (s.h[k] + s.h[k + 1])));
  CHECK(offLine > 1e-3);  // (a curve between the samples, not their straight lines)
  for (const double y : s.trace) CHECK(std::isfinite(y));
  // The wheel over the plot: out by 2 per notch; the response is the same, the window longer (zeros after it).
  const Vec2 c = r.px(plotCentre(r));
  CHECK(r.d->wheel(c, -1.0f));  // (the plot takes it)
  r.d->step();
  (void)r.render();
  s = plotOf(r);
  CHECK(s.h.size() == n0);
  CHECK(s.shown == 2 * n0);
  const std::string span = std::to_string(2 * n0) + " smp";
  CHECK(std::any_of(s.labels.begin(), s.labels.end(), [&](const std::string& l) { return l.rfind(span, 0) == 0; }));
  for (int i = 0; i < 12; ++i) r.d->wheel(c, -1.0f);
  r.d->step();
  (void)r.render();
  s = plotOf(r);
  CHECK(s.shown == 1024u);  // (at most)
  CHECK_FALSE(s.stems);
  CHECK(s.curve);
  for (int i = 0; i < 12; ++i) r.d->wheel(c, 1.0f);
  r.d->step();
  (void)r.render();
  CHECK(plotOf(r).shown == 8u);  // (at least)
  // A double-click: the automatic length again.
  r.d->doubleClick(c);
  r.d->step();
  (void)r.render();
  s = plotOf(r);
  CHECK(s.shown == n0);
  CHECK(s.stems);
}
