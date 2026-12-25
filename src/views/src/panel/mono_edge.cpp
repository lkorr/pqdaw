// SI.7: the handle of Mono Low / Mono High on a Stereo Image display (kind "monoedge"): pq/views/panel/mono_edge.h. UI
// thread only.

#include "pq/views/panel/mono_edge.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "../meta/faces.h"
#include "elements_internal.h"
#include "pq/document/panel.h"
#include "pq/dsp/atom_state.h"  // kSideBandLoOffHz, kSideBandHiOffHz: where the sound is off

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"value", "(none)", "image", "other end"};
constexpr std::string_view kEdges[] = {"low", "high"};
constexpr StyleSpec kStyle[] = {{"edge", StyleSpec::Type::Choice, 0, "low", kEdges}};
constexpr float kFaceW = 220.0f, kFaceH = 170.0f;  // the Stereo Image face (engine_elements.cpp kSections)
constexpr float kTabW = 26.0f, kTabH = 7.0f;       // the tab, element units
constexpr float kGrabPx = 8.0f;                    // it takes presses at least this far (device px) about its centre ...
constexpr float kGrab = 2.5f;                      // ... and this far (units) round it
constexpr float kOff = 0.75f;                      // a drag that ends this near the edge (units) ends at it
constexpr float kTextPx = 6.0f;
constexpr float kTextRoom = 10.0f, kReadoutRoom = 22.0f;  // the text lies in the tinted part when that is this high (on
                                                          // the high side: under the pan curve's own readout)

class MonoEdge final : public ValueElement {
public:
  explicit MonoEdge(const doc::PanelElement& d) : ValueElement(d), high_(d.text("edge", "low") == "high") {}

  void bind(PanelTarget& t, FaceHost* host) override {
    target_ = &t;
    image_.reset();
    if (const doc::Binding* b = binding(2)) image_ = t.engineFace(*b, "stereo_image", host);
  }

  // ---- painting ----
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    PanelTarget& t = *env.target;
    scale_ = p.transform().scale;
    const Map m = map();
    if (m.plot.covered) return;  // (the display's settings sheet is over the plot)
    const ui::Theme& th = *env.theme;
    const MonoEdgeShown s = shown(m, t);
    const Rgba accent = editable(t) ? th.face.value : ui::lerp(th.face.track, th.face.value, 0.35f);
    if (s.on) {
      const float edge = high_ ? s.plot.y0 : s.plot.y1;
      if (!env.ghost && std::fabs(edge - s.y) > 0.1f)
        p.roundedRect({s.plot.x0, std::min(s.y, edge), s.plot.x1, std::max(s.y, edge)}, 0.0f, ui::mulAlpha(accent, 0.13f));
      p.line({s.plot.x0, s.y}, {s.plot.x1, s.y}, 1.0f, ui::mulAlpha(accent, 0.8f));
    }
    if (!env.ghost) paintLanes(p, t, track(m), accent, th.face.handle, 1.0f);
    const bool hot = env.hovered || env.focused || drag_;
    const Rect& r = s.tab;
    p.roundedRect({r.x0 - 1.0f, r.y0 - 1.0f, r.x1 + 1.0f, r.y1 + 1.0f}, 3.0f, ui::rgba(6, 8, 12, 220));
    p.roundedRect(r, 2.0f, hot || s.on ? (hot ? ui::lerp(accent, th.face.handle, 0.35f) : accent) : ui::mulAlpha(th.face.handle, 0.7f));
    const float cy = 0.5f * (r.y0 + r.y1), cx = 0.5f * (r.x0 + r.x1);  // two grooves: it is pulled up and down
    for (const float dy : {-1.2f, 1.2f}) p.line({cx - 5.0f, cy + dy}, {cx + 5.0f, cy + dy}, 0.7f, ui::rgba(6, 8, 12, 200));
    if (env.ghost || (!s.on && !hot) || kTextPx * scale_ < 6.0f * env.uiScale) return;  // (illegible: the picture alone)
    const float room = high_ ? s.y - s.plot.y0 : s.plot.y1 - s.y, inward = high_ ? -5.0f : 5.0f;
    const float ty = s.y + (room >= (high_ ? kReadoutRoom : kTextRoom) ? inward : -inward);
    p.textAligned({r.x0 - 4.0f, ty}, text(t, s.on), kTextPx, ui::rgba(255, 255, 255, 225), 1.0f);
  }
  // Its own value alone (the other handle's modulation is the other handle's).
  bool ghosted(const PanelTarget& t) const override { return binding() != nullptr && t.ghostPosition(*binding()).has_value(); }

  // ---- interaction ----
  bool interactive() const noexcept override { return true; }
  bool hit(Vec2 l) const noexcept override {
    if (target_ == nullptr) return false;
    const Map m = map();
    if (m.plot.covered) return false;
    const MonoEdgeShown s = shown(m, *target_);
    if (!inside(grab(s.tab), l)) return false;
    const doc::Binding* other = otherEnd(*target_);
    if (!high_ || other == nullptr) return true;
    // The high handle lies over the low one: where both could be meant, the nearer; on top of each other, the one that
    // has come further from its own edge (the other is at its edge and can only go the way the first one came).
    const double hz = hzOf(*target_, *other);
    const Rect q = tabAt(m, m.yOf(hz), false);
    if (!inside(grab(q), l)) return true;
    const float mine = std::fabs(l.y - 0.5f * (s.tab.y0 + s.tab.y1)), its = std::fabs(l.y - 0.5f * (q.y0 + q.y1));
    if (std::fabs(mine - its) > 0.5f) return mine < its;
    return s.y - s.plot.y0 >= s.plot.y1 - m.yOf(hz);
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::ResizeNS; }

  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    noteGestures(e, t);
    if (wheelStep(e, t)) return true;
    const Map m = map();
    if (e.kind == K::Down) {
      if (e.button != ui::PointerButton::Left || !editable(t)) return false;  // (the right one: the control's menu, the host's)
      if (spreadPress(e, t, track(m))) return true;
      if (e.clicks >= 2) {
        t.reset(*binding());
        return true;
      }
      startDrag(t, e, high_ ? "Mono High" : "Mono Low");
      return true;
    }
    if (e.kind == K::Move && drag_) {
      const Rect plot = m.rect();
      if (spreadMove(e, t, (plot.y1 - plot.y0) * e.pxPerUnit, {0.0f, -1.0f})) return true;
      turned(t, e);
      const BoundInfo& i = bound(t);
      const float y = m.yOf(dsp::evalCurveUnits(i.curve, start_[0])) +
                      static_cast<float>(way_.y() * way_.rate() / std::max(1e-3f, e.pxPerUnit));
      double to = 0.0;
      if (high_ ? y <= plot.y0 + kOff : y >= plot.y1 - kOff) to = high_ ? 1.0 : 0.0;  // back at its edge: off
      else to = std::clamp(dsp::curvePosition(i.curve, dsp::curveOutput(i.curve, m.hzAt(y)), start_[0]), 0.0, 1.0);
      if (const doc::Binding* other = otherEnd(t)) {  // the handles meet but do not cross
        const double at = std::clamp(t.position(*other), 0.0, 1.0);
        to = high_ ? std::max(to, at) : std::min(to, at);
      }
      t.setPosition(*binding(), to);
      return true;
    }
    if (e.kind == K::Up && drag_) {
      endDrag(t);
      return true;
    }
    return false;
  }

  std::optional<ControlAnchor> anchor() const override {
    if (target_ == nullptr) return std::nullopt;
    const Rect r = shown(map(), *target_).tab;
    return ControlAnchor{{0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)}, 0.5f * kTabH, 0.5f * kTabW};
  }
  void visitControls(const ControlVisitor& fn) const override {
    if (target_ == nullptr || binding() == nullptr) return;
    const Map m = map();
    if (!m.plot.covered) fn(*binding(), shown(m, *target_).tab);
  }
  // A Depth cable's range: along the middle of the image, beside the tabs (the low handle's to the right, the high one's
  // to the left).
  std::optional<DepthTrack> depthTrackFor(const doc::Binding& b, const Rect& r) const override {
    if (binding() == nullptr || !(*binding() == b)) return ValueElement::depthTrackFor(b, r);
    const Map m = map();
    const Track k = track(m);
    return DepthTrack::linear(k.p0, k.p1, {-k.side.x, 0.0f}, 0.5f * kTabW + 2.5f).clipTo(m.rect());
  }

  MonoEdgeShown shownNow() const { return target_ != nullptr ? shown(map(), *target_) : MonoEdgeShown{}; }

protected:
  std::string hint() const override {
    return high_ ? " Drag the tab down from the image's top edge (Shift: fine); back at the edge, or a double-click: off."
                 : " Drag the tab up from the image's bottom edge (Shift: fine); back at the edge, or a double-click: off.";
  }
  double lanePlace(const PanelTarget& t, size_t /*slot*/, double position) const override {
    return std::clamp(static_cast<double>(map().plot.axis.unit(static_cast<float>(dsp::evalCurveUnits(bound(t).curve, position)))), 0.0, 1.0);
  }

private:
  // The image's plot (face units) and its face's fit into this element, as pan_curve.cpp's.
  struct Map {
    StereoImagePlot plot;
    doc::EmbedFit fit;
    float yOf(double hz) const noexcept { return fit.y + plot.yOf(static_cast<float>(hz)) * fit.k; }  // held in the plot
    double hzAt(float y) const noexcept { return static_cast<double>(plot.hzAt((y - fit.y) / fit.k)); }
    Rect rect() const noexcept {
      const Rect& r = plot.plot;
      return {fit.x + r.x0 * fit.k, fit.y + r.y0 * fit.k, fit.x + r.x1 * fit.k, fit.y + r.y1 * fit.k};
    }
  };
  Map map() const noexcept {
    Map m;
    if (image_) (void)stereoImagePlot(*image_, m.plot);
    m.fit = doc::embedFit(desc_.w, desc_.h, kFaceW, kFaceH);
    return m;
  }

  static bool inside(const Rect& r, Vec2 l) noexcept { return l.x >= r.x0 && l.x <= r.x1 && l.y >= r.y0 && l.y <= r.y1; }
  static double hzOf(const PanelTarget& t, const doc::Binding& b) {
    return dsp::evalCurveUnits(t.info(b).curve, std::clamp(t.position(b), 0.0, 1.0));
  }
  const doc::Binding* otherEnd(const PanelTarget& t) const {
    const doc::Binding* b = binding(3);
    return b != nullptr && t.info(*b).valid ? b : nullptr;
  }
  // The tab at a line: under the low one's, on the high one's, held inside the plot.
  static Rect tabAt(const Map& m, float y, bool high) noexcept {
    const Rect plot = m.rect();
    const float cx = 0.5f * (plot.x0 + plot.x1);
    const float y0 = high ? std::max(plot.y0, y - kTabH) : std::min(y, plot.y1 - kTabH);
    return {cx - 0.5f * kTabW, y0, cx + 0.5f * kTabW, y0 + kTabH};
  }
  // Where it takes a press: at a small zoom more than it shows.
  Rect grab(const Rect& r) const noexcept {
    const float px = kGrabPx / std::max(scale_, 1e-3f);
    const float gx = std::max(kGrab, px - 0.5f * kTabW), gy = std::max(kGrab, px - 0.5f * kTabH);
    return {r.x0 - gx, r.y0 - gy, r.x1 + gx, r.y1 + gy};
  }
  MonoEdgeShown shown(const Map& m, const PanelTarget& t) const {
    MonoEdgeShown s;
    s.high = high_;
    s.plot = m.rect();
    s.hz = binding() != nullptr ? hzOf(t, *binding()) : (high_ ? 20000.0 : 20.0);
    s.on = high_ ? s.hz < dsp::kSideBandHiOffHz : s.hz > dsp::kSideBandLoOffHz;
    s.y = m.yOf(s.hz);
    s.tab = tabAt(m, s.y, high_);
    return s;
  }
  // The travel up the image's middle, for the lanes' ticks and the range drag.
  Track track(const Map& m) const noexcept {
    const Rect plot = m.rect();
    const float cx = 0.5f * (plot.x0 + plot.x1);
    return Track{{cx, plot.y1}, {cx, plot.y0}, 6.0f, {high_ ? 1.0f : -1.0f, 0.0f}};
  }
  const std::string& text(const PanelTarget& t, bool on) {  // "MONO 120 Hz"; under the pointer at rest: "MONO off"
    static const std::string kOffText = "MONO off";
    if (!on) return kOffText;
    if (const std::string& value = readoutText(t, pos(t)); value != value_) value_ = value, text_ = "MONO " + value;
    return text_;
  }

  const bool high_;
  PanelTarget* target_ = nullptr;     // (lives as long as the face: Element::bind)
  std::shared_ptr<MetaFace> image_;  // the Stereo Image face under the element (shared with its `stereoimage` element)
  float scale_ = 1.0f;                // device px per unit at the last paint
  std::string value_, text_;
};

std::unique_ptr<Element> makeMonoEdge(const doc::PanelElement& d) { return std::make_unique<MonoEdge>(d); }

}  // namespace

bool monoEdgeShown(const Element& e, MonoEdgeShown& out) {
  const auto* m = dynamic_cast<const MonoEdge*>(&e);
  if (m == nullptr) return false;
  out = m->shownNow();
  return true;
}

void registerMonoEdgeElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                         float, float, ElementFactory)) {
  reg("monoedge", "Mono Edge", kStyle, kSlots, kFaceW, kFaceH, &makeMonoEdge);
}

}  // namespace pq::views::panel
