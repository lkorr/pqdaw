// AQ.13: what an embedded panel's elements and a control's modulation ghost are told (pq/views/panel/forwarding_target.h).
//   list    every virtual function of PanelTarget and DepthGestures (read out of their headers) is handed on by
//           ForwardingTarget: a new one that is not fails here instead of doing nothing in every embedded panel
//   embed   through a real embed element: the child's element gets the parent's lanes, spread, Reset, sample rate …
//           (19 functions were missing), its own clock runs and only what moved of it is redrawn
//   ghost   the ghost pass knows the lane shown (an EQ's silhouette was lane 1's on every lane page) and draws no ticks

#include <doctest/doctest.h>

#include <fstream>
#include <iterator>
#include <memory>
#include <regex>
#include <string>
#include <vector>

#include "pq/document/panel.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/theme.h"
#include "pq/views/panel/forwarding_target.h"
#include "pq/views/panel/group_panel_face.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::views;

namespace {

std::string sourceText(const char* path) {
  std::ifstream f(std::string(PQ_TEST_DATA_DIR) + "/../src/views/include/pq/views/" + path, std::ios::binary);
  REQUIRE_MESSAGE(f.good(), std::string(path));
  return {std::istreambuf_iterator<char>(f), {}};
}

// The names of the virtual functions declared between `from` and `to` (the first after it).
std::vector<std::string> virtuals(const std::string& text, std::string_view from, std::string_view to) {
  const size_t a = text.find(from);
  REQUIRE(a != std::string::npos);
  const size_t b = text.find(to, a);
  REQUIRE(b != std::string::npos);
  const std::string body = text.substr(a, b - a);
  std::vector<std::string> out;
  static const std::regex decl(R"(\n  virtual [^(\n~]*?(\w+)\()");
  for (std::sregex_iterator i(body.begin(), body.end(), decl), end; i != end; ++i) out.push_back((*i)[1].str());
  return out;
}

const doc::Binding kKnob = doc::Binding{doc::BindingKind::Control, doc::DeviceId{7}, {}, "cutoff"};

// A target that answers everything the embeds missed with something no default gives.
class Answers final : public panel::PanelTarget {
public:
  const panel::BoundInfo& info(const doc::Binding&) const override { return info_; }
  double position(const doc::Binding&) const override { return 0.25; }
  std::string format(const doc::Binding&, double) const override { return "f"; }
  std::optional<double> parse(const doc::Binding&, std::string_view) const override { return std::nullopt; }
  void begin(const doc::Binding&, const char*) override {}
  void setPosition(const doc::Binding&, double) override {}
  void setCurve(const doc::Binding&, const dsp::Curve&) override {}
  void end() override {}
  void cancel() override {}
  void setOnce(const doc::Binding&, double, const char*) override {}
  void reset(const doc::Binding&) override {}
  uint64_t revision() const override { return 1; }
  doc::PanelPtr childPanel(const doc::Binding&) const override { return child; }
  std::optional<double> ghostPosition(const doc::Binding&) const override { return 0.75; }

  std::string formatValue(const doc::Binding&, double) const override { return "live"; }
  bool replaced(const doc::Binding&) const override { return true; }
  bool resetState(const doc::Binding&) override { return ++resets, true; }
  Ticks songTick() const override { return 4242; }
  double sampleRate() const override { return 96000.0; }
  double equaveCents() const override { return 1901.955; }
  std::shared_ptr<const NoteStageStatus> noteStatus(doc::DeviceId) const override { ++asked; return nullptr; }
  std::shared_ptr<const dsp::ConvIrSummary> convolverIr(doc::DeviceId) const override { ++asked; return nullptr; }
  bool convolverIrSource() const override { return true; }
  std::string presetText(doc::DeviceId) const override { return "A Preset"; }
  bool openPresets(doc::DeviceId, ui::Vec2) override { return true; }
  bool pickSample(ui::Vec2, std::string, SampleEditBuilder) override { return ++picks, true; }
  std::optional<bool> notePreview() const override { return true; }
  void setNotePreview(bool) override { ++previews; }
  std::optional<uint32_t> laneShown() const override { return 3; }
  std::optional<uint32_t> laneChannelShown() const override { return 6; }
  uint32_t laneCount(doc::DeviceId) const override { return 5; }
  uint32_t laneTicks(const doc::Binding&, LaneTick* out, uint32_t cap) const override {
    if (cap > 0) out[0].position = 0.5f;
    return cap > 0 ? 1 : 0;
  }
  std::optional<SpreadBand> spreadBand(const doc::Binding&) const override { return SpreadBand{0.5, 0.25, 0.75, true}; }
  bool spreadTool(const doc::Binding&) const override { return true; }
  void setSpread(const doc::Binding&, double lo, double hi) override { spread = {lo, hi}; }

  doc::PanelPtr child;
  int resets = 0, picks = 0, previews = 0;
  mutable int asked = 0;
  std::pair<double, double> spread{};

private:
  panel::BoundInfo info_;
};

// An element that keeps the targets it is bound to and painted with, has a clock and moves in one corner.
struct Seen {
  panel::PanelTarget* bound = nullptr;
  int ghosts = 0;
  std::optional<uint32_t> ghostLane, ghostChannel;
  uint32_t ghostTicks = 0;
  bool ghostSpread = false;
  double ghostPosition = 0.0, updatedAt = 0.0;
};
Seen* gSeen = nullptr;

class Probe final : public panel::Element {
public:
  using Element::Element;
  void bind(panel::PanelTarget& t, FaceHost*) override { gSeen->bound = &t; }
  void paintLive(ui::FacePainter&, const panel::ElementEnv&) override {}
  void paintGhost(ui::FacePainter&, const panel::ElementEnv& env) override {
    panel::PanelTarget& t = *env.target;
    panel::PanelTarget::LaneTick ticks[4];
    ++gSeen->ghosts;
    gSeen->ghostLane = t.laneShown();
    gSeen->ghostChannel = t.laneChannelShown();
    gSeen->ghostTicks = t.laneTicks(kKnob, ticks, 4);
    gSeen->ghostSpread = t.spreadTool(kKnob) || t.spreadBand(kKnob).has_value();
    gSeen->ghostPosition = t.position(kKnob);
    t.setSpread(kKnob, 0.0, 1.0);  // it edits nothing
    CHECK_FALSE(t.resetState(kKnob));
  }
  bool update(double now) override { return gSeen->updatedAt = now, true; }
  double nextWake() const noexcept override { return 1.25; }
  void liveRects(std::vector<ui::Rect>& out) const override { out.push_back({2.0f, 4.0f, 10.0f, 12.0f}); }
};

struct Rig {
  Seen seen;
  Answers* target = nullptr;
  std::unique_ptr<panel::GroupPanelFace> face;

  Rig() {
    gSeen = &seen;
    static constexpr std::string_view kSlot[] = {"value"};
    (void)panel::registerElement({"test-probe", "Test Probe", {}, kSlot, 20, 20},
                                 [](const doc::PanelElement& d) -> std::unique_ptr<panel::Element> { return std::make_unique<Probe>(d); });
    auto child = std::make_shared<doc::Panel>();  // 100 x 50, shown at twice its size
    child->width = 100.0f;
    child->height = 50.0f;
    child->elements.push_back(element("test-probe", 1, {30.0f, 10.0f, 50.0f, 30.0f}, kKnob));
    auto parent = std::make_shared<doc::Panel>();
    parent->width = 300.0f;
    parent->height = 200.0f;
    parent->elements.push_back(element(std::string(doc::kEmbedKind), 1, {40.0f, 20.0f, 240.0f, 120.0f}, doc::panelBinding(doc::DeviceId{9})));
    auto t = std::make_unique<Answers>();
    t->child = child;
    target = t.get();
    face = std::make_unique<panel::GroupPanelFace>([parent] { return doc::PanelPtr(parent); }, std::move(t));
    face->attach(nullptr);
  }
  ~Rig() {
    face.reset();
    gSeen = nullptr;
  }
  static doc::PanelElement element(std::string kind, uint32_t id, ui::Rect r, doc::Binding b) {
    doc::PanelElement e;
    e.kind = std::move(kind);
    e.id = id;
    e.x = r.x0, e.y = r.y0, e.w = r.x1 - r.x0, e.h = r.y1 - r.y0;
    e.bindings.push_back(std::move(b));
    return e;
  }
};

}  // namespace

TEST_CASE("AQ.13 panel targets: ForwardingTarget hands on every function PanelTarget has") {
  const std::string element = sourceText("panel/element.h"), depth = sourceText("depth_arcs.h"), fwd = sourceText("panel/forwarding_target.h");
  std::vector<std::string> names = virtuals(element, "class PanelTarget : public DepthGestures {", "\nprivate:");
  CHECK(names.size() >= 59);  // (the list is read: a pattern that matches nothing would pass)
  const std::vector<std::string> gestures = virtuals(depth, "class DepthGestures {", "\n};");
  CHECK(gestures.size() >= 7);
  names.insert(names.end(), gestures.begin(), gestures.end());
  for (const std::string& n : names) {
    CAPTURE(n);
    const std::regex handed("[ *&]" + n + R"(\([^\n]*\boverride \{[^}]*\bin_\.)" + n + R"(\()");
    CHECK(std::regex_search(fwd, handed));
  }
}

TEST_CASE("AQ.13 panel targets: an element of an embedded panel gets everything its own panel would") {
  Rig r;
  REQUIRE(r.seen.bound != nullptr);
  panel::PanelTarget& t = *r.seen.bound;
  REQUIRE(&t != r.target);
  CHECK(t.formatValue(kKnob, 1.0) == "live");
  CHECK(t.replaced(kKnob));
  CHECK(t.resetState(kKnob));
  CHECK(r.target->resets == 1);
  CHECK(t.songTick() == 4242);
  CHECK(t.sampleRate() == 96000.0);
  CHECK(t.equaveCents() == 1901.955);
  (void)t.noteStatus(doc::DeviceId{7});
  (void)t.convolverIr(doc::DeviceId{7});
  CHECK(r.target->asked == 2);
  CHECK(t.convolverIrSource());
  CHECK(t.presetText(doc::DeviceId{7}) == "A Preset");
  CHECK(t.openPresets(doc::DeviceId{7}, {}));
  CHECK(t.pickSample({}, "Pick", {}));
  CHECK(r.target->picks == 1);
  CHECK(t.notePreview() == std::optional<bool>(true));
  t.setNotePreview(false);
  CHECK(r.target->previews == 1);
  CHECK(t.laneShown() == std::optional<uint32_t>(3));
  CHECK(t.laneChannelShown() == std::optional<uint32_t>(6));
  CHECK(t.laneCount(doc::DeviceId{7}) == 5);
  panel::PanelTarget::LaneTick ticks[2];
  CHECK(t.laneTicks(kKnob, ticks, 2) == 1);
  CHECK(ticks[0].position == 0.5f);
  REQUIRE(t.spreadBand(kKnob).has_value());
  CHECK(t.spreadBand(kKnob)->hi == 0.75);
  CHECK(t.spreadTool(kKnob));
  t.setSpread(kKnob, -0.5, 0.5);
  CHECK(r.target->spread == std::pair(-0.5, 0.5));
}

TEST_CASE("AQ.13 panel targets: an embedded panel's clock runs, and only what moved of it is redrawn") {
  Rig r;
  CHECK(r.face->nextWake() == 1.25);
  CHECK(r.face->update(3.5));
  CHECK(r.seen.updatedAt == 3.5);
  std::vector<ui::Rect> moved;
  REQUIRE(r.face->movedRects(moved));
  REQUIRE(moved.size() == 1);
  // The probe's corner (2 … 10, 4 … 12 of an element at 30, 10) in a child at twice its size, the embed at 40, 20: at
  // 104, 48 to 120, 64, plus what anti-aliasing may reach. (It was the whole embed: 200 x 100.)
  CHECK(moved[0].x0 <= 104.0f);
  CHECK(moved[0].y0 <= 48.0f);
  CHECK(moved[0].x1 >= 120.0f);
  CHECK(moved[0].y1 >= 64.0f);
  CHECK(moved[0].x1 - moved[0].x0 <= 16.0f + 12.0f);
  CHECK(moved[0].y1 - moved[0].y0 <= 16.0f + 12.0f);
}

TEST_CASE("AQ.13 panel targets: a control's modulation ghost knows the lane shown, draws no lane ticks and edits nothing") {
  Rig r;
  auto th = ui::loadTheme(ui::defaultThemePath());
  REQUIRE(th.ok());
  ui::DrawList dl;
  dl.reset(600, 400);
  ui::FacePainter p(dl, {{0.0f, 0.0f}, 2.0f});
  FaceEnv env;
  env.theme = &*th;
  r.face->paintLive(p, env);
  REQUIRE(r.seen.ghosts > 0);
  CHECK(r.seen.ghostPosition == 0.75);  // (the ghost's, not the stored 0.25)
  CHECK(r.seen.ghostLane == std::optional<uint32_t>(3));
  CHECK(r.seen.ghostChannel == std::optional<uint32_t>(6));
  CHECK(r.seen.ghostTicks == 0);
  CHECK_FALSE(r.seen.ghostSpread);
  CHECK(r.target->spread == std::pair(0.0, 0.0));
  CHECK(r.target->resets == 0);
}
