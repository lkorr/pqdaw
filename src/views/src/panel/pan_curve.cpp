// SI.2: the pan curve drawn on a Stereo Image display (kind "pancurve"): pq/views/panel/pan_curve.h. UI thread only.

#include "pq/views/panel/pan_curve.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../meta/faces.h"
#include "elements_internal.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_meta.h"
#include "pq/document/modules_imager.h"
#include "pq/document/lanes.h"
#include "pq/document/model.h"
#include "pq/dsp/atom_state.h"  // kSideBandLoOffHz, kSideBandHiOffHz
#include "pq/meta/imager.h"
#include "pq/ui/overlay.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"engine", "image", "scale", "mono low", "mono high"};
constexpr float kFaceW = 220.0f, kFaceH = 170.0f;  // the Stereo Image face (engine_elements.cpp kSections)
constexpr float kRowsPerUnit = 4.0f;               // the stroke's rows per element unit of y
constexpr float kStrokePx = 3.0f;                  // device px a press travels before it is a stroke / a node drag
constexpr float kSimplifyPx = 1.5f;                // the RDP tolerance, device px
constexpr float kNodePx = 6.0f;                    // a node's grab radius, device px
constexpr float kHandleHit = 3.6f;                 // a handle's own reach over the display's chips (element units)
constexpr float kTextPx = 6.0f;
constexpr double kNodeGap = 1.001;                 // a dragged node stays this ratio off its neighbours' frequencies

// Where a mono source lands on the image at pan p (the display's position: the channel powers' difference over their
// sum, with the gains the imager applies; SI.7: and `side` of its side left), and the pan drawn at image position x.
double imagePos(double pan, double side = 1.0) noexcept {
  const dsp::ImagerGains g = dsp::imagerGains(std::clamp(pan, -1.0, 1.0), true);
  const double mid = 0.5 * (g.l + g.r), s = 0.5 * side * (g.l - g.r);
  const double l = (mid + s) * (mid + s), r = (mid - s) * (mid - s);
  return (r - l) / (r + l);
}
double panOfPos(double pos) noexcept { return std::asin(std::clamp(pos, -1.0, 1.0)) * 2.0 / std::numbers::pi; }

// Ramer–Douglas–Peucker: the points of `pts` kept at tolerance `tol` (the ends always).
void simplify(const std::vector<Vec2>& pts, float tol, std::vector<uint8_t>& keep, std::vector<std::pair<size_t, size_t>>& stack) {
  keep.assign(pts.size(), 0);
  if (pts.empty()) return;
  keep.front() = keep.back() = 1;
  stack.clear();
  stack.emplace_back(0, pts.size() - 1);
  while (!stack.empty()) {
    const auto [a, b] = stack.back();
    stack.pop_back();
    if (b <= a + 1) continue;
    const Vec2 d{pts[b].x - pts[a].x, pts[b].y - pts[a].y};
    const float len = std::sqrt(d.x * d.x + d.y * d.y);
    float worst = -1.0f;
    size_t at = a;
    for (size_t i = a + 1; i < b; ++i) {
      const Vec2 q{pts[i].x - pts[a].x, pts[i].y - pts[a].y};
      const float dist = len > 1e-6f ? std::fabs(q.x * d.y - q.y * d.x) / len : std::sqrt(q.x * q.x + q.y * q.y);
      if (dist > worst) worst = dist, at = i;
    }
    if (worst <= tol) continue;
    keep[at] = 1;
    stack.emplace_back(a, at);
    stack.emplace_back(at, b);
  }
}

void hzText(double hz, char* buf, size_t n) {
  if (hz >= 1000.0) std::snprintf(buf, n, "%.2f kHz", hz / 1000.0);
  else std::snprintf(buf, n, "%.0f Hz", hz);
}
void panText(double pan, char* buf, size_t n) {
  const long v = std::lround(std::fabs(pan) * 100.0);
  if (v == 0) std::snprintf(buf, n, "C");
  else std::snprintf(buf, n, "%ld %c", v, pan < 0.0 ? 'L' : 'R');
}

class PanCurve final : public Element {
public:
  explicit PanCurve(const doc::PanelElement& d) : Element(d) {}

  void bind(PanelTarget& t, FaceHost* host) override {
    image_.reset();
    if (const doc::Binding* b = binding(1); b != nullptr && b->bound()) image_ = t.engineFace(*b, "stereo_image", host);
  }

  // ---- painting ----
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    if (env.target == nullptr || env.ghost) return;
    const ui::Theme& th = *env.theme;
    const Map m = map();
    if (m.plot.covered) return;  // (the display's settings sheet is over the plot)
    const dsp::ImagerCurve& c = curve(*env.target);
    rebuild(m, c, {scale(*env.target), hzOf(*env.target, 3, 20.0), hzOf(*env.target, 4, 20000.0)});
    const Rect plot = shown_.plot;
    const Vec2 a = p.transform().map({plot.x0, plot.y0}), b = p.transform().map({plot.x1, plot.y1});
    p.drawList().pushClip({a.x, a.y, b.x, b.y});
    const Vec2 centre[2] = {{shown_.centreX, plot.y0}, {shown_.centreX, plot.y1}};
    p.dashed(centre, 0.8f, 3.0f, 3.0f, ui::rgba(255, 255, 255, 110));
    const Rgba shade = ui::rgba(6, 8, 12, 150);  // under a line: it reads over any picture
    if (shown_.ghost.size() >= 2) p.polyline(shown_.ghost, 1.0f, ui::mulAlpha(th.face.handle, 0.3f));  // SL.5: All's, behind
    if (shown_.eff.size() >= 2) {  // Scale is not 100 %, or a part is mono (SI.7): the drawn curve dimmed, what is heard bright
      p.polyline(shown_.line, 1.0f, ui::mulAlpha(th.face.handle, 0.5f));
      p.polyline(shown_.eff, 2.6f, shade);
      p.polyline(shown_.eff, 1.4f, th.face.value);
    } else if (shown_.line.size() >= 2) {
      p.polyline(shown_.line, 2.6f, shade);
      p.polyline(shown_.line, 1.4f, th.face.handle);
    }
    const int32_t hot = drag_ == Drag::Node ? node_ : env.hovered && drag_ == Drag::None ? hoverNode_ : -1;
    for (size_t i = 0; i < shown_.handles.size(); ++i) {
      const bool on = static_cast<int32_t>(i) == hot;
      p.disc(shown_.handles[i], on ? 3.6f : 2.8f, ui::rgba(6, 8, 12, 220));
      p.disc(shown_.handles[i], on ? 2.7f : 1.9f, on ? th.face.value : th.face.handle);
    }
    p.drawList().popClip();
    if (kTextPx * p.transform().scale < 6.0f * env.uiScale) return;  // (illegible: the picture alone)
    if (c.nodes.empty() && drag_ == Drag::None)
      p.text({0.5f * (plot.x0 + plot.x1), plot.y1 - 14.0f}, "Drag to draw the pan curve", kTextPx, ui::rgba(255, 255, 255, 120));  // (over Mono Low's tab at rest)
    if ((env.hovered || drag_ != Drag::None) && hover_.x >= 0.0f) {  // the pointer's frequency and pan (a node's own)
      double hz = m.hzAt(hover_.y), pan = m.panAt(hover_.x);
      if (hot >= 0 && static_cast<size_t>(hot) < c.nodes.size()) hz = c.nodes[static_cast<size_t>(hot)].freq, pan = c.nodes[static_cast<size_t>(hot)].pan;
      char f[24], q[16], buf[48];
      hzText(hz, f, sizeof f);
      panText(pan, q, sizeof q);
      std::snprintf(buf, sizeof buf, "%s \xC2\xB7 %s", f, q);
      p.textAligned({plot.x0 + 3.0f, plot.y0 + 5.0f}, buf, kTextPx, ui::rgba(255, 255, 255, 215), 0.0f);
    }
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}

  // ---- interaction ----
  bool interactive() const noexcept override { return true; }
  bool hit(Vec2 l) const noexcept override {
    const Map m = map();
    if (m.plot.covered) return false;
    const Vec2 f = m.toFace(l);
    if (f.x < m.plot.plot.x0 || f.x > m.plot.plot.x1 || f.y < m.plot.plot.y0 || f.y > m.plot.plot.y1) return false;
    // A node's handle is the curve's even where the display has a chip under it (a node at the top right could not be
    // grabbed otherwise; it can be moved off the chip).
    for (const Vec2& h : shown_.handles)
      if ((h.x - l.x) * (h.x - l.x) + (h.y - l.y) * (h.y - l.y) <= kHandleHit * kHandleHit) return true;
    return !image_ || stereoImagePlotAt(*image_, f);
  }
  bool dragging() const noexcept override { return drag_ != Drag::None; }
  ui::Cursor cursor() const noexcept override { return hoverNode_ >= 0 || drag_ == Drag::Node ? ui::Cursor::Move : ui::Cursor::Crosshair; }

  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    const doc::Binding* b = binding();
    if (b == nullptr) return false;
    const Map m = map();
    const std::vector<dsp::ImagerNode>& nodes = curve(t).nodes;
    switch (e.kind) {
      case K::Down: {
        const int32_t at = nodeAt(m, nodes, e.local, e.pxPerUnit);
        hover_ = e.local;
        hoverNode_ = at;
        if (e.button == ui::PointerButton::Right) return openMenu(e, t, at);
        if (e.button != ui::PointerButton::Left || !t.info(*b).valid) return false;
        if (e.clicks >= 2) {
          std::vector<dsp::ImagerNode> next = nodes;
          if (at >= 0) {
            next.erase(next.begin() + at);
          } else {
            if (next.size() >= dsp::kImagerMaxNodes) {
              t.notice("A pan curve holds at most 64 nodes");
              return true;
            }
            const double hz = m.hzAt(e.local.y);
            next.push_back({hz, dsp::imagerPan(nodes, hz)});  // on the curve: nothing moves until it is dragged
          }
          write(t, std::move(next));
          hoverNode_ = -1;
          return true;
        }
        orig_ = nodes;
        pressDev_ = lastDev_ = e.device;
        moved_ = false;
        if (at >= 0) {
          drag_ = Drag::Node;
          node_ = at;
          grab_ = {m.xOfPan(nodes[static_cast<size_t>(at)].pan), m.yOfHz(nodes[static_cast<size_t>(at)].freq)};
        } else {
          drag_ = Drag::Stroke;
          beginStroke(m, e.local);
        }
        return true;
      }
      case K::Move: {
        if (drag_ == Drag::None) {
          const int32_t at = nodeAt(m, nodes, e.local, e.pxPerUnit);
          const bool changed = at != hoverNode_ || e.local.x != hover_.x || e.local.y != hover_.y;
          hover_ = e.local;
          hoverNode_ = at;
          return changed;
        }
        hover_ = e.local;
        const Vec2 step{e.device.x - lastDev_.x, e.device.y - lastDev_.y};
        lastDev_ = e.device;
        if (!moved_) {  // a press that has not travelled is a click (no gesture, no undo step)
          const float dx = e.device.x - pressDev_.x, dy = e.device.y - pressDev_.y;
          if (dx * dx + dy * dy < kStrokePx * kStrokePx) return true;
          moved_ = true;
          t.begin(*b, drag_ == Drag::Node ? "Move Pan Node" : "Draw Pan Curve");
          gesture_ = true;
          if (drag_ == Drag::Node) {  // (the travel so far counts)
            const float k = (e.mods & ui::mod::kShift) != 0 ? 0.1f : 1.0f;
            grab_.x += (e.device.x - pressDev_.x - step.x) * k / e.pxPerUnit;
            if ((e.mods & ui::mod::kCtrl) == 0) grab_.y += (e.device.y - pressDev_.y - step.y) * k / e.pxPerUnit;
          }
        }
        if (drag_ == Drag::Node) {
          const float k = (e.mods & ui::mod::kShift) != 0 ? 0.1f : 1.0f;  // Shift: fine
          grab_.x += step.x * k / e.pxPerUnit;
          const bool lock = (e.mods & ui::mod::kCtrl) != 0;  // Ctrl: the frequency it had at the press
          if (!lock) grab_.y += step.y * k / e.pxPerUnit;
          std::vector<dsp::ImagerNode> next = orig_;
          const auto i = static_cast<size_t>(node_);
          if (i >= next.size()) return true;
          double hz = lock ? orig_[i].freq : m.hzAt(grab_.y);
          const double lo = i > 0 ? next[i - 1].freq * kNodeGap : dsp::kImagerMinHz;
          const double hi = i + 1 < next.size() ? next[i + 1].freq / kNodeGap : dsp::kImagerMaxHz;
          hz = std::clamp(hz, lo, std::max(lo, hi));
          next[i] = {hz, m.panAt(grab_.x)};
          write(t, std::move(next));
          return true;
        }
        extendStroke(m, e.local);
        write(t, strokeNodes(m, kSimplifyPx / std::max(1e-3f, e.pxPerUnit)));
        return true;
      }
      case K::Up: {
        if (drag_ == Drag::None) return false;
        drag_ = Drag::None;
        node_ = -1;
        if (gesture_) t.end();
        gesture_ = false;
        hoverNode_ = nodeAt(m, curve(t).nodes, e.local, e.pxPerUnit);
        return true;
      }
      case K::Leave:
        if (drag_ != Drag::None || (hover_.x < 0.0f && hoverNode_ < 0)) return false;
        hover_ = {-1.0f, -1.0f};
        hoverNode_ = -1;
        return true;
      case K::Wheel: return false;
    }
    return false;
  }
  void cancelDrag(PanelTarget& t) override {
    if (gesture_) t.cancel();
    gesture_ = false;
    drag_ = Drag::None;
    node_ = -1;
  }

  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    title = "Pan curve";
    body = "Where each frequency is panned, drawn on the stereo image (up: frequency; across: left \xE2\x80\xA6 right). Drag on "
           "the picture to draw: the stroke replaces the curve over the frequencies it covers. Drag a node to move it "
           "(Shift: fine; Ctrl: keep its frequency); double-click a node to delete it, the empty picture to add one. "
           "Right-click: Reset curve and the presets. With Scale off 100 %, and with Mono Low or Mono High on, "
           "the brighter line is what is heard. On a lane's "
           "page (its tab) the lane's own curve is drawn and edited, All's faintly behind it; Reset lane curve gives the lane "
           "back to All.";
  }

  // ---- tests ----
  const PanCurveShown& shown() const noexcept {
    shown_.drawing = drag_ == Drag::Stroke && moved_;
    return shown_;
  }
  Vec2 point(double hz, double pan) const noexcept {
    const Map m = map();
    return {m.xOfPan(pan), m.yOfHz(hz)};
  }

private:
  enum class Drag : uint8_t { None, Node, Stroke };

  // The image's plot (face units) and the face's fit into this element: element-local ↔ (frequency, pan).
  struct Map {
    StereoImagePlot plot;
    doc::EmbedFit fit;
    Vec2 toFace(Vec2 l) const noexcept { return {(l.x - fit.x) / fit.k, (l.y - fit.y) / fit.k}; }
    Vec2 toLocal(Vec2 f) const noexcept { return {fit.x + f.x * fit.k, fit.y + f.y * fit.k}; }
    float xOfPan(double pan, double side = 1.0) const noexcept { return fit.x + plot.xOf(static_cast<float>(imagePos(pan, side))) * fit.k; }
    float yOfHz(double hz) const noexcept { return fit.y + plot.yOf(static_cast<float>(hz)) * fit.k; }
    double panAt(float x) const noexcept { return panOfPos(plot.posAt((x - fit.x) / fit.k)); }
    double hzAt(float y) const noexcept {
      return std::clamp(static_cast<double>(plot.hzAt((y - fit.y) / fit.k)), dsp::kImagerMinHz, dsp::kImagerMaxHz);
    }
    Rect rect() const noexcept {
      const Vec2 a = toLocal({plot.plot.x0, plot.plot.y0}), b = toLocal({plot.plot.x1, plot.plot.y1});
      return {a.x, a.y, b.x, b.y};
    }
    bool same(const Map& o) const noexcept {
      const Rect& r = plot.plot;
      const Rect& q = o.plot.plot;
      return r.x0 == q.x0 && r.y0 == q.y0 && r.x1 == q.x1 && r.y1 == q.y1 && plot.axis == o.plot.axis && plot.zoom == o.plot.zoom &&
             fit.k == o.fit.k && fit.x == o.fit.x && fit.y == o.fit.y;
    }
  };
  Map map() const noexcept {
    Map m;
    if (image_) (void)stereoImagePlot(*image_, m.plot);
    m.fit = doc::embedFit(desc_.w, desc_.h, kFaceW, kFaceH);
    return m;
  }

  // The engine's curve (decoded when its data changes: the data is immutable, held so its address is not reused).
  // SL.5: on a lane page (PanelTarget::laneShown) the lane's record (doc::metaLaneData: its own record, else All's; its
  // Boost with its lane offset and spread), All's curve kept for the ghost behind it.
  const dsp::ImagerCurve& curve(const PanelTarget& t) const {
    Source src;
    const doc::MetaInstance* in = nullptr;
    if (const doc::Binding* b = binding()) {
      const doc::Project* p = t.project();
      const doc::Device* dev = p != nullptr ? doc::findDevice(*p, b->device).device : nullptr;
      in = dev != nullptr ? dev->metaAt(b->meta) : nullptr;
      if (in != nullptr) src.all = in->data;
      if (const std::optional<uint32_t> lane = t.laneShown(); lane && dev != nullptr) {
        src.lane = lane;
        src.lanes = std::max(t.laneCount(dev->id), *lane + 1);
        if (in != nullptr) {
          src.values = in->laneValues;
          for (const doc::MetaLaneData& x : in->laneData)
            if (x.lane == *lane) src.own = x.data;
        }
      }
    }
    if (!decoded_ || !(src == src_)) {
      src_ = std::move(src);
      const meta::DataPtr shown = src_.lane ? doc::metaLaneData(meta::imagerType(), in, *src_.lane, src_.lanes) : src_.all;
      curve_ = meta::imagerCurve(shown.get());
      ghost_ = src_.own != nullptr ? std::optional<dsp::ImagerCurve>(meta::imagerCurve(src_.all.get())) : std::nullopt;
      decoded_ = true;
      ++rev_;
    }
    return curve_;
  }

  // SI.7: a frequency by a value block's control (slots 3, 4: Mono Low, Mono High), `off` unbound.
  double hzOf(const PanelTarget& t, uint32_t slot, double off) const {
    const doc::Binding* b = binding(slot);
    if (b == nullptr || !b->bound()) return off;
    return dsp::evalCurveUnits(t.info(*b).curve, std::clamp(t.position(*b), 0.0, 1.0));
  }
  // BR.AA: the Scale now (slot 2: the Scale value block's control; a ghost pass: where modulation has it), 1 unbound.
  double scale(const PanelTarget& t) const {
    const doc::Binding* b = binding(2);
    if (b == nullptr || !b->bound()) return 1.0;
    return dsp::evalCurve(t.info(*b).curve, t.position(*b));
  }

  // What the module does to the curve on its way out: the Scale; SI.7: Mono Low and Mono High (Hz).
  struct Heard {
    double scale = 1.0, low = 20.0, high = 20000.0;
    bool operator==(const Heard&) const = default;
  };
  // The polylines and handles, when the curve, the mapping, the size or what is heard of the curve changed.
  void rebuild(const Map& m, const dsp::ImagerCurve& c, const Heard& heard) {
    if (built_ && builtRev_ == rev_ && builtMap_.same(m) && builtHeard_ == heard) return;
    const double scale = heard.scale;
    built_ = true;
    builtHeard_ = heard;
    builtRev_ = rev_;
    builtMap_ = m;
    ++shown_.builds;
    shown_.nodes = c.nodes;
    shown_.scale = scale;
    shown_.lane = src_.lane;  // SL.5
    shown_.ownLane = src_.own != nullptr;
    shown_.plot = m.rect();
    shown_.centreX = m.xOfPan(0.0);
    // Sample points: evenly up the axis, and every node's own frequency (its turn is drawn exactly).
    constexpr int kSteps = 96;
    units_.clear();
    for (int i = 0; i <= kSteps; ++i) units_.push_back(static_cast<float>(i) / kSteps);
    for (const dsp::ImagerNode& n : c.nodes)
      if (const float u = m.plot.axis.unit(static_cast<float>(n.freq)); u > 0.0f && u < 1.0f) units_.push_back(u);
    std::sort(units_.begin(), units_.end());
    shown_.line.clear();
    shown_.eff.clear();
    shown_.ghost.clear();
    // SI.7: where the side is taken away what is heard runs into the middle (no curve: it is there already).
    const bool mono = !c.nodes.empty() && (heard.low > static_cast<double>(dsp::kSideBandLoOffHz) || heard.high < static_cast<double>(dsp::kSideBandHiOffHz));
    const bool changed = scale != 1.0 || mono;
    for (const float u : units_) {
      const double hz = m.plot.axis.hz(u);
      const float y = m.fit.y + m.plot.yOfUnit(u) * m.fit.k;
      const double pan = dsp::imagerPan(c.nodes, hz);
      shown_.line.push_back({m.xOfPan(pan), y});
      if (changed) shown_.eff.push_back({m.xOfPan(std::clamp(scale * pan, -1.0, 1.0), mono ? dsp::sideBandGain(hz, heard.low, heard.high) : 1.0), y});
      if (ghost_) shown_.ghost.push_back({m.xOfPan(dsp::imagerPan(ghost_->nodes, hz)), y});  // SL.5: All's, as drawn
    }
    shown_.handles.clear();
    for (const dsp::ImagerNode& n : c.nodes) shown_.handles.push_back({m.xOfPan(n.pan), m.yOfHz(n.freq)});
  }

  // The node under `l` (the nearest within the grab radius), −1: none.
  static int32_t nodeAt(const Map& m, const std::vector<dsp::ImagerNode>& nodes, Vec2 l, float pxPerUnit) noexcept {
    const float r = kNodePx / std::max(1e-3f, pxPerUnit);
    float best = r * r;
    int32_t at = -1;
    for (size_t i = 0; i < nodes.size(); ++i) {
      const float dx = m.xOfPan(nodes[i].pan) - l.x, dy = m.yOfHz(nodes[i].freq) - l.y;
      if (const float d = dx * dx + dy * dy; d <= best) best = d, at = static_cast<int32_t>(i);
    }
    return at;
  }

  // SL.5: on a lane page, the lane's own record (its first edit copies All's in: ops::setImagerCurve).
  void write(PanelTarget& t, std::vector<dsp::ImagerNode> nodes) {
    const doc::DeviceId engine = binding()->device;
    const std::optional<uint32_t> lane = t.laneShown();
    (void)t.run([&](const doc::Project& p, doc::IdSource&) { return doc::ops::setImagerCurve(p, engine, std::move(nodes), lane); });
  }

  // ---- the freehand stroke: x per row of y (a function of frequency: the latest x of a row wins) ----
  int32_t rowOf(float y) const noexcept {
    return std::clamp(static_cast<int32_t>(std::lround((y - rowTop_) * kRowsPerUnit)), 0, static_cast<int32_t>(rowX_.size()) - 1);
  }
  void beginStroke(const Map& m, Vec2 l) {
    const Rect r = m.rect();
    rowTop_ = r.y0;
    rowX_.assign(static_cast<size_t>(std::max(1.0f, std::ceil((r.y1 - r.y0) * kRowsPerUnit))) + 1, 0.0f);
    rowLo_ = rowHi_ = rowOf(l.y);
    rowX_[static_cast<size_t>(rowLo_)] = std::clamp(l.x, r.x0, r.x1);
    last_ = l;
  }
  void extendStroke(const Map& m, Vec2 l) {
    const Rect r = m.rect();
    const int32_t a = rowOf(last_.y), b = rowOf(l.y);
    const float xa = std::clamp(last_.x, r.x0, r.x1), xb = std::clamp(l.x, r.x0, r.x1);
    if (a == b) {
      rowX_[static_cast<size_t>(b)] = xb;
    } else {
      const int32_t step = b > a ? 1 : -1;
      for (int32_t k = a + step;; k += step) {  // (row a keeps the x it had: only what the segment newly passes is set)
        rowX_[static_cast<size_t>(k)] = xa + (xb - xa) * static_cast<float>(k - a) / static_cast<float>(b - a);
        if (k == b) break;
      }
    }
    rowLo_ = std::min(rowLo_, b);
    rowHi_ = std::max(rowHi_, b);
    last_ = l;
  }
  // The curve with the stroke in place of what it covered: the nodes at the press outside the stroke's frequency span,
  // and the stroke simplified at `tol` (element units; raised until the whole fits dsp::kImagerMaxNodes).
  std::vector<dsp::ImagerNode> strokeNodes(const Map& m, float tol) {
    pts_.clear();
    for (int32_t k = rowLo_; k <= rowHi_; ++k) pts_.push_back({rowX_[static_cast<size_t>(k)], rowTop_ + static_cast<float>(k) / kRowsPerUnit});
    const double fHi = m.hzAt(pts_.front().y), fLo = m.hzAt(pts_.back().y);  // (y grows downwards: the top row is the highest)
    std::vector<dsp::ImagerNode> out;
    for (const dsp::ImagerNode& n : orig_)
      if (n.freq < fLo / kNodeGap || n.freq > fHi * kNodeGap) out.push_back(n);
    const size_t room = dsp::kImagerMaxNodes > out.size() + 2 ? dsp::kImagerMaxNodes - out.size() : 2;
    size_t count = 0;
    for (int tries = 0; tries < 24; ++tries, tol *= 1.5f) {
      simplify(pts_, tol, keep_, stack_);
      count = static_cast<size_t>(std::count(keep_.begin(), keep_.end(), uint8_t{1}));
      if (count <= room) break;
    }
    for (size_t i = 0; i < pts_.size(); ++i)
      if (keep_[i] != 0) out.push_back({m.hzAt(pts_[i].y), m.panAt(pts_[i].x)});
    return out;  // (ops::setImagerCurve sorts and sanitises)
  }

  bool openMenu(const FacePointer& e, PanelTarget& t, int32_t at) {
    ui::Widget* host = t.menuHost();
    const doc::Binding* b = binding();
    if (host == nullptr || b == nullptr || !t.info(*b).valid) return true;
    const doc::DeviceId engine = b->device;
    PanelTarget* target = &t;
    const std::vector<dsp::ImagerNode>& nodes = curve(t).nodes;
    // SL.5: on a lane page every item edits the lane's own record (presets too); "Reset lane curve" gives it back to All.
    const std::optional<uint32_t> lane = t.laneShown();
    std::vector<ui::MenuItem> menu;
    if (at >= 0 && static_cast<size_t>(at) < nodes.size()) {
      std::vector<dsp::ImagerNode> next = nodes;
      next.erase(next.begin() + at);
      menu.push_back(ui::MenuItem::item("Delete node", [target, engine, lane, next = std::move(next)] {
        (void)target->run([&](const doc::Project& p, doc::IdSource&) { return doc::ops::setImagerCurve(p, engine, next, lane); });
      }));
      menu.push_back(ui::MenuItem::sep());
    }
    ui::MenuItem reset = ui::MenuItem::item("Reset curve", [target, engine, lane] {
      (void)target->run([&](const doc::Project& p, doc::IdSource&) { return doc::ops::setImagerCurve(p, engine, {}, lane); });
    });
    reset.enabled = !nodes.empty();
    menu.push_back(std::move(reset));
    if (lane && src_.own != nullptr) {
      menu.push_back(ui::MenuItem::item("Reset lane curve", [target, engine, lane] {
        (void)target->run([&](const doc::Project& p, doc::IdSource&) { return doc::ops::setMetaLaneData(p, engine, *lane, nullptr); });
      }));
    }
    menu.push_back(ui::MenuItem::sep());
    for (uint32_t k = 0; k < doc::kImagerPresetCount; ++k) {
      const auto preset = static_cast<doc::ImagerPreset>(k);
      menu.push_back(ui::MenuItem::item(std::string(doc::imagerPresetName(preset)), [target, engine, preset, lane] {
        (void)target->run([&](const doc::Project& p, doc::IdSource&) { return doc::ops::setImagerPreset(p, engine, preset, lane); });
      }));
    }
    (void)ui::openContextMenu(*host, e.device, std::move(menu));
    return true;
  }

  std::shared_ptr<MetaFace> image_;  // the Stereo Image face under the element (shared with its `stereoimage` element)
  // What the shown curve was decoded from (the data are immutable, held so their addresses are not reused). SL.5: on a
  // lane page also the lane, N, the data knobs' lane values and the lane's own record.
  struct Source {
    meta::DataPtr all, own;
    std::optional<uint32_t> lane;
    uint32_t lanes = 0;
    std::vector<doc::DeviceValue> values;
    bool operator==(const Source& o) const noexcept {
      return all == o.all && own == o.own && lane == o.lane && lanes == o.lanes && values == o.values;
    }
  };
  mutable Source src_;
  mutable std::optional<dsp::ImagerCurve> ghost_;  // SL.5: All's curve behind a lane's own
  mutable dsp::ImagerCurve curve_;
  mutable bool decoded_ = false;
  mutable uint64_t rev_ = 0;
  bool built_ = false;
  Heard builtHeard_;
  uint64_t builtRev_ = 0;
  Map builtMap_;
  std::vector<float> units_;
  mutable PanCurveShown shown_;

  Drag drag_ = Drag::None;
  bool moved_ = false, gesture_ = false;
  int32_t node_ = -1, hoverNode_ = -1;
  Vec2 hover_{-1.0f, -1.0f}, pressDev_{0.0f, 0.0f}, lastDev_{0.0f, 0.0f}, grab_{0.0f, 0.0f}, last_{0.0f, 0.0f};
  std::vector<dsp::ImagerNode> orig_;  // the nodes at the press
  std::vector<float> rowX_;
  float rowTop_ = 0.0f;
  int32_t rowLo_ = 0, rowHi_ = 0;
  std::vector<Vec2> pts_;
  std::vector<uint8_t> keep_;
  std::vector<std::pair<size_t, size_t>> stack_;
};

std::unique_ptr<Element> makePanCurve(const doc::PanelElement& d) { return std::make_unique<PanCurve>(d); }

}  // namespace

bool panCurveShown(const Element& e, PanCurveShown& out) {
  const auto* c = dynamic_cast<const PanCurve*>(&e);
  if (c == nullptr) return false;
  out = c->shown();
  return true;
}

Vec2 panCurvePoint(const Element& e, double hz, double pan) {
  const auto* c = dynamic_cast<const PanCurve*>(&e);
  return c != nullptr ? c->point(hz, pan) : Vec2{0.0f, 0.0f};
}

void registerPanCurveElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                         float, float, ElementFactory)) {
  reg("pancurve", "Pan Curve", {}, kSlots, kFaceW, kFaceH, &makePanCurve);
}

}  // namespace pq::views::panel
