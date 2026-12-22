// SL.5 (docs/plans/SL.md "SL.5"; pq/document/lanes.h "Lane data"; pq/views/panel/pan_curve.h): a Stereo Imager on a
// cable of 4 STEREO LANES in the shell's project patch view, by real window events (the test driver's pointer through
// the tree to the canvas, its tabs, its Spread column and the module's face):
//   - lane 3's tab, then a freehand stroke on the image: ONLY lane 3's own record changes (All's curve, the other lanes
//     untouched), one undo step; the face shows the lane's curve with All's drawn faintly behind (a flat All: on the
//     centre line); the tab carries the "own values" mark; undo / redo; the right-click menu's "Reset lane curve" (only
//     on a lane page with its own curve) gives the lane back to All in one step; on All a stroke edits All
//   - Spread on (the column's cell), a drag on the Scale slider (BR.AA: the Scale value block): Scale's spread, one undo
//     step; Scale ticks 4 lanes; Clear removes it; lane 2's page: a drag on Scale sets lane 2's offset only
//   - BR.AA (the data-knob path the Imager's Scale took before): a Convolution Reverb on the same lanes — a Spread drag on
//     its Stretch knob is the data knob's spread (lane values in the engine's state, not the record), the tool remembers
//     the data knob; lane 2's page: a drag sets lane 2's Stretch offset only
// No audio: what the lanes then play is tests/app/test_stereo_lane_modules.cpp "SL.5".
#include <doctest/doctest.h>

#include <cmath>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/document/lanes.h"
#include "pq/document/meta.h"
#include "pq/document/panel.h"
#include "pq/meta/convolver.h"
#include "pq/meta/imager.h"
#include "pq/ui/overlay.h"
#include "pq/views/panel/pan_curve.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_reverb.h"

using namespace lanes_face_fixture;

namespace {

using SB = ProjectCanvas::SpreadButton;

void settle(Ui& u) {
  u.d.step();
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
}
void cable(Ui& u, doc::DeviceId from, doc::DeviceId to) {
  doc::Wire w;
  w.id = u.ctx.store().ids().wire();
  w.from = from;
  w.to = to;
  REQUIRE(u.ctx.store().dispatch(doc::AddWire{w}).ok());
}
void run(Ui& u, const doc::ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
}
Vec2 tabAt(const Ui& u, doc::DeviceId g, uint32_t lane) {
  Rect r{};
  REQUIRE(u.view().canvas().laneTabRect(u.pp().nodeOf(g), lane, r));
  return {(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f};
}
Vec2 cellAt(Ui& u, doc::DeviceId g, SB b) {
  Rect page{};
  REQUIRE(u.view().canvas().lanePageRect(u.pp().nodeOf(g), page));
  u.d.move({(page.x0 + page.x1) * 0.5f, page.y1 - 4.0f});
  u.d.step();
  Rect r{};
  REQUIRE(u.view().canvas().spreadButtonRect(u.pp().nodeOf(g), b, r));
  return {(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f};
}
Menu* openMenu(const Ui& u) {
  for (size_t i = u.shell->overlay().childCount(); i-- > 0;)
    if (auto* m = dynamic_cast<Menu*>(&u.shell->overlay().child(i))) return m;
  return nullptr;
}
const MenuItem* itemOf(const Menu& m, std::string_view label) {
  for (const MenuItem& it : m.items())
    if (it.label == label) return &it;
  return nullptr;
}

// Lanes (4 stereo lanes) → Stereo Imager → Merge, placed by Tab and cabled; the Imager's engine. BR.AA: `conv`, a
// Convolution Reverb in the Imager's place (`imager` then names it, `eq` its Convolver).
struct Rig {
  Ui u;
  doc::DeviceId fan, imager, merge, eq, scale;
  bool convolution = false;
  explicit Rig(bool conv = false) : convolution(conv) {
    REQUIRE(u.d.enableGpu().ok());  // (frames are painted: the pan curve builds what it shows when it paints)
    fan = u.place(u.spot(0, 0), "lanes", "Lanes");
    imager = conv ? u.place(u.spot(1, 0), "convolution reverb", "Convolution Reverb")
                  : u.place(u.spot(1, 0), "stereo imager", "Stereo Imager");
    merge = u.place(u.spot(3, 0), "merge", "Merge");
    cable(u, fan, imager);
    cable(u, imager, merge);
    for (const doc::DeviceId g : {fan, merge}) {  // (each end: the cable may stop at the Imager)
      if (!doc::laneStereoOf(*doc::findDevice(*u.ctx.doc(), g).device))
        run(u, doc::ops::setLaneStereo(*u.ctx.doc(), u.ctx.store().ids(), g, true));
      run(u, doc::ops::setLaneCount(*u.ctx.doc(), u.ctx.store().ids(), g, 4));
    }
    settle(u);
    if (conv) {
      const std::optional<doc::ConvolutionInfo> info = doc::convolutionInfo(*u.ctx.doc(), imager);
      REQUIRE(info);
      eq = info->roles.convolver;
    } else {
      const std::optional<doc::StereoImagerInfo> info = doc::stereoImagerInfo(*u.ctx.doc(), imager);
      REQUIRE(info);
      eq = info->roles.eq;
      scale = info->roles.scale;
    }
    REQUIRE(u.node(imager).maskLanes == 4);
  }
  // The engine's state ("": none stored until its first data edit — then the type's default with nothing per lane).
  const doc::MetaInstance& inst() const {
    static const doc::MetaInstance kEmpty = doc::defaultMetaInstance(meta::imagerType());
    static const doc::MetaInstance kEmptyConv = doc::defaultMetaInstance(meta::convolverType());
    const doc::MetaInstance* m = doc::findDevice(*u.ctx.doc(), eq).device->metaAt("");
    return m != nullptr ? *m : convolution ? kEmptyConv : kEmpty;
  }
  meta::DataPtr allData() const { return allDataOf(meta::imagerType()); }
  meta::DataPtr allDataOf(const meta::Type& t) const {
    return doc::metaLaneData(t, doc::findDevice(*u.ctx.doc(), eq).device->metaAt(""), 0, 0);
  }
  panel::GroupPanelFace& face() const {
    Face* f = u.view().canvas().panelOn(u.view().scene().sceneNode[u.pp().nodeOf(imager)]);
    REQUIRE(f != nullptr);
    auto* p = dynamic_cast<panel::GroupPanelFace*>(f);
    REQUIRE(p != nullptr);
    return *p;
  }
  panel::Element& element(uint32_t id) const {
    panel::GroupPanelFace& f = face();
    const int32_t i = f.indexOf(id);
    REQUIRE(i >= 0);
    return f.element(static_cast<size_t>(i));
  }
  panel::PanCurveShown shown() const {
    panel::PanCurveShown s;
    REQUIRE(panel::panCurveShown(element(doc::kImagerCurveElement), s));
    return s;
  }
  Vec2 pt(double hz, double pan) const {
    const panel::Element& e = element(doc::kImagerCurveElement);
    const Vec2 l = panel::panCurvePoint(e, hz, pan);
    return u.at(imager, {e.rect().x0 + l.x, e.rect().y0 + l.y});
  }
  // A point of the Scale slider at height fraction `f` (0 top … 1 bottom).
  Vec2 scaleAt(float f) const { return at(doc::kImagerScaleElement, 0.5f, f); }
  // A point of element `id` at fractions (fx, fy) of its rect.
  Vec2 at(uint32_t id, float fx, float fy) const {
    const Rect r = element(id).rect();
    return u.at(imager, {r.x0 + fx * (r.x1 - r.x0), r.y0 + fy * (r.y1 - r.y0)});
  }
  void stroke(const std::vector<Vec2>& via) {
    u.d.move(via.front());
    u.d.down(via.front(), PointerButton::Left, mod::kNone);
    for (size_t i = 1; i < via.size(); ++i)
      for (int k = 1; k <= 6; ++k) {
        const float t = static_cast<float>(k) / 6.0f;
        u.d.move({via[i - 1].x + (via[i].x - via[i - 1].x) * t, via[i - 1].y + (via[i].y - via[i - 1].y) * t});
      }
    u.d.up(via.back());
    settle(u);
  }
};

}  // namespace

TEST_CASE("SL.5 imager lane page: tab 3, a stroke on the image — lane 3's own curve only, one undo step; All's ghost behind it; "
          "Reset lane curve; on All a stroke edits All — real dispatch") {
  Rig r;
  Ui& u = r.u;
  const meta::DataPtr all0 = r.allData();
  CHECK(meta::imagerCurve(all0.get()).nodes.empty());  // (Init: a flat All)
  u.d.click(tabAt(u, r.imager, 2));
  settle(u);
  {
    const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.imager, {});
    REQUIRE(t->laneShown() == 2u);
    CHECK(t->laneCount(r.eq) == 4);
  }
  settle(u);
  CHECK(r.shown().lane == 2u);
  CHECK_FALSE(r.shown().ownLane);
  CHECK(r.shown().ghost.empty());  // (no own curve yet: nothing behind)
  const size_t h0 = u.history();
  r.stroke({r.pt(200.0, -0.6), r.pt(800.0, 0.0), r.pt(3200.0, 0.6)});
  CHECK(u.history() == h0 + 1);
  REQUIRE(r.inst().laneRecord(2) != nullptr);
  const dsp::ImagerCurve lane = meta::imagerCurve(r.inst().laneRecord(2));
  CHECK(lane.nodes.size() >= 2);
  CHECK(dsp::imagerPan(lane.nodes, 200.0) == doctest::Approx(-0.6).epsilon(0.08));
  CHECK(meta::dataEqual(r.allData(), all0));  // All untouched …
  for (const uint32_t k : {0u, 1u, 3u}) CHECK(r.inst().laneRecord(k) == nullptr);  // … and the other lanes
  CHECK(u.node(r.imager).laneOffsets == 0b0100u);  // the tab's "own values" mark
  settle(u);
  {
    const panel::PanCurveShown s = r.shown();
    CHECK(s.ownLane);
    CHECK(s.nodes == lane.nodes);
    REQUIRE(s.ghost.size() >= 2);
    for (const Vec2& q : s.ghost) CHECK(q.x == doctest::Approx(s.centreX));  // All's flat curve, behind
  }
  // Undo / redo: one step.
  REQUIRE(u.ctx.store().undo());
  settle(u);
  CHECK(r.inst().laneRecord(2) == nullptr);
  REQUIRE(u.ctx.store().redo());
  settle(u);
  CHECK(r.inst().laneRecord(2) != nullptr);
  // The menu on a lane page with its own curve: "Reset lane curve" — one step, the lane follows All again.
  u.d.click(r.pt(1000.0, 0.0), mod::kNone, PointerButton::Right);
  settle(u);
  Menu* m = openMenu(u);
  REQUIRE(m != nullptr);
  REQUIRE(itemOf(*m, "Reset lane curve") != nullptr);
  const size_t h1 = u.history();
  for (int32_t i = 0; i < static_cast<int32_t>(m->items().size()); ++i)
    if (m->items()[static_cast<size_t>(i)].label == "Reset lane curve") m->choose(i);
  settle(u);
  CHECK(u.history() == h1 + 1);
  CHECK(r.inst().laneRecord(2) == nullptr);
  CHECK(u.node(r.imager).laneOffsets == 0u);
  // No own curve: no such item.
  u.d.click(r.pt(1000.0, 0.0), mod::kNone, PointerButton::Right);
  settle(u);
  m = openMenu(u);
  REQUIRE(m != nullptr);
  CHECK(itemOf(*m, "Reset lane curve") == nullptr);
  u.d.press("Escape");
  settle(u);
  // All's page (its tab): a stroke edits All; no lane gets a record.
  u.d.click(tabAt(u, r.imager, ProjectCanvas::kAllTab));
  settle(u);
  REQUIRE_FALSE(panel::makeDocPanelTarget(u.ctx, r.imager, {})->laneShown().has_value());
  r.stroke({r.pt(300.0, 0.5), r.pt(2000.0, -0.4)});
  CHECK_FALSE(meta::imagerCurve(r.allData().get()).nodes.empty());
  CHECK(r.inst().laneData.empty());
}

TEST_CASE("SL.5 imager Scale (BR.AA: the Scale value block): the Spread tool's drag on the Scale slider sets Scale's spread (one "
          "undo step), ticks 4 lanes, Clear removes it; on lane 2's page a drag sets lane 2's offset only — real dispatch") {
  Rig r;
  Ui& u = r.u;
  const doc::Binding scale = doc::controlBinding(r.scale, std::string(doc::kValueParam));
  auto block = [&]() -> const doc::Device& { return *doc::findDevice(*u.ctx.doc(), r.scale).device; };
  const double all = block().param(doc::kValueParam)->value;
  size_t h0 = u.history();
  u.d.click(cellAt(u, r.imager, SB::Tool));
  settle(u);
  REQUIRE(u.ctx.spreadToolOn(r.imager));
  CHECK(u.history() == h0);
  {
    const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.imager, {});
    CHECK(t->spreadTool(scale));
  }
  // A drag up from the slider's handle (Scale 100 %: a quarter down the track).
  u.d.drag(r.scaleAt(0.25f), r.scaleAt(0.05f), 8);
  settle(u);
  CHECK(u.history() == h0 + 1);
  const doc::LaneSpread sp = doc::laneSpread(block());
  REQUIRE(sp.on);
  CHECK(sp.lo != sp.hi);
  CHECK(block().param(doc::kValueParam)->value == all);  // All's Scale untouched
  REQUIRE(u.ctx.laneSpreadTool().has_value());
  CHECK(u.ctx.laneSpreadTool()->last == r.scale);
  CHECK(u.ctx.laneSpreadTool()->lastField.empty());  // (a value block's control, no data knob)
  {
    const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.imager, {});
    panel::PanelTarget::LaneTick ticks[16];
    CHECK(t->laneTicks(scale, ticks, 16) == 4);
    CHECK(t->spreadBand(scale).has_value());
  }
  // Clear (the column's cell): the last control's spread goes, one step.
  h0 = u.history();
  u.d.click(cellAt(u, r.imager, SB::Clear));
  settle(u);
  CHECK(u.history() == h0 + 1);
  CHECK_FALSE(doc::laneSpread(block()).on);
  // Spread off; lane 2's page: a drag on Scale is lane 2's offset (one step), All untouched.
  u.d.click(cellAt(u, r.imager, SB::Tool));
  settle(u);
  REQUIRE_FALSE(u.ctx.spreadToolOn(r.imager));
  u.d.click(tabAt(u, r.imager, 1));
  settle(u);
  h0 = u.history();
  u.d.drag(r.scaleAt(0.25f), r.scaleAt(0.6f), 8);
  settle(u);
  CHECK(u.history() == h0 + 1);
  CHECK(doc::laneOffsetMask(block()) == 0b0010u);
  CHECK(block().param(doc::kValueParam)->value == all);
  CHECK(u.node(r.imager).laneOffsets == 0b0010u);
}

TEST_CASE("SL.5 data knob (BR.AA: a Convolution Reverb's Stretch): the Spread tool's drag sets the data knob's spread in the "
          "engine's state (one undo step), the tool remembers the field; lane 2's page: a drag is lane 2's offset only — real "
          "dispatch") {
  Rig r(true);
  Ui& u = r.u;
  constexpr uint32_t kStretch = 7;  // (the prep row: Start 5, Length 6, Stretch 7, Decay 8)
  auto stretch = [&] { return meta::convolverPrep(r.allDataOf(meta::convolverType()).get()).stretch; };
  const double all = stretch();
  size_t h0 = u.history();
  u.d.click(cellAt(u, r.imager, SB::Tool));
  settle(u);
  REQUIRE(u.ctx.spreadToolOn(r.imager));
  u.d.drag(r.at(kStretch, 0.5f, 0.45f), r.at(kStretch, 0.5f, 0.05f), 8);
  settle(u);
  CHECK(u.history() == h0 + 1);
  const doc::LaneSpread sp = doc::laneSpread(r.inst().laneValues, "stretch");
  REQUIRE(sp.on);
  CHECK(sp.lo != sp.hi);
  CHECK(stretch() == all);  // the record untouched
  REQUIRE(u.ctx.laneSpreadTool().has_value());
  CHECK(u.ctx.laneSpreadTool()->last == r.eq);
  CHECK(u.ctx.laneSpreadTool()->lastField == "stretch");
  u.d.click(cellAt(u, r.imager, SB::Tool));
  settle(u);
  REQUIRE_FALSE(u.ctx.spreadToolOn(r.imager));
  u.d.click(tabAt(u, r.imager, 2));
  settle(u);
  h0 = u.history();
  u.d.drag(r.at(kStretch, 0.5f, 0.45f), r.at(kStretch, 0.5f, 0.9f), 8);
  settle(u);
  CHECK(u.history() == h0 + 1);
  CHECK(doc::laneOffsetMask(r.inst().laneValues, "stretch") == 0b0100u);
  CHECK(doc::laneOffset(r.inst().laneValues, "stretch", 2) < -0.05);
  CHECK(stretch() == all);
}
