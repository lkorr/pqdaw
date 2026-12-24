// MX.12 (docs/plans/MX.md "MX.12"; pq/document/modules.h kMathPlotId; pq/document/math_plot.h): the Math face's
// FUNCTION PLOT (`mathplot`) — the equation itself drawn, beside the Out scope's picture of what it does over time.
//
//   data       the element's `equation` field (doc::mathPanel writes it; the panel is rebuilt with every equation) and
//              the letters' values: a letter's typed value (its Control slot: the knob's curve at its position), or —
//              while a cable replaces it (PanelTarget::replaced) — its newest sample on the face's trace tap. The curve
//              is doc::mathPlotStatic / mathPlotResponse of the equation (its reference rules, the engine's oracle), not
//              of the lowered graph: no lowering is waited for, any letter can be the plotted one, and a cabled letter
//              is just a value (the lowered transfer machinery, GroupTransfer, has none of these: it evaluates a
//              group's In → Out, in dB, and gives no curve when a signal from outside drives the circuit).
//   static     x = the plotted letter, y = Out, both over a FIXED −R … R (MX.24: R = 2^zoom, the group's `mathPlotZoom`
//              in the element's kMathPlotZoomField; ±1 by default — no fitting to the curve, so the view moves only when
//              the user zooms), a rule at 0 brighter on both axes, a step drawn as an edge (math_plot.h). The ZOOM chips at
//              the top left: `−` (out: R × 2), `+` (in: R / 2) and `±R` (back to ±1), each one undo step of the setting.
//              The live dot: the newest (letter, Out) sample of the tap, while it falls inside the plot.
//   response   (memory in x: a delay over it, y) |H| in dB over log frequency, 20 Hz … the base rate's Nyquist
//              (evaluated at the module's oversampled rate), dB fitted in 6 dB steps (24 … 96 dB tall). BR.Y (bug
//              2026-12-08_17-07-55: an allpass's magnitude is a flat line — the face gave no sign it does anything):
//              the PHASE of H too, in the response colour on its own scale (degrees, unwrapped from 20 Hz up, fitted
//              in 90° steps and named in a legend under the chips, ticks at the right edge; past 720° of travel
//              the principal value −180 … 180 with a break at each wrap), while the curve is not a dense comb's band
//              (there the phase turns faster than the plot's points). No curve when
//              the circuit is not linear in x or a pole is on / outside the unit circle: a short label says which. MX.15:
//              H comes from the expression (doc::mathPlotTransfer); when its stability needs poles of an order above
//              doc::kMathRootsInline the curve shows with "checking stability …" while the background job (below)
//              finds them, and goes when they say unstable.
//   z-plane    (MX.14; a response setup's DEFAULT view — the chips `Response | z-plane` at the top right switch; the
//              choice, the camera: view state by element id through the target, PanelTarget::viewValue: kept across
//              rebuilds, not saved) //              doc::mathPlotTransfer's poles and zeros, and |H(z)| in dB as a surface over the
//              disc |z| ≤ 1.3: a POLAR mesh (26 rings × S spokes — the footprint is the same at every azimuth, so a
//              turn never rescales it, and ring 20 is the unit circle exactly, so the magnitude response traced in the
//              curve colour lies on the mesh; MX.15: S = 2 · order rounded up to a power of two, 128 … 1024, so a comb's
//              peaks are resolved round the circle), heights clipped to an auto range (the 3rd … 97th percentile widened to the
//              unit circle's, 12 … 60 dB: a pole's peak a flat plateau), each vertex tinted by height (display → signal
//              → near white) and lit from a fixed key light, quads painter-sorted back to front. Floor: the rim, the axes
//              and the unit circle under the mesh, each pole's shadow with a stalk up to its peak; over the mesh zeros ○
//              where the surface meets the floor and poles × on their peaks (the range's top: drawn where the surface
//              shows them, not hidden under it; top-down they sit at their floor positions — the classic plot), a pole
//              on / outside the unit circle in the arm colour; roots past the rim counted in a label. Orthographic camera, az −35°, el
//              35°; a drag turns it (0.5° per px; el 0 … 90°, 90° = the classic top-down plot), a double-click resets.
//              Labels: "small-signal at A = 0.3, y = 0.42" (MX.20: a nonlinear circuit's linearisation at its OPERATING
//              POINT — the plotted letter at its level: a cabled one's live RMS over the tap's newest 2048 frames,
//              negative only for a mean clearly below 0, else its typed value; y at the rest there; ": no loop gain
//              here" when the loop has no slope at that point), "unstable"; "no stable rest: unstable at this level"
//              (Runaway: the poles where the loop comes closest to a rest); "no rest point" draws no surface. The
//              Response view draws the same linearisation, named the same. A live level re-linearises when it moves
//              by more than 3 % (floor 1e-3), at display rate at most; an affine (Exact) H never reads it. MX.15 ROOTS: up to doc::kMathRootsInline found in the evaluation; up to doc::kMathMaxRoots
//              on a BACKGROUND JOB (media::AnalysisWorker, the views' worker of sample analysis — one per plot, made
//              at its first job): "computing poles …" until its result lands at a later paint (the plot animates
//              while one runs), a newer evaluation cancels the running one (its flag, checked every 64 roots), the
//              plot's end cancels and joins; above, "order N: too many poles to draw" (the surface still shows).
//   impulse    (MX.22; the third chip, `Response | Impulse | z-plane`) h[n] from x to Out, doc::mathPlotImpulse: from the
//              same H when the circuit is linear in x; else the circuit RUN (the reference simulator) to a small impulse
//              on top of x held at its level — the point MX.20 names, labelled "small impulse at A = …, y = …" —, or the
//              reason there is none (unstable, no rest, does not settle, a step there). Its length is automatic (until
//              under −60 dB of its peak, 65536 samples at most: "first N samples: not died away"); x in samples, the
//              whole length in ms at the module's rate at the right; stems up to 64 samples, a curve (a min / max band
//              past 512) above. BR21.C: the wheel over it zooms the window out / in (×2 per notch; 8 … 1024 samples, a
//              decayed response padded with its zeros; double-click: the automatic length again — view state
//              "impulseLen"), and stems carry the TRACED waveform through them: the band-limited signal those samples
//              are (Σ h[k] sinc(t − k)), 8 points per sample. A simulated one is re-run as the z-plane is re-linearised (the 3 % level rule) and, for a
//              cabled coefficient, at most 15 times a second.
//   cost       a curve is computed in the paint that first needs it — when the equation (a new element), a typed
//              value, the Tolerance, the rate or the oversampling changed; a cabled letter's live value at EVERY poll
//              of the tap that moved it (BR.Y, bug 2026-12-08_20-36-25: it was held to 15 a second — a coefficient
//              on a cable moved the surface in steps; the tap is polled on the tree's readout grid, 30 or 60 Hz) —
//              an H of an order above doc::kMathRootsInline, whose roots are a job, still at most 15 times a second
//              and never while its job runs; nothing while no value moves; a paint draws the cached points,
//              rules and labels (no allocation); the z-plane's grid likewise, a turn only re-projects the cached
//              vertices and re-sorts the quads in place (no allocation, no H evaluated). The tap's window is the trace scopes' (TraceTail): acquired at the
//              first paint, let go after 0.5 s without one, so a face off screen computes and reads nothing.
// UI thread only.

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "elements_internal.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules_math.h"
#include "pq/document/math_plot.h"
#include "pq/dsp/curve.h"
#include "pq/media/waveform.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/panel/math_plot.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"group", "tolerance"};
constexpr StyleSpec kStyle[] = {{"equation", StyleSpec::Type::Text, 0, ""}, {"letters", StyleSpec::Type::Text, 0, ""}};
constexpr uint32_t kStaticPoints = 256, kResponsePoints = 160;
constexpr float kPad = 4.0f, kLabelPx = 5.0f;
constexpr double kLiveInterval = 1.0 / 15.0;  // a cabled letter's value on an H whose roots are a job: at most this often
constexpr double kLowHz = 20.0;
// MX.20: the plotted letter's live level — over its newest frames on the tap (43 ms at 48 kHz) —, and how far it must
// move (relative, with a floor) before a circuit non-linear in it is linearised again.
constexpr uint32_t kLevelFrames = 2048;
constexpr double kLevelMove = 0.03, kLevelFloor = 1e-3;

std::string numLabel(double v) {
  char b[24];
  const double a = std::fabs(v);
  if (a != 0.0 && (a >= 1e4 || a < 1e-3)) std::snprintf(b, sizeof b, "%.0e", v);
  else std::snprintf(b, sizeof b, "%g", std::fabs(v) < 1e-12 ? 0.0 : v);
  return b;
}
std::string hzLabel(double hz) {
  char b[16];
  if (hz >= 1000.0) std::snprintf(b, sizeof b, "%gk", hz / 1000.0);
  else std::snprintf(b, sizeof b, "%g", hz);
  return b;
}
// A rule step of about span / 4: 1, 2 or 5 × 10^k.
double niceStep(double span) {
  const double raw = span / 4.0, mag = std::pow(10.0, std::floor(std::log10(raw)));
  const double f = raw / mag;
  return (f < 1.5 ? 1.0 : f < 3.5 ? 2.0 : f < 7.5 ? 5.0 : 10.0) * mag;
}

// ---- MX.14: the z-plane's mesh and camera ----
constexpr int kRings = 26, kUnitRing = 20;  // ring k at radius kRim · k / kRings: ring 20 is |z| = 1
constexpr int kMinSpokes = 128, kMaxSpokes = 1024;  // MX.15: 2 · order, a power of two, in this range
constexpr double kRim = 1.3;
constexpr float kHeight = 0.75f;  // the clipped range's height (world units; the rim's radius 1.3)
constexpr float kAz0 = -35.0f, kEl0 = 35.0f, kTurn = 0.5f;  // degrees; degrees per px of drag
constexpr float kChipPx = 5.0f, kChipH = 8.0f;
// The views by index (the "view" view value; chip_ by index): laid out Response, Impulse, z-plane from the left.
enum View : int { kViewResponse = 0, kViewZ = 1, kViewImpulse = 2, kViews = 3 };
constexpr const char* kChipText[kViews] = {"Response", "z-plane", "Impulse"};
constexpr int kChipOrder[kViews] = {kViewResponse, kViewImpulse, kViewZ};
constexpr const char* kUnstableText = "unstable: the response does not decay";
constexpr const char* kRunawayText = "no stable rest: unstable at this level";  // MX.20
// MX.22: the Impulse view — up to this many samples drawn as stems (a lollipop each), longer as a curve; past
// 2 × kImpulseColumns samples each column holds the min and the max of its samples (a band, as the Response's comb).
constexpr size_t kImpulseStems = 64, kImpulseColumns = 256;
// BR21.C: the window the wheel zooms (samples), and the traced waveform's points per sample.
constexpr int32_t kImpulseMinLen = 8, kImpulseMaxLen = 1024;
constexpr int kTracePerSample = 8;
bool inside(const Rect& r, Vec2 p) noexcept { return p.x >= r.x0 && p.x <= r.x1 && p.y >= r.y0 && p.y <= r.y1; }

// An orthographic camera: azimuth about the height axis, elevation over the floor; `scale` world → element units.
struct Camera {
  float ca = 1.0f, sa = 0.0f, ce = 1.0f, se = 0.0f, scale = 1.0f, ox = 0.0f, oy = 0.0f;
  Vec2 map(float x, float y, float h, float& depth) const noexcept {
    const float across = ca * x - sa * y, d = sa * x + ca * y;
    depth = d * ce - h * se;  // (larger: farther)
    return {ox + across * scale, oy - (d * se + h * ce) * scale};
  }
};

class MathPlot final : public Element {
public:
  explicit MathPlot(doc::PanelElement d) : Element(std::move(d)) {
    // MX.17: the field is an equation, or a program's text: plotted as one expression where it is one (its lines shared, not
    // written out), else its H is solved over its lines (doc::mathPlotTransfer(MathScript) — always a response setup).
    if (std::optional<doc::MathScript> s = doc::parseMathScript(desc_.text("equation", ""))) {
      expr_ = doc::mathScriptFlatten(*s);
      if (!expr_) script_ = std::move(s);
    }
    if (expr_) setup_ = doc::mathPlotSetup(*expr_);
    if (script_) setup_ = doc::mathPlotSetup(*script_);
    const std::string_view names = desc_.text("letters", "");
    for (const char c : names)
      if (c >= 'A' && c <= 'Z') letters_.push_back(static_cast<uint32_t>(c - 'A'));
    // The trace scopes' twin (kind scope, the tap's signals) names the face's one tap for the feed.
    twin_.kind = "scope";
    for (size_t s = doc::kMathPlotValueSlot + letters_.size(); s < desc_.bindings.size(); ++s) twin_.bindings.push_back(desc_.bindings[s]);
    traces_ = twin_.bindings.size() >= 2;
    // What it reads, as bindings of its own (the panel's Data slots only name the blocks: the plot is no control of
    // them): each letter's typed value, the Tolerance, the group's oversampling.
    for (size_t i = 0; i < letters_.size(); ++i) {
      const doc::Binding* b = binding(doc::kMathPlotValueSlot + i);
      values_.push_back(doc::controlBinding(b != nullptr ? b->device : doc::DeviceId{}, std::string(doc::kValueParam)));
    }
    if (const doc::Binding* b = binding(1)) tolerance_ = doc::controlBinding(b->device, std::string(doc::kValueParam));
    if (const doc::Binding* b = binding(0)) oversample_ = doc::settingBinding(b->device, std::string(doc::kGroupOversample));
    for (size_t i = 0; i < letters_.size(); ++i)
      if (letters_[i] == setup_.letter) xSlot_ = static_cast<int>(i);
    outSlot_ = static_cast<int>(twin_.bindings.size()) - 1;
  }
  ~MathPlot() override {
    tail_.letGo();
    cancelJob();  // (worker_'s end joins: the job stops within 64 roots)
  }

  // ---- static layer: the well ----
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t /*layer*/) const noexcept override { return th.device.display; }
  void paintStatic(ui::FacePainter& p, uint32_t /*layer*/) const override {
    p.roundedRect({0.0f, 0.0f, desc_.w, desc_.h}, 4.0f, ui::rgba(255, 255, 255));
  }

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    dot_ = false;
    if (env.target != nullptr) {
      probe_.seen(clock());
      target_ = env.target;
      if (traces_) (void)tail_.hold(*env.target, twin_);
      refresh(*env.target);
    }
    if (zShown()) {
      paintZ(p, th);
      paintChips(p, th);
      return;
    }
    const Rect r = plot();
    // Rules (faint), the zero rules (brighter), labels — all cached at the evaluation.
    for (const float x : xRules_) p.line({x, r.y0}, {x, r.y1}, 0.6f, th.device.displayGrid);
    for (const float y : yRules_) p.line({r.x0, y}, {r.x1, y}, 0.6f, th.device.displayGrid);
    if (xZero_) p.line({*xZero_, r.y0}, {*xZero_, r.y1}, 0.8f, th.device.displayGridMajor);
    if (yZero_) p.line({r.x0, *yZero_}, {r.x1, *yZero_}, 0.8f, th.device.displayGridMajor);
    for (const Label& l : labels_) p.textAligned(l.at, l.text, kLabelPx, th.device.displayText, l.align);
    for (const Label& l : rootLabels_) p.textAligned(l.at, l.text, kLabelPx, th.device.displayText, l.align);
    ui::DrawList& dl = p.drawList();
    const ui::FaceTransform& ft = p.transform();
    dl.pushClip({ft.origin.x + r.x0 * ft.scale, ft.origin.y + r.y0 * ft.scale, ft.origin.x + r.x1 * ft.scale,
                 ft.origin.y + r.y1 * ft.scale});
    const Rgba c = th.device.curve;
    if (curve_ && phase_) {  // BR.Y: the phase, under the magnitude (its runs: one per stretch between wraps / gaps)
      const std::span<const Vec2> all(phasePts_);
      for (size_t i = 0; i + 1 < phaseRuns_.size(); ++i)
        if (phaseRuns_[i + 1] - phaseRuns_[i] >= 2)
          p.polyline(all.subspan(phaseRuns_[i], phaseRuns_[i + 1] - phaseRuns_[i]), 1.1f, ui::mulAlpha(th.device.response, 0.9f));
      for (const float y : phaseTicks_) p.line({r.x1 - 3.0f, y}, {r.x1, y}, 0.8f, th.device.response);
      // The labels' grounds, in the well's colour as the chips': over the phase curve, which would cross them out, and
      // under the magnitude, which stays whole.
      for (const Label& l : phaseLabels_) {
        const float w = p.textWidth(l.text, kLabelPx), x0 = l.at.x - w * l.align;
        p.roundedRect({x0 - 1.0f, l.at.y - 3.5f, x0 + w + 1.0f, l.at.y + 3.5f}, 1.5f, ui::withAlpha(th.device.display, 200));
      }
    }
    if (curve_ && stems_) {  // MX.22: a short impulse response, a stem per sample from the zero line
      if (tracePts_.size() >= 2) p.polyline(tracePts_, 1.2f, ui::mulAlpha(c, 0.55f));  // BR21.C: the traced waveform
      for (const Vec2 q : pts_) {
        p.line({q.x, stemBase_}, q, 1.0f, c);
        p.disc(q, 1.4f, c);
      }
    } else if (curve_ && bars_) {  // MX.22: a long one, a bar per column (its samples' range)
      for (size_t i = 0; i + 1 < pts_.size(); i += 2) p.line(pts_[i], pts_[i + 1], 1.2f, c);
    } else if (curve_ && pts_.size() >= 2) {
      // (a polyline, not a series: a step is two points at one x — a spline through them would overshoot)
      p.polyline(pts_, 4.0f, ui::mulAlpha(c, 0.1f));
      p.polyline(pts_, 1.4f, c);
      if (setup_.mode == doc::MathPlotMode::Static && tail_.held() && xSlot_ >= 0) {
        const float x = tail_.newest(static_cast<size_t>(xSlot_)), y = tail_.newest(static_cast<size_t>(outSlot_));
        const float rx = static_cast<float>(range());
        if (std::isfinite(x) && std::isfinite(y) && x >= -rx && x <= rx && y >= lo_ && y <= hi_) {
          dotAt_ = {xOf(x), yOf(y)};
          dot_ = true;
          p.glow(dotAt_, 8.0f, ui::mulAlpha(c, 0.45f));
          p.disc(dotAt_, 3.0f, th.face.ink);
          p.ring(dotAt_, 3.0f, 1.0f, c);
        }
      }
    } else if (!label_.empty()) {
      p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}, label_, 7.0f, th.device.displayText);
    }
    dl.popClip();
    if (curve_ && phase_)
      for (const Label& l : phaseLabels_) p.textAligned(l.at, l.text, kLabelPx, th.device.response, l.align);
    if (setup_.mode == doc::MathPlotMode::Response) paintChips(p, th);
    if (setup_.mode == doc::MathPlotMode::Static) paintZoomChips(p, th);
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return kAnyChange; }

  // ---- MX.14: the chips, the camera ----
  bool interactive() const noexcept override { return setup_.mode == doc::MathPlotMode::Response || setup_.mode == doc::MathPlotMode::Static; }
  // (the response view hits only on its chips — a press on the curve moves the block, as before; the z-plane turns;
  // MX.24: the static view only on its zoom chips)
  bool hit(Vec2 l) const noexcept override {
    if (!Element::hit(l)) return false;
    if (setup_.mode == doc::MathPlotMode::Static) return zoomChipAt(l) >= 0;
    if (setup_.mode != doc::MathPlotMode::Response) return false;
    // (BR21.C: the Impulse view's plot takes the wheel and a double-click: its zoom)
    return view_ == kViewZ || (view_ == kViewImpulse && inside(plot(), l)) || inside(chip_[0], l) || inside(chip_[1], l) ||
           inside(chip_[2], l);
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Pointer; }
  bool dragging() const noexcept override { return drag_; }
  void cancelDrag(PanelTarget& /*t*/) override { drag_ = false; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    if (setup_.mode == doc::MathPlotMode::Static) {  // MX.24: the zoom chips (the group's mathPlotZoom: one undo step)
      if (e.kind != K::Down || e.button != ui::PointerButton::Left) return false;
      const int c = zoomChipAt(e.local);
      const doc::Binding* g = binding();
      if (c < 0 || g == nullptr) return false;
      const int32_t z = c == 0 ? zoom_ + 1 : c == 1 ? zoom_ - 1 : 0;
      if (z < doc::kMathPlotZoomMin || z > doc::kMathPlotZoomMax || (c == 2 && zoom_ == 0)) return true;
      const doc::DeviceId group = g->device;
      (void)t.run([group, z](const doc::Project& p, doc::IdSource&) {
        return doc::ops::setDeviceSetting(p, group, std::string(doc::kMathPlotZoomSetting), z == 0 ? std::nullopt : std::optional<double>(z));
      });  // (`this` may be gone: the panel is rebuilt)
      return true;
    }
    if (setup_.mode != doc::MathPlotMode::Response) return false;
    // BR21.C: the wheel zooms the impulse window (×2 per notch, 8 … 1024 samples); a double-click: automatic again.
    if (impulseShown() && e.kind == K::Wheel && e.wheel.y != 0.0f && inside(plot(), e.local)) {
      const int32_t set = static_cast<int32_t>(std::lround(t.viewValue(id(), "impulseLen", 0.0)));  // (notches between paints add up)
      const int32_t now = set > 0 ? set : static_cast<int32_t>(std::max<size_t>(imp_.h.size(), kImpulseMinLen));
      const int32_t next = std::clamp(e.wheel.y < 0.0f ? now * 2 : now / 2, kImpulseMinLen, kImpulseMaxLen);
      t.setViewValue(id(), "impulseLen", next);
      return true;
    }
    if (impulseShown() && e.kind == K::Down && e.button == ui::PointerButton::Left && e.clicks >= 2 && inside(plot(), e.local)) {
      t.setViewValue(id(), "impulseLen", 0);
      return true;
    }
    if (e.kind == K::Down) {
      if (e.button != ui::PointerButton::Left) return false;
      for (int c = 0; c < kViews; ++c)
        if (inside(chip_[c], e.local)) {
          t.setViewValue(id(), "view", c);
          drag_ = false;
          return true;
        }
      if (view_ != kViewZ) return false;
      if (e.clicks >= 2) {  // back to the default camera
        t.setViewValue(id(), "az", kAz0);
        t.setViewValue(id(), "el", kEl0);
        az_ = kAz0, el_ = kEl0;
        drag_ = false;
        return true;
      }
      drag_ = true;
      from_ = e.device;
      az0_ = az_, el0_ = el_;
      return true;
    }
    if (e.kind == K::Move && drag_) {
      const float px = 1.0f / std::max(e.uiScale, 1e-3f);  // (logical px: the same turn per pointer travel at any scale)
      float az = az0_ + (e.device.x - from_.x) * px * kTurn;
      az -= 360.0f * std::floor((az + 180.0f) / 360.0f);
      const float el = std::clamp(el0_ + (e.device.y - from_.y) * px * kTurn, 0.0f, 90.0f);
      t.setViewValue(id(), "az", az);
      t.setViewValue(id(), "el", el);
      az_ = az, el_ = el;
      return true;
    }
    if (e.kind == K::Up && drag_) {
      drag_ = false;
      return true;
    }
    return false;
  }

  // ---- the tap (the live dot, a cabled letter's value) ----
  bool pollVoices(PanelTarget& t) override {
    if (!tail_.held()) return false;
    const PaintProbe::Seen seen = probe_.poll(clock());
    if (seen == PaintProbe::Seen::Hidden) {
      tail_.letGo();
      return false;
    }
    return tail_.poll(t, twin_) || seen == PaintProbe::Seen::Ask;
  }
  void bind(PanelTarget& /*t*/, FaceHost* host) override { tail_.attach(host); }
  void setShown(bool shown) override {  // AQ.9: off the screen: the tap goes at once (the next paint takes it again)
    if (!shown) tail_.letGo();
  }
  void stillShown() override { probe_.seen(clock()); }
  VoiceTapReader* voiceReader(PanelTarget& t) const override { return traces_ ? tail_.reader(t, twin_) : nullptr; }
  bool animating() const noexcept override { return tail_.live() || job_ != nullptr; }  // (a root job: paint until it lands)
  // MX.16 (follow-up to BR.Y: "smooth"): while a cabled letter is live and H is short (its roots found inline), the plot
  // follows it at DISPLAY rate — its own frame tick (Element::update, asked every frame while nextWake is now) polls the
  // tap and repaints when a cabled value moved; a paint then computes the new curve (refresh). Nothing is computed
  // while the values stand still (a poll and a compare per frame; after half a second of that the readout poll alone).
  bool fast() const noexcept {
    return target_ != nullptr && cabled_ && evaluated_ && hOrder_ <= doc::kMathRootsInline && !heavy_ && tail_.held() && tail_.live() &&
           probe_.lately(clock()) && clock() - evaluatedAt_ <= 0.5;
  }
  bool update(double /*now*/) override {
    if (!fast()) return false;
    (void)tail_.poll(*target_, twin_);
    for (size_t i = 0; i < letters_.size(); ++i) {
      const uint32_t l = letters_[i];
      if (!cabledLetter_[l]) continue;
      const float x = tail_.newest(i);
      if (std::isfinite(x) && std::fabs(static_cast<double>(x) - held_[l]) > 1e-5 * std::max(1.0, std::fabs(static_cast<double>(x)))) {
        ++frameUpdates_;
        return true;
      }
    }
    if (double level = 0.0; levelLive_ && byLevel_ && liveLevel(level) && levelMoved(level)) {  // MX.20
      ++frameUpdates_;
      return true;
    }
    return false;
  }
  double nextWake() const noexcept override { return fast() ? 0.0 : std::numeric_limits<double>::infinity(); }

  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    const char x[2] = {static_cast<char>('A' + setup_.letter), 0};
    if (impulseShown()) {  // MX.22
      title = "Plot: impulse response";
      body = std::string("What one impulse into ") + x + " does at Out, sample by sample (the other letters held), until it has "
             "died away (below -60 dB of its peak; the axis in samples, its length in ms at the module's rate). Exact while "
             "the equation is linear in " + x + ". Else the response the circuit really gives to a small impulse on top of " +
             x + " held at its level (a cabled " + x + ": its live RMS; else its typed value), after it settled there — the "
             "label names the point; a step there has no small-signal response, and a circuit that does not settle says so.";
    } else if (setup_.mode == doc::MathPlotMode::Response && view_ == kViewZ) {
      title = "Plot: z-plane";
      body = std::string("The poles (x) and zeros (o) of the transfer function from ") + x +
             " to Out (the other letters held), and its magnitude in dB as a surface over the complex plane; the unit "
             "circle traced on it is the frequency response. An equation non-linear in " + x + " shows its small-signal "
             "poles at its operating point: " + x + " held at its level (a cabled " + x + ": its live RMS; else its typed "
             "value) and y at the rest it settles to there (the label names both); with no rest at that level it says so "
             "and shows the poles where the loop comes closest to one. "
             "Drag to turn (all the way up: the classic top-down plot), double-click to reset; Response shows the curve, "
             "Impulse the impulse response.";
    } else if (setup_.mode == doc::MathPlotMode::Response) {
      title = "Plot: frequency response";
      body = std::string("The equation has memory in ") + x +
             ", so Out is no single function of it: its magnitude response from " + x +
             " to Out instead (the other letters held at their values), exact while the equation is linear in " + x +
             " (else its small-signal response at the operating point the z-plane names). The second line is the phase in degrees (its range under the chips): an allpass leaves the magnitude flat and "
             "turns only the phase.";
    } else {
      title = "Plot: Out over " + std::string(x);
      body = std::string("Out as ") + x + " goes across the view, the other letters at their typed values (a cabled letter at its live "
                                         "value). The dot is the live input and output. The view is fixed (both axes -1 ... 1 until "
                                         "zoomed): - and + at the top left zoom out and in, the range chip goes back to 1.";
    }
  }

  test::MathPlotState state() const {
    test::MathPlotState s;
    s.mode = setup_.mode == doc::MathPlotMode::Static     ? test::MathPlotState::Mode::Static
             : setup_.mode == doc::MathPlotMode::Response ? test::MathPlotState::Mode::Response
                                                          : test::MathPlotState::Mode::None;
    s.curve = curve_;
    s.label = label_;
    s.points = pts_;
    s.lo = lo_, s.hi = hi_;
    s.range = range();
    for (int c = 0; c < 3; ++c) s.zoomChips[c] = zoomChip_[c];
    s.letter = setup_.letter;
    s.evaluations = evaluations_;
    s.dot = dot_;
    s.dotAt = dotAt_;
    s.zplane = zShown();
    s.surface = surface_;
    s.zkind = static_cast<uint8_t>(zp_.kind);
    s.unstable = zp_.unstable;
    s.poles = zp_.poles.size();
    s.zeros = zp_.zeros.size();
    s.az = az_, s.el = el_;
    s.projections = projections_;
    for (int c = 0; c < kViews; ++c) s.chips[c] = chip_[c];
    s.impulse = impulseShown();
    if (s.impulse) {
      s.ikind = static_cast<uint8_t>(imp_.kind);
      s.h = imp_.h;
      s.decayed = imp_.decayed;
      s.stems = curve_ && stems_;
      s.shown = shownH_.size();
      s.trace = traceY_;
      s.steps = imp_.steps;
    }
    for (const Label& l : labels_) s.labels.push_back(l.text);
    s.poleAt = poleP_;
    s.zeroAt = zeroP_;
    for (const Label& l : rootLabels_) s.labels.push_back(l.text);
    s.order = tf_.order;
    s.spokes = static_cast<uint32_t>(spokes_);
    s.computing = job_ != nullptr;
    s.jobs = jobs_;
    s.evalMicros = evalMicros_, s.projectMicros = projectMicros_;
    s.frameUpdates = frameUpdates_;
    s.level = opLevel_, s.restY = opY_;
    s.levelLive = levelLive_;
    s.poleZ = zp_.poles;
    s.phase = curve_ && phase_;
    if (s.phase) {
      s.phasePoints = phasePts_;
      s.phaseLo = phaseLo_, s.phaseHi = phaseHi_;
      s.phaseWrapped = phaseWrapped_;
      for (const Label& l : phaseLabels_) s.labels.push_back(l.text);
    }
    return s;
  }
  // (test access: mathPlotWaitRoots)
  void waitRoots() {
    if (worker_) worker_->waitIdle();
  }

private:
  struct Label {
    Vec2 at;
    std::string text;
    float align = 0.0f;
  };
  static double clock() { return MetaFace::clockNow(); }
  Rect plot() const noexcept { return {kPad, kPad, desc_.w - kPad, desc_.h - kPad}; }
  // Static: x −1 … 1; response: log frequency 20 Hz … Nyquist.
  float xOf(double x) const noexcept {
    const Rect r = plot();
    const double u = setup_.mode == doc::MathPlotMode::Response ? std::log(x / kLowHz) / std::log(nyquist_ / kLowHz) : (x / range() + 1.0) * 0.5;
    return r.x0 + static_cast<float>(u) * r.width();
  }
  float yOf(double y) const noexcept {
    const Rect r = plot();
    const double span = hi_ - lo_;
    // (far outside: held just past the edge, so the clipped line keeps its slope into it)
    const double u = std::clamp((y - lo_) / span, -1.0, 2.0);
    return r.y1 - static_cast<float>(u) * r.height();
  }
  static double value(const PanelTarget& t, const doc::Binding& b) {
    if (!b.device.valid()) return 0.0;
    return dsp::evalCurveUnits(t.info(b).curve, std::clamp(t.position(b), 0.0, 1.0));
  }
  // MX.20: the plotted letter's live level — its RMS over the newest kLevelFrames on the tap, negative only when its mean
  // is clearly below 0 (|mean| >= RMS / 4: a DC or offset signal; audio round 0 counts as positive, so the sign does not
  // flicker). False: the tap has none.
  bool liveLevel(double& out) const noexcept {
    double mean = 0.0, rms = 0.0;
    if (xSlot_ < 0 || !tail_.level(static_cast<size_t>(xSlot_), kLevelFrames, mean, rms) || !std::isfinite(rms)) return false;
    out = mean < 0.0 && -mean >= 0.25 * rms ? -rms : rms;
    return true;
  }
  bool levelMoved(double level) const noexcept {
    const double was = held_[setup_.letter];
    return std::fabs(level - was) > kLevelMove * std::max({std::fabs(level), std::fabs(was), kLevelFloor});
  }
  // MX.20: where a non-linear H was linearised, for its label: "small-signal at A = 0.3, y = 0.42" (a live level:
  // "A level 0.3 (live)"); a loop with no slope there says so (a flat plot that is right, not broken).
  std::string operatingText(const doc::MathTransfer& h) const {
    char b[112];
    const char x = static_cast<char>('A' + setup_.letter);
    auto g = [](double v) { return std::fabs(v) < 5e-4 ? 0.0 : v; };
    if (levelLive_) std::snprintf(b, sizeof b, "small-signal at %c level %.2g (live), y = %.2g", x, g(h.level), g(h.restY));
    else std::snprintf(b, sizeof b, "small-signal at %c = %.2g, y = %.2g", x, g(h.level), g(h.restY));
    std::string out = b;
    if (h.kind == doc::MathZKind::SmallSignal && h.den.size() == 1 && (script_ || (expr_ && expr_->feedback))) out += ": no loop gain here";
    return out;
  }
  // MX.22: where a non-linear circuit's impulse response was run — the same point, named as MX.20 names it.
  std::string impulseText(const doc::MathImpulse& m) const {
    char b[112];
    const char x = static_cast<char>('A' + setup_.letter);
    auto g = [](double v) { return std::fabs(v) < 5e-4 ? 0.0 : v; };
    if (levelLive_) std::snprintf(b, sizeof b, "small impulse at %c level %.2g (live), y = %.2g", x, g(m.level), g(m.restY));
    else std::snprintf(b, sizeof b, "small impulse at %c = %.2g, y = %.2g", x, g(m.level), g(m.restY));
    return b;
  }

  // The values now; a new curve when they moved (see the file comment).
  void refresh(PanelTarget& t) {
    if ((!expr_ && !script_) || setup_.mode == doc::MathPlotMode::None) return;
    if (job_ != nullptr && job_->done.load(std::memory_order_acquire)) {  // MX.15: the background roots landed
      const std::shared_ptr<RootJob> j = std::move(job_);
      if (j->ok) takeRoots(std::move(j->out));
    }
    std::array<double, doc::kMathLetters> v{};
    std::array<bool, doc::kMathLetters> live{};
    for (size_t i = 0; i < letters_.size(); ++i) {
      const uint32_t l = letters_[i];
      if (l == setup_.letter) continue;  // (the plotted one: unread)
      const doc::Binding& b = values_[i];
      if (!b.device.valid()) continue;
      if (t.replaced(b)) {
        if (const float x = tail_.newest(i); std::isfinite(x)) {
          v[l] = x;
          live[l] = true;
          continue;
        }
      }
      v[l] = value(t, b);
    }
    // MX.20: the plotted letter's LEVEL — the operating point a circuit non-linear in it is linearised at (math_plot.h
    // "transfer"): live (cabled, the tap reading) its level on the tap (liveLevel), else its typed value.
    bool levelLive = false;
    if (xSlot_ >= 0 && setup_.mode == doc::MathPlotMode::Response) {  // (a static plot sweeps it: unread)
      const doc::Binding& b = values_[static_cast<size_t>(xSlot_)];
      double level = 0.0;
      if (b.device.valid()) {
        if (t.replaced(b) && liveLevel(level)) levelLive = true;
        else level = value(t, b);
      }
      v[setup_.letter] = level;
    }
    const double tol = value(t, tolerance_);
    const double os = std::exp2(std::round(std::clamp(value(t, oversample_), 0.0, 3.0)));
    const double rate = t.sampleRate();
    // MX.14: the view and the camera (view state by element id: kept across the panel's rebuilds)
    const int view = std::clamp(static_cast<int>(std::lround(t.viewValue(id(), "view", kViewZ))), 0, kViews - 1);
    const int32_t shownLen = static_cast<int32_t>(std::lround(t.viewValue(id(), "impulseLen", 0.0)));  // BR21.C
    if (!drag_) {
      az_ = static_cast<float>(t.viewValue(id(), "az", kAz0));
      el_ = static_cast<float>(t.viewValue(id(), "el", kEl0));
    }
    // MX.24: the static view's zoom (a field: the panel is rebuilt when the group's setting changes)
    const int32_t zoom = std::clamp(static_cast<int32_t>(std::lround(desc_.number(doc::kMathPlotZoomField, 0.0))), doc::kMathPlotZoomMin,
                                    doc::kMathPlotZoomMax);
    bool typed = !evaluated_ || tol != tol_ || rate != rate_ || os != os_ || view != view_ || zoom != zoom_ || shownLen != shownLen_,
         moved = false;
    shownLen_ = shownLen;
    zoom_ = zoom;
    view_ = view;
    cabledLetter_ = live;
    levelLive_ = levelLive;
    cabled_ = std::any_of(live.begin(), live.end(), [](bool b) { return b; }) || (levelLive && byLevel_);
    for (uint32_t l = 0; l < doc::kMathLetters; ++l) {
      if (v[l] == held_[l]) continue;
      if (l == setup_.letter && setup_.mode == doc::MathPlotMode::Response) {  // MX.20: the level (an affine H: unread)
        if (!byLevel_) continue;
        if (!levelLive) typed = true;
        else if (levelMoved(v[l])) moved = true;
        continue;
      }
      if (!live[l]) typed = true;
      else if (std::fabs(v[l] - held_[l]) > 1e-5 * std::max(1.0, std::fabs(v[l]))) moved = true;
    }
    const double now = clock();
    if (!typed) {
      if (!moved) return;
      // BR.Y: a moved cabled value is a new curve now (this poll) — but for an H whose roots are a background job: never
      // while that job runs (a restart per poll would never land one), and at most kLiveInterval apart.
      // MX.22: a simulated impulse response (heavy_) likewise at most kLiveInterval apart.
      const bool slow = hOrder_ > doc::kMathRootsInline;
      if ((slow && job_ != nullptr) || ((slow || heavy_) && now - evaluatedAt_ < kLiveInterval)) return;
    }
    held_ = v, tol_ = tol, rate_ = rate, os_ = os;
    if (expr_) expr_->rate = rate * os;  // MX.16: what sr / nyquist read (the module's rate)
    if (script_)
      for (doc::MathScriptLine& l : script_->lines) l.expr.rate = rate * os;
    evaluatedAt_ = now;
    evaluated_ = true;
    const auto t0 = std::chrono::steady_clock::now();
    evaluate();
    evalMicros_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
  }

  void evaluate() {
    ++evaluations_;
    cancelJob();
    rootLabels_.clear();
    pts_.clear();
    xRules_.clear();
    yRules_.clear();
    labels_.clear();
    xZero_.reset();
    yZero_.reset();
    label_.clear();
    curve_ = false;
    surface_ = false;
    phase_ = false;
    stems_ = false;
    bars_ = false;
    heavy_ = false;
    tracePts_.clear();
    hOrder_ = 0;
    poleP_.clear();
    zeroP_.clear();
    const Rect r = plot();
    if (zShown()) {
      evaluateZ();
      hOrder_ = tf_.order;
      return;
    }
    if (impulseShown()) {
      evaluateImpulse();
      return;
    }
    if (setup_.mode == doc::MathPlotMode::Static) {
      // MX.24: a FIXED view, ±R on both axes (R = 2^zoom): the curve moves in it, the view never follows the curve.
      const double R = range();
      doc::mathPlotStatic(*expr_, setup_, held_, tol_, kStaticPoints, raw_, R);
      const double lo = -R, hi = R;
      lo_ = lo, hi_ = hi;
      bool any = false;
      for (const doc::MathPlotPoint& q : raw_)
        if (std::isfinite(q.y)) {
          pts_.push_back({xOf(q.x), yOf(q.y)});
          any = true;
        }
      if (!any) {
        label_ = "no value";
        return;
      }
      curve_ = true;
      // x: rules at ±R / 2, 0 brighter; labels −R, 0, R and the letter.
      for (const double x : {-0.5 * R, 0.5 * R}) xRules_.push_back(xOf(x));
      xZero_ = xOf(0.0);
      const char name[2] = {static_cast<char>('A' + setup_.letter), 0};
      labels_.push_back({{r.x0 + 1.5f, r.y1 - 2.5f}, numLabel(-R), 0.0f});
      labels_.push_back({{xOf(0.0) + 1.5f, r.y1 - 2.5f}, "0", 0.0f});
      labels_.push_back({{r.x1 - 1.5f, r.y1 - 2.5f}, numLabel(R) + "  " + name, 1.0f});
      // y: nice rules, 0 brighter, each labelled at the left.
      const double step = niceStep(hi - lo);
      for (double y = std::ceil(lo / step) * step; y <= hi + 1e-12 * step; y += step) {
        if (std::fabs(y) < 1e-9 * step) continue;
        yRules_.push_back(yOf(y));
        if (yOf(y) < r.y1 - 8.0f && yOf(y) > r.y0 + 3.0f) labels_.push_back({{r.x0 + 1.5f, yOf(y) - 2.5f}, numLabel(y), 0.0f});
      }
      if (lo < 0.0 && hi > 0.0) yZero_ = yOf(0.0);
      return;
    }
    // Response.
    nyquist_ = rate_ * 0.5;
    if (hz_.size() != kResponsePoints || hzRate_ != rate_) {
      hz_.resize(kResponsePoints);
      for (uint32_t k = 0; k < kResponsePoints; ++k)
        hz_[k] = kLowHz * std::pow(nyquist_ / kLowHz, static_cast<double>(k) / (kResponsePoints - 1));
      hzRate_ = rate_;
    }
    db_.resize(kResponsePoints);
    rad_.resize(kResponsePoints);
    const doc::MathTransfer h = transfer();
    byLevel_ = h.kind != doc::MathZKind::Exact;  // MX.20: re-linearised when the level moves
    opLevel_ = h.level, opY_ = h.restY;
    const doc::MathResponse res = doc::mathPlotResponse(h, rate_ * os_, hz_, db_, rad_);
    hOrder_ = res.order;
    for (const double hz : {100.0, 1000.0, 10000.0})
      if (hz < nyquist_) {
        xRules_.push_back(xOf(hz));
        labels_.push_back({{xOf(hz), r.y1 - 2.5f}, hzLabel(hz), 0.5f});
      }
    if (res.kind == doc::MathResponseKind::Nonlinear || res.kind == doc::MathResponseKind::Unstable ||
        res.kind == doc::MathResponseKind::Runaway) {
      lo_ = -24.0, hi_ = 6.0;
      label_ = res.kind == doc::MathResponseKind::Nonlinear ? "nonlinear with memory: no single curve"
               : res.kind == doc::MathResponseKind::Runaway ? kRunawayText
                                                            : kUnstableText;
      return;
    }
    // MX.20: a non-linear H is the z-plane's linearisation (the same operating point), named at the top left.
    localTop_ = h.kind == doc::MathZKind::SmallSignal;
    if (localTop_) labels_.push_back({{r.x0 + 1.5f, r.y0 + 3.0f}, operatingText(h), 0.0f});
    if (res.kind == doc::MathResponseKind::Unchecked) {  // MX.15: the poles decide, off the UI thread
      tf_ = h;
      startJob();
      rootLabels_.push_back({{r.x1 - 1.5f, r.y0 + 14.0f}, "checking stability ...", 1.0f});  // (under the chips)
    }
    // MX.15: a long delay's response has more peaks than the plot has points (a comb of n: n / 2 across the band) — then
    // each point's column holds the min and the max of |H| over enough sub-samples (4 per peak, ≤ 64), drawn as a
    // zigzag between them (the band the peaks fill), instead of points that alias.
    std::vector<double>& colLo = colLo_;
    std::vector<double>& colHi = colHi_;
    colLo.resize(kResponsePoints), colHi.resize(kResponsePoints);
    uint32_t sub = 1;
    for (uint32_t k = 0; k + 1 < kResponsePoints; ++k)
      sub = std::max(sub, static_cast<uint32_t>(std::ceil(4.0 * (hz_[k + 1] - hz_[k]) * res.order / (rate_ * os_))));
    sub = std::min(sub, 64u);
    for (uint32_t k = 0; k < kResponsePoints; ++k) colLo[k] = colHi[k] = db_[k];
    if (sub > 1) {
      dense_.resize(static_cast<size_t>(kResponsePoints) * sub);
      for (uint32_t k = 0; k < kResponsePoints; ++k) {
        const double a = k == 0 ? hz_[0] : std::sqrt(hz_[k - 1] * hz_[k]);
        const double b = k + 1 == kResponsePoints ? hz_[k] : std::sqrt(hz_[k] * hz_[k + 1]);
        for (uint32_t j = 0; j < sub; ++j) dense_[k * sub + j] = a * std::pow(b / a, (j + 0.5) / sub);
      }
      denseDb_.resize(dense_.size());
      (void)doc::mathPlotResponse(h, rate_ * os_, dense_, denseDb_);
      for (uint32_t k = 0; k < kResponsePoints; ++k) {
        double lo = std::numeric_limits<double>::infinity(), hi = -lo;
        for (uint32_t j = 0; j < sub; ++j) lo = std::min(lo, denseDb_[k * sub + j]), hi = std::max(hi, denseDb_[k * sub + j]);
        colLo[k] = lo, colHi[k] = hi;
      }
    }
    double top = -std::numeric_limits<double>::infinity(), bottom = -top;
    for (uint32_t k = 0; k < kResponsePoints; ++k) {
      if (std::isfinite(colHi[k])) top = std::max(top, colHi[k]);
      if (std::isfinite(colLo[k])) bottom = std::min(bottom, colLo[k]);
    }
    if (!(top >= bottom)) top = 0.0, bottom = -24.0;  // (H = 0: x never reaches Out — the curve lies on the floor)
    // (MX.20: a local curve keeps 6 dB more headroom: its operating-point label's row at the top)
    double hi = std::ceil((top + 1.0) / 6.0) * 6.0 + (h.kind == doc::MathZKind::SmallSignal ? 6.0 : 0.0);
    double lo = std::floor((bottom - 1.0) / 6.0) * 6.0;
    lo = std::clamp(lo, hi - 96.0, hi - 24.0);
    lo_ = lo, hi_ = hi;
    for (uint32_t k = 0; k < kResponsePoints; ++k) {
      pts_.push_back({xOf(hz_[k]), yOf(std::isfinite(colHi[k]) ? colHi[k] : lo - 1e3)});
      if (colLo[k] != colHi[k]) pts_.push_back({xOf(hz_[k]), yOf(std::isfinite(colLo[k]) ? colLo[k] : lo - 1e3)});
    }
    curve_ = true;
    const double step = hi - lo > 48.0 ? 24.0 : hi - lo > 24.0 ? 12.0 : 6.0;
    for (double d = std::ceil(lo / step) * step; d <= hi + 1e-9; d += step) {
      if (std::fabs(d) < 1e-9) continue;
      yRules_.push_back(yOf(d));
      if (yOf(d) < r.y1 - 8.0f && yOf(d) > r.y0 + 3.0f) labels_.push_back({{r.x0 + 1.5f, yOf(d) - 2.5f}, numLabel(d) + " dB", 0.0f});
    }
    if (lo < 0.0 && hi > 0.0) yZero_ = yOf(0.0);
    if (sub == 1) evaluatePhase();
  }

  // BR.Y: the phase curve of the response just computed (rad_: arg H at hz_, −π … π, NaN where H is 0), in element units.
  // Unwrapped from the first point up (each step the nearest turn: the points are close enough while the curve is not
  // dense, `sub` 1 — under a quarter turn of pure delay between two); its axis in 90° steps, at least 180° tall. More
  // than 720° of travel (a long delay): the principal value instead, a new run at every wrap.
  void evaluatePhase() {
    constexpr double kDeg = 180.0 / std::numbers::pi;
    const Rect r = plot();
    phasePts_.clear();
    phaseRuns_.clear();
    phaseTicks_.clear();
    phaseLabels_.clear();
    deg_.resize(kResponsePoints);
    double prev = std::numeric_limits<double>::quiet_NaN(), lo = std::numeric_limits<double>::infinity(), hi = -lo;
    for (uint32_t k = 0; k < kResponsePoints; ++k) {
      double d = rad_[k] * kDeg;
      if (std::isfinite(d)) {
        if (std::isfinite(prev)) d -= 360.0 * std::round((d - prev) / 360.0);
        else if (d > 180.0 - 1e-6) d -= 360.0;  // (an inverting start reads −180, the lagging side)
        prev = d;
        lo = std::min(lo, d), hi = std::max(hi, d);
      }
      deg_[k] = d;
    }
    if (!(hi >= lo)) return;  // (H = 0 everywhere: no phase)
    phaseWrapped_ = hi - lo > 720.0;
    if (phaseWrapped_) {
      for (uint32_t k = 0; k < kResponsePoints; ++k)
        if (std::isfinite(deg_[k])) deg_[k] -= 360.0 * std::round(deg_[k] / 360.0);
      lo = -180.0, hi = 180.0;
    } else {
      lo = std::floor((lo + 1e-6) / 90.0) * 90.0, hi = std::ceil((hi - 1e-6) / 90.0) * 90.0;
      if (hi - lo < 180.0) {  // (a flat or small phase: 180° about it, 0 kept at the top for a lag)
        if (hi > 0.0 && lo >= 0.0) hi = lo + 180.0;
        else lo = hi - 180.0;
      }
      if (localTop_) hi += 90.0;  // (MX.20: the operating-point label's row at the top, as the magnitude's 6 dB)
    }
    phaseLo_ = lo, phaseHi_ = hi;
    auto yAt = [&](double d) { return r.y1 - static_cast<float>((d - lo) / (hi - lo)) * r.height(); };
    phaseRuns_.push_back(0);
    double last = std::numeric_limits<double>::quiet_NaN();
    for (uint32_t k = 0; k < kResponsePoints; ++k) {
      const double d = deg_[k];
      const bool gap = !std::isfinite(d) || (std::isfinite(last) && std::fabs(d - last) > 180.0);
      if (gap && phaseRuns_.back() != phasePts_.size()) phaseRuns_.push_back(phasePts_.size());
      if (std::isfinite(d)) phasePts_.push_back({xOf(hz_[k]), yAt(d)});
      last = d;
    }
    phaseRuns_.push_back(phasePts_.size());
    // The legend under the chips (top … bottom of the plot), a tick and a number at each step in between at the right.
    phaseLabels_.push_back({{r.x1 - 1.5f, r.y0 + 14.0f}, "phase " + numLabel(hi) + " ... " + numLabel(lo) + " deg", 1.0f});
    const double step = hi - lo > 360.0 ? 180.0 : 90.0;
    for (double d = lo + step; d < hi - 1e-6; d += step) {
      const float y = yAt(d);
      phaseTicks_.push_back(y);
      if (y > r.y0 + 22.0f && y < r.y1 - 8.0f) phaseLabels_.push_back({{r.x1 - 4.5f, y - 2.5f}, numLabel(d), 1.0f});
    }
    phase_ = true;
  }

  // ---- MX.22: the impulse response ----
  bool impulseShown() const noexcept { return setup_.mode == doc::MathPlotMode::Response && view_ == kViewImpulse; }

  // h[n] (doc::mathPlotImpulse: from H when the circuit is linear in x, else the circuit run at its operating point) over
  // its automatic length: stems up to kImpulseStems samples, else a curve (a min / max band per column when longer than
  // 2 × kImpulseColumns); x in samples (ticks) with the whole length in ms at the module's rate; y fitted with 0 in.
  void evaluateImpulse() {
    const Rect r = plot();
    const doc::MathTransfer h = transfer();
    if (script_) doc::mathPlotImpulse(*script_, setup_, held_, tol_, h, imp_);
    else doc::mathPlotImpulse(*expr_, setup_, held_, tol_, h, imp_);
    byLevel_ = h.kind != doc::MathZKind::Exact;  // MX.20: run again when the level moves (an affine H: never)
    opLevel_ = h.level;
    opY_ = imp_.kind == doc::MathImpulseKind::Local ? imp_.restY : h.restY;
    hOrder_ = h.order;
    heavy_ = imp_.steps > 0;
    using K = doc::MathImpulseKind;
    lo_ = -1.0, hi_ = 1.0;
    switch (imp_.kind) {
      case K::Unstable: label_ = h.kind == doc::MathZKind::Exact ? kUnstableText : "unstable at this level: the response grows"; return;
      case K::Runaway: label_ = kRunawayText; return;
      case K::Unsettled: label_ = "does not settle at this level: no impulse response"; return;
      case K::Nonlinear: label_ = "a step at this level: no small-signal impulse response"; return;
      case K::Exact: case K::Local: case K::Unchecked: break;
    }
    if (imp_.h.empty()) {
      label_ = "no impulse response";
      return;
    }
    // BR21.C: the window shown — the automatic length, or the wheel's (the first samples; a decayed response goes on as
    // its zeros past its length).
    shownH_.assign(imp_.h.begin(), imp_.h.end());
    if (shownLen_ > 0) shownH_.resize(imp_.decayed ? static_cast<size_t>(shownLen_) : std::min<size_t>(shownH_.size(), shownLen_), 0.0);
    const std::vector<double>& v = shownH_;
    const size_t n = v.size();
    const bool local = imp_.kind == K::Local;
    if (local) labels_.push_back({{r.x0 + 1.5f, r.y0 + 3.0f}, impulseText(imp_), 0.0f});
    if (imp_.kind == K::Unchecked) {  // MX.15's job decides (takeRoots: the curve goes when they say unstable)
      tf_ = h;
      startJob();
      rootLabels_.push_back({{r.x1 - 1.5f, r.y0 + 14.0f}, "checking stability ...", 1.0f});
    } else if (!imp_.decayed) {
      rootLabels_.push_back({{r.x1 - 1.5f, r.y0 + 14.0f}, "first " + std::to_string(n) + " samples: not died away", 1.0f});
    }
    stems_ = n <= kImpulseStems;
    // BR21.C: the traced waveform through the stems — the band-limited signal of these samples, Σ h[k] sinc(t − k) (zero
    // outside the window), kTracePerSample points per sample (on change only: n² · 8 ≤ 32768 terms).
    traceY_.clear();
    if (stems_ && n >= 2) {
      const size_t m = (n - 1) * kTracePerSample + 1;
      traceY_.resize(m);
      for (size_t j = 0; j < m; ++j) {
        const double tt = static_cast<double>(j) / kTracePerSample;
        double y = 0.0;
        for (size_t k = 0; k < n; ++k) {
          const double d = tt - static_cast<double>(k);
          y += v[k] * (std::fabs(d) < 1e-12 ? 1.0 : std::sin(std::numbers::pi * d) / (std::numbers::pi * d));
        }
        traceY_[j] = y;
      }
    }
    double lo = 0.0, hi = 0.0;
    for (const double x : v) lo = std::min(lo, x), hi = std::max(hi, x);
    for (const double x : traceY_) lo = std::min(lo, x), hi = std::max(hi, x);
    if (hi - lo <= 1e-12) hi = 1.0, lo = -1.0;  // (H = 0: the zero line)
    const double range = hi - lo, pad = 0.08 * range;
    hi += pad + (local ? 0.12 * range : 0.0);  // (the operating-point label's row at the top)
    lo -= pad + 0.1 * range;                  // (the time axis's labels' row at the bottom, under the zero line)
    lo_ = lo, hi_ = hi;
    // Sample n's x: stems centred in n equal cells, a curve from the left edge (0) to the right (n − 1).
    const double cells = stems_ ? static_cast<double>(n) : static_cast<double>(std::max<size_t>(n - 1, 1));
    auto xAt = [&](double i) { return r.x0 + static_cast<float>((stems_ ? i + 0.5 : i) / cells) * r.width(); };
    if (stems_ || n <= 2 * kImpulseColumns) {
      for (size_t i = 0; i < n; ++i) pts_.push_back({xAt(static_cast<double>(i)), yOf(v[i])});
    } else {  // BARS: each column a vertical bar over its samples' min … max (and the last sample before it: no gaps)
      bars_ = true;
      for (size_t c = 0; c < kImpulseColumns; ++c) {
        const size_t a = c * n / kImpulseColumns, b = std::max(a + 1, (c + 1) * n / kImpulseColumns);
        double mn = a > 0 ? v[a - 1] : v[a], mx = mn;
        for (size_t i = a; i < b; ++i) mn = std::min(mn, v[i]), mx = std::max(mx, v[i]);
        const float x = xAt(0.5 * static_cast<double>(a + b - 1)), y0 = yOf(mx), y1 = yOf(mn);
        pts_.push_back({x, y0});
        pts_.push_back({x, std::max(y1, y0 + 0.6f)});  // (a flat column: a short dash, still seen)
      }
    }
    for (size_t j = 0; j < traceY_.size(); ++j)
      tracePts_.push_back({xAt(static_cast<double>(j) / kTracePerSample), yOf(traceY_[j])});
    curve_ = true;
    stemBase_ = yOf(0.0);
    yZero_ = stemBase_;
    // y: nice rules, labelled at the left.
    const double step = niceStep(hi - lo);
    for (double y = std::ceil(lo / step) * step; y <= hi + 1e-12 * step; y += step) {
      if (std::fabs(y) < 1e-9 * step) continue;
      yRules_.push_back(yOf(y));
      if (yOf(y) < r.y1 - 8.0f && yOf(y) > r.y0 + (local ? 9.0f : 3.0f)) labels_.push_back({{r.x0 + 1.5f, yOf(y) - 2.5f}, numLabel(y), 0.0f});
    }
    // x: ticks at whole samples (1, 2 or 5 × 10^k), their counts under them; the length in samples and ms at the right.
    const double rate = rate_ * os_;
    char span[48];
    std::snprintf(span, sizeof span, "%zu smp = %.3g ms", n, 1000.0 * static_cast<double>(n) / std::max(rate, 1.0));
    labels_.push_back({{r.x1 - 1.5f, r.y1 - 2.5f}, span, 1.0f});
    const double xs = std::max(1.0, niceStep(static_cast<double>(n)));
    for (double i = xs; i < static_cast<double>(n) - 0.5; i += xs) {
      const float x = xAt(i);
      xRules_.push_back(x);
      if (x < r.x1 - 62.0f) labels_.push_back({{x, r.y1 - 2.5f}, numLabel(i), 0.5f});
    }
    labels_.push_back({{xAt(0.0) + (stems_ ? 0.0f : 1.5f), r.y1 - 2.5f}, "0", stems_ ? 0.5f : 0.0f});
  }

  // ---- MX.14: the z-plane ----
  bool zShown() const noexcept { return setup_.mode == doc::MathPlotMode::Response && view_ == kViewZ; }

  // |H| over the polar grid, its range, heights and shading; the poles and zeros (here, or a job's) — on change only.
  void evaluateZ() {
    using Cx = std::complex<double>;
    tf_ = transfer();
    byLevel_ = tf_.kind != doc::MathZKind::Exact;  // MX.20: re-linearised when the level moves
    opLevel_ = tf_.level, opY_ = tf_.restY;
    zp_ = {};
    zp_.kind = tf_.kind;
    zp_.order = tf_.order;
    camAz_ = std::numeric_limits<float>::quiet_NaN();  // (re-project at the next paint)
    recolour_ = true;
    poleW_.clear();
    zeroW_.clear();
    poleP_.clear();
    poleFloorP_.clear();
    zeroP_.clear();
    const Rect r = plot();
    labels_.push_back({{r.x0 + 1.5f, r.y0 + 3.0f}, "z-plane", 0.0f});
    switch (tf_.kind) {
      case doc::MathZKind::NoRest: label_ = "nonlinear, no rest point: no z-plane"; return;
      case doc::MathZKind::None: label_ = "no z-plane"; return;
      case doc::MathZKind::SmallSignal: labels_.push_back({{r.x0 + 1.5f, r.y0 + 10.0f}, operatingText(tf_), 0.0f}); break;
      case doc::MathZKind::Runaway:  // MX.20: no rest at this level — the poles where the loop comes closest to one
        labels_.push_back({{r.x0 + 1.5f, r.y0 + 10.0f}, kRunawayText, 0.0f});
        labels_.push_back({{r.x0 + 1.5f, r.y0 + 17.0f}, operatingText(tf_), 0.0f});
        break;
      case doc::MathZKind::Exact: break;
    }
    // The mesh: spokes enough for the order's angles (≥ 2 per pole of a comb), sized here (a paint allocates nothing).
    spokes_ = std::clamp(static_cast<int>(std::bit_ceil(std::max(2u * tf_.order, 1u))), kMinSpokes, kMaxSpokes);
    const size_t verts = static_cast<size_t>((kRings + 1) * spokes_), quads = static_cast<size_t>(kRings * spokes_);
    gx_.resize(verts), gy_.resize(verts), gt_.resize(verts), shade_.resize(verts), zdb_.resize(verts);
    gp_.resize(verts), depth_.resize(verts), cols_.resize(verts);
    qd_.resize(quads), order_.resize(quads), idx_.resize(quads * 6);
    for (size_t q = 0; q < quads; ++q) order_[q] = static_cast<uint32_t>(q);
    rimP_.resize(static_cast<size_t>(spokes_) + 1), unitP_.resize(rimP_.size()), traceP_.resize(rimP_.size());
    traceCols_.resize(rimP_.size()), traceBack_.resize(rimP_.size());
    if (spokeZ_.size() != static_cast<size_t>(spokes_)) {  // (BR.Y: the spokes' directions once per mesh size, not per evaluation)
      spokeZ_.resize(static_cast<size_t>(spokes_));
      for (int a = 0; a < spokes_; ++a) spokeZ_[static_cast<size_t>(a)] = std::polar(1.0, 2.0 * std::numbers::pi * a / spokes_);
    }
    // |H| in dB at every vertex (the transfer's sparse sums: cost ∝ terms, not order).
    for (int k = 0; k <= kRings; ++k)
      for (int a = 0; a < spokes_; ++a) {
        const size_t i = static_cast<size_t>(k * spokes_ + a);
        const Cx z = (kRim * k / kRings) * spokeZ_[static_cast<size_t>(a)];
        gx_[i] = static_cast<float>(z.real()), gy_[i] = static_cast<float>(z.imag());
        Cx nz, dz;
        tf_.at(z, nz, dz);
        const double n = std::abs(nz), d = std::abs(dz);
        zdb_[i] = d == 0.0 ? std::numeric_limits<double>::infinity() : n == 0.0 ? -std::numeric_limits<double>::infinity() : 20.0 * std::log10(n / d);
      }
    // The range: the 3rd … 97th percentile, widened to hold the unit circle's, in 6 dB steps, 12 … 60 dB (deeper: the relief
    // flattens into a slab with pits).
    std::vector<double>& fin = fin_;  // (BR.Y: kept: an evaluation per poll while a cabled value moves allocates nothing here)
    fin.clear();
    fin.reserve(verts);
    double cLo = std::numeric_limits<double>::infinity(), cHi = -cLo;
    for (size_t i = 0; i < zdb_.size(); ++i)
      if (std::isfinite(zdb_[i])) {
        fin.push_back(zdb_[i]);
        if (i / static_cast<size_t>(spokes_) == kUnitRing) cLo = std::min(cLo, zdb_[i]), cHi = std::max(cHi, zdb_[i]);
      }
    double lo = -24.0, hi = 0.0;
    if (!fin.empty()) {
      auto q = [&](double f) {
        const auto at = fin.begin() + static_cast<std::ptrdiff_t>(f * static_cast<double>(fin.size() - 1));
        std::nth_element(fin.begin(), at, fin.end());
        return *at;
      };
      lo = q(0.03), hi = q(0.97);
      if (cHi >= cLo) lo = std::min(lo, cLo - 1.0), hi = std::max(hi, cHi + 1.0);
      hi = std::ceil(hi / 6.0) * 6.0;
      lo = std::clamp(std::floor(lo / 6.0) * 6.0, hi - 60.0, hi - 12.0);
    }
    zLo_ = lo, zHi_ = hi;
    labels_.push_back({{r.x0 + 1.5f, r.y1 - 2.5f}, numLabel(lo) + " ... " + numLabel(hi) + " dB", 0.0f});
    for (size_t i = 0; i < zdb_.size(); ++i) gt_[i] = static_cast<float>(std::clamp((zdb_[i] - lo) / (hi - lo), 0.0, 1.0));  // (±inf clip)
    // Shading: a fixed key light on the height field's normal (radial × tangential), in world units.
    const float lx = -0.45f, ly = -0.55f, lz = 0.70f, ln = std::sqrt(lx * lx + ly * ly + lz * lz);
    for (int k = 0; k <= kRings; ++k)
      for (int a = 0; a < spokes_; ++a) {
        auto at = [&](int kk, int aa) { return static_cast<size_t>(std::clamp(kk, 0, kRings) * spokes_ + (aa + spokes_) % spokes_); };
        const int ka = std::max(k, 1);  // (the centre: the first ring's tangent)
        const size_t i = at(k, a), r0 = at(k - 1, a), r1 = at(k + 1, a);
        const size_t t0 = at(ka, a - 1), t1 = at(ka, a + 1);
        const float rx = gx_[r1] - gx_[r0], ry = gy_[r1] - gy_[r0], rz = (gt_[r1] - gt_[r0]) * kHeight;
        const float tx = gx_[t1] - gx_[t0], ty = gy_[t1] - gy_[t0], tz = (gt_[t1] - gt_[t0]) * kHeight;
        float nx = ry * tz - rz * ty, ny = rz * tx - rx * tz, nz = rx * ty - ry * tx;
        if (nz < 0.0f) nx = -nx, ny = -ny, nz = -nz;
        const float nn = std::sqrt(nx * nx + ny * ny + nz * nz);
        const float lit = nn > 0.0f ? std::max(0.0f, (nx * lx + ny * ly + nz * lz) / (nn * ln)) : lz / ln;
        shade_[i] = 0.42f + 0.58f * lit;
      }
    surface_ = true;
    // The roots: here up to kMathRootsInline, on the job up to kMathMaxRoots, else none.
    if (tf_.order <= doc::kMathRootsInline) {
      doc::MathZPlane z;
      (void)doc::mathPlotRoots(tf_, z);
      takeRoots(std::move(z));
    } else if (tf_.order <= doc::kMathMaxRoots) {
      startJob();
      rootLabels_.push_back({{r.x1 - 1.5f, r.y1 - 2.5f}, "computing poles ...", 1.0f});
    } else {
      rootLabels_.push_back({{r.x1 - 1.5f, r.y1 - 2.5f}, "order " + std::to_string(tf_.order) + ": too many poles to draw", 1.0f});
    }
  }

  // The roots found (here or by the job): the z-plane's markers and labels, or the response's stability.
  void takeRoots(doc::MathZPlane z) {
    using Cx = std::complex<double>;
    rootLabels_.clear();
    const Rect r = plot();
    if (!zShown()) {  // the response: its curve goes when they say unstable
      if (z.roots && z.unstable) {
        curve_ = false;
        phase_ = false;
        pts_.clear();
        label_ = kUnstableText;
      }
      return;
    }
    zp_ = std::move(z);
    poleW_.clear();
    zeroW_.clear();
    if (!zp_.roots) return;
    if (zp_.unstable && zp_.kind != doc::MathZKind::Runaway)  // (Runaway's own label says so)
      rootLabels_.push_back({{r.x0 + 1.5f, r.y0 + (zp_.kind == doc::MathZKind::SmallSignal ? 17.0f : 10.0f)}, "unstable", 0.0f});
    // The roots on the floor (those within the rim).
    int beyondP = 0, beyondZ = 0;
    for (const Cx p : zp_.poles) {
      if (std::abs(p) <= kRim) poleW_.push_back({static_cast<float>(p.real()), static_cast<float>(p.imag()), std::abs(p) >= 1.0 - 1e-12 ? 1.0f : 0.0f});
      else ++beyondP;
    }
    for (const Cx q : zp_.zeros) {
      if (std::abs(q) <= kRim) zeroW_.push_back({static_cast<float>(q.real()), static_cast<float>(q.imag()), 0.0f});
      else ++beyondZ;
    }
    poleP_.resize(poleW_.size());
    poleFloorP_.resize(poleW_.size());
    zeroP_.resize(zeroW_.size());
    // MX.15: markers shrink as roots crowd (a comb's ring of 100): 2.4 up to 16 roots, 1.2 from 64.
    const float crowd = static_cast<float>(std::max(zp_.poles.size(), zp_.zeros.size()));
    poleK_ = std::clamp(2.4f - 1.2f * (crowd - 16.0f) / 48.0f, 1.2f, 2.4f);
    if (beyondP + beyondZ > 0) {
      std::string t;
      if (beyondP > 0) t += std::to_string(beyondP) + (beyondP == 1 ? " pole" : " poles");
      if (beyondZ > 0) t += (t.empty() ? "" : ", ") + std::to_string(beyondZ) + (beyondZ == 1 ? " zero" : " zeros");
      rootLabels_.push_back({{r.x1 - 1.5f, r.y1 - 2.5f}, t + " beyond |z| 1.3", 1.0f});
    }
    camAz_ = std::numeric_limits<float>::quiet_NaN();  // (the markers placed at the next paint)
  }

  // MX.15: the roots of tf_ on the plot's worker (made at the first job); a running one is cancelled first.
  struct RootJob {
    std::atomic<bool> cancel{false}, done{false};
    bool ok = false;      // (written before `done`)
    doc::MathZPlane out;  // (… likewise)
  };
  void startJob() {
    cancelJob();
    if (!worker_) worker_ = std::make_unique<media::AnalysisWorker>();
    job_ = std::make_shared<RootJob>();
    ++jobs_;
    worker_->post([j = job_, t = tf_] {
      j->ok = doc::mathPlotRoots(t, j->out, &j->cancel);
      j->done.store(true, std::memory_order_release);
    });
  }
  void cancelJob() {
    if (job_ != nullptr) job_->cancel.store(true, std::memory_order_relaxed);
    job_.reset();
  }

  // The camera's projection of the cached grid, the quads sorted back to front (in place: no allocation).
  void project() {
    ++projections_;
    camAz_ = az_, camEl_ = el_;
    const Rect r = plot();
    const float a = az_ * std::numbers::pi_v<float> / 180.0f, e = el_ * std::numbers::pi_v<float> / 180.0f;
    Camera c;
    c.ca = std::cos(a), c.sa = std::sin(a), c.ce = std::cos(e), c.se = std::sin(e);
    // (the disc's footprint: ±rim across at every azimuth; up from −rim·sin el to rim·sin el + height·cos el)
    const float rim = static_cast<float>(kRim), top = rim * c.se + kHeight * c.ce, bottom = -rim * c.se;
    c.scale = std::min(r.width() / (2.0f * rim), (r.height() - 2.0f) / std::max(top - bottom, 1e-3f));
    c.ox = (r.x0 + r.x1) * 0.5f;
    c.oy = (r.y0 + r.y1) * 0.5f + (top + bottom) * 0.5f * c.scale;
    for (size_t i = 0; i < gp_.size(); ++i) gp_[i] = c.map(gx_[i], gy_[i], gt_[i] * kHeight, depth_[i]);
    const int S = spokes_;
    auto v = [S](int k, int s) { return static_cast<uint32_t>(k * S + (s % S)); };
    for (int k = 0; k < kRings; ++k)
      for (int s = 0; s < S; ++s)
        qd_[static_cast<size_t>(k * S + s)] =
            depth_[v(k, s)] + depth_[v(k, s + 1)] + depth_[v(k + 1, s)] + depth_[v(k + 1, s + 1)];
    std::sort(order_.begin(), order_.end(), [&](uint32_t x, uint32_t y) { return qd_[x] > qd_[y]; });
    size_t o = 0;
    for (const uint32_t q : order_) {
      const int k = static_cast<int>(q) / S, s = static_cast<int>(q) % S;
      const uint32_t a0 = v(k, s), a1 = v(k, s + 1), b0 = v(k + 1, s), b1 = v(k + 1, s + 1);
      idx_[o++] = a0, idx_[o++] = b0, idx_[o++] = b1;
      idx_[o++] = a0, idx_[o++] = b1, idx_[o++] = a1;
    }
    // The floor (rim, unit circle, axes), the trace on the unit ring, the roots.
    float d = 0.0f;
    for (int s = 0; s <= S; ++s) {
      const size_t i = v(kUnitRing, s);
      const float cx = gx_[i], cy = gy_[i];
      rimP_[static_cast<size_t>(s)] = c.map(cx * rim, cy * rim, 0.0f, d);
      unitP_[static_cast<size_t>(s)] = c.map(cx, cy, 0.0f, d);
      traceP_[static_cast<size_t>(s)] = gp_[i];
      traceBack_[static_cast<size_t>(s)] = depth_[i] > 0.0f ? 1 : 0;
    }
    axes_[0] = c.map(-rim, 0.0f, 0.0f, d), axes_[1] = c.map(rim, 0.0f, 0.0f, d);
    axes_[2] = c.map(0.0f, -rim, 0.0f, d), axes_[3] = c.map(0.0f, rim, 0.0f, d);
    for (size_t i = 0; i < poleW_.size(); ++i) {  // (a pole on its peak — the range's top — its shadow on the floor)
      poleP_[i] = c.map(poleW_[i][0], poleW_[i][1], kHeight, d);
      poleFloorP_[i] = c.map(poleW_[i][0], poleW_[i][1], 0.0f, d);
    }
    for (size_t i = 0; i < zeroW_.size(); ++i) zeroP_[i] = c.map(zeroW_[i][0], zeroW_[i][1], 0.0f, d);
  }

  void paintZ(ui::FacePainter& p, const ui::Theme& th) {
    const Rect r = plot();
    for (const Label& l : labels_) p.textAligned(l.at, l.text, kLabelPx, th.device.displayText, l.align);
    for (const Label& l : rootLabels_)
      p.textAligned(l.at, l.text, kLabelPx, l.text == "unstable" ? th.accent.arm : th.device.displayText, l.align);
    if (!surface_) {
      if (!label_.empty()) p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}, label_, 7.0f, th.device.displayText);
      return;
    }
    if (!(camAz_ == az_ && camEl_ == el_)) {
      const auto t0 = std::chrono::steady_clock::now();
      project();
      projectMicros_ = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    }
    if (const uint64_t key = (static_cast<uint64_t>(th.device.display) << 32) | th.face.signal; recolour_ || key != colourKey_) {
      // Height tint: deep (the display toward the signal colour) → the signal colour → near white; lit.
      const Rgba c0 = ui::lerp(th.device.display, th.face.signal, 0.22f), c1 = th.face.signal, c2 = ui::lerp(th.face.signal, ui::rgba(255, 255, 255), 0.75f);
      for (size_t i = 0; i < cols_.size(); ++i) {
        const float t = gt_[i];
        const Rgba c = t < 0.5f ? ui::lerp(c0, c1, t * 2.0f) : ui::lerp(c1, c2, (t - 0.5f) * 2.0f);
        cols_[i] = ui::withAlpha(ui::scaleRgb(c, shade_[i]), 238);
      }
      recolour_ = false;
      colourKey_ = key;
    }
    // Floor under the mesh: the rim, the axes, the unit circle.
    p.polyline(rimP_, 0.6f, th.device.displayGrid);
    p.line(axes_[0], axes_[1], 0.6f, th.device.displayGridMajor);
    p.line(axes_[2], axes_[3], 0.6f, th.device.displayGridMajor);
    p.polyline(unitP_, 0.8f, th.device.displayGridMajor);
    for (size_t i = 0; i < poleP_.size(); ++i) {  // (each pole's shadow and the stalk up to its peak: under the mesh)
      p.line(poleFloorP_[i], poleP_[i], 0.6f, th.device.displayGridMajor);
      p.disc(poleFloorP_[i], 1.0f, th.device.displayGridMajor);
    }
    p.mesh(gp_, cols_, idx_);
    // The unit circle on the surface: the magnitude response wrapped round (the far half dimmer).
    const Rgba c = th.device.curve;
    for (size_t s = 0; s < traceP_.size(); ++s) traceCols_[s] = traceBack_[s] != 0 ? ui::mulAlpha(c, 0.55f) : c;
    p.polyline(traceP_, 3.2f, ui::mulAlpha(c, 0.12f));
    p.polylineCols(traceP_, traceCols_, 1.3f);
    // Zeros ○ where the surface meets the floor, poles × on their peaks (their shadows on the floor below), drawn over
    // the mesh so they are always seen, dark-edged for contrast on the bright top.
    const Rgba edge = ui::withAlpha(th.device.display, 220), ink = ui::rgba(255, 255, 255, 240);
    for (const Vec2 z : zeroP_) {
      p.ring(z, poleK_, 2.2f * poleK_ / 2.4f, edge);
      p.ring(z, poleK_, 1.0f, ink);
    }
    for (size_t i = 0; i < poleP_.size(); ++i) {
      const Vec2 q = poleP_[i];
      const Rgba col = poleW_[i][2] > 0.5f ? th.accent.arm : ink;
      const float k = poleK_;
      for (const float w : {2.4f, 1.1f}) {
        p.line({q.x - k, q.y - k}, {q.x + k, q.y + k}, w, w > 2.0f ? edge : col);
        p.line({q.x - k, q.y + k}, {q.x + k, q.y - k}, w, w > 2.0f ? edge : col);
      }
    }
  }

  // ---- MX.24: the static view's zoom ----
  double range() const noexcept { return std::exp2(static_cast<double>(zoom_)); }
  // `−` `+` `±R` at the top left (their rects kept for the hit test): 0 out, 1 in, 2 back to ±1; −1: none.
  int zoomChipAt(Vec2 l) const noexcept {
    for (int c = 0; c < 3; ++c)
      if (inside(zoomChip_[c], l)) return c;
    return -1;
  }
  void paintZoomChips(ui::FacePainter& p, const ui::Theme& th) {
    const Rect r = plot();
    const std::string reset = "\xC2\xB1" + numLabel(range());  // ±R
    const std::string_view text[3] = {"\xE2\x88\x92", "+", reset};
    float x = r.x0 + 1.0f;
    for (int c = 0; c < 3; ++c) {
      const float w = std::max(kChipH, p.textWidth(text[c], kChipPx) + 6.0f);
      zoomChip_[c] = {x, r.y0 + 1.0f, x + w, r.y0 + 1.0f + kChipH};
      x += w + 2.0f;
    }
    for (int c = 0; c < 3; ++c) {
      const Rect& k = zoomChip_[c];
      const bool on = c == 2 && zoom_ != 0;  // (zoomed: the reset is lit)
      p.roundedRect(k, 2.0f, on ? ui::mulAlpha(th.device.curve, 0.22f) : ui::withAlpha(th.device.display, 200));
      p.textAligned({(k.x0 + k.x1) * 0.5f, (k.y0 + k.y1) * 0.5f}, text[c], kChipPx, on ? th.device.curve : th.device.displayText, 0.5f);
    }
  }

  // `Response | Impulse | z-plane` at the top right (their rects kept for the hit test).
  void paintChips(ui::FacePainter& p, const ui::Theme& th) {
    const Rect r = plot();
    float x = r.x1 - 1.0f;
    for (int k = kViews - 1; k >= 0; --k) {
      const int c = kChipOrder[k];
      const float w = p.textWidth(kChipText[c], kChipPx) + 6.0f;
      chip_[c] = {x - w, r.y0 + 1.0f, x, r.y0 + 1.0f + kChipH};
      x -= w + 2.0f;
    }
    const int on = view_;
    for (int c = 0; c < kViews; ++c) {
      const Rect& k = chip_[c];
      p.roundedRect(k, 2.0f, c == on ? ui::mulAlpha(th.device.curve, 0.22f) : ui::withAlpha(th.device.display, 200));
      p.textAligned({(k.x0 + k.x1) * 0.5f, (k.y0 + k.y1) * 0.5f}, kChipText[c], kChipPx, c == on ? th.device.curve : th.device.displayText, 0.5f);
    }
  }

  std::optional<doc::MathExpr> expr_;
  std::optional<doc::MathScript> script_;  // MX.17: a program that is no single expression (then expr_ is empty)
  // H at the held values: the equation's, or the program's.
  doc::MathTransfer transfer() const {
    return script_ ? doc::mathPlotTransfer(*script_, setup_, held_, tol_) : doc::mathPlotTransfer(*expr_, setup_, held_, tol_);
  }
  doc::MathPlotSetup setup_;
  std::vector<uint32_t> letters_;  // the face's letters, in row (slot) order
  doc::PanelElement twin_;
  bool traces_ = false;
  int xSlot_ = -1, outSlot_ = 0;   // the plotted letter's and Out's slots of the tap
  std::vector<doc::Binding> values_;  // each letter's typed value (Control), in `letters_` order
  doc::Binding tolerance_, oversample_;
  TraceTail tail_;
  PaintProbe probe_;
  // The values the curve was computed at.
  std::array<double, doc::kMathLetters> held_{};
  double tol_ = 0.0, rate_ = 0.0, os_ = 1.0, evaluatedAt_ = -1e9;
  bool evaluated_ = false;
  uint64_t evaluations_ = 0;
  // The curve and its axes (element units), from the last evaluation.
  std::vector<doc::MathPlotPoint> raw_;
  std::vector<double> hz_, db_, dense_, denseDb_;  // (dense: MX.15's sub-samples of a many-peaked response)
  std::vector<double> colLo_, colHi_, fin_;        // (scratch of an evaluation, kept)
  std::vector<std::complex<double>> spokeZ_;       // the mesh's spoke directions (unit z), by spoke
  // BR.Y: the response's phase (element units; runs: [phaseRuns_[i], phaseRuns_[i + 1]) of phasePts_ is one polyline).
  std::vector<double> rad_, deg_;
  std::vector<Vec2> phasePts_;
  std::vector<size_t> phaseRuns_;
  std::vector<float> phaseTicks_;
  std::vector<Label> phaseLabels_;
  double phaseLo_ = -180.0, phaseHi_ = 0.0;
  bool phase_ = false, phaseWrapped_ = false;
  uint32_t hOrder_ = 0;  // H's order at the last evaluation (a cabled value's cadence: refresh)
  // MX.16: display-rate updates (update()): the target of the last paint, which letters a cable holds now.
  PanelTarget* target_ = nullptr;
  std::array<bool, doc::kMathLetters> cabledLetter_{};
  bool cabled_ = false;
  // MX.20: the plotted letter's level is live (the tap's); the last H depends on it (an affine one, Exact, does not).
  bool levelLive_ = false, byLevel_ = false;
  double opLevel_ = 0.0, opY_ = 0.0;
  bool localTop_ = false;  // MX.20: the response is local — its label's row kept free at the top (both scales)  // (the last H's operating point: the tests')
  uint64_t frameUpdates_ = 0;  // frame ticks that found a moved cabled value (the tests')
  double evalMicros_ = 0.0, projectMicros_ = 0.0;  // the last evaluation's / projection's wall time (reported by the tests)
  double hzRate_ = 0.0, nyquist_ = 24000.0;
  std::vector<Vec2> pts_;
  std::vector<float> xRules_, yRules_;
  std::optional<float> xZero_, yZero_;
  std::vector<Label> labels_;
  std::string label_;
  double lo_ = -1.0, hi_ = 1.0;
  bool curve_ = false;
  // MX.22: the impulse response — h (kept: an evaluation reuses its storage), drawn as stems from stemBase_ (the zero
  // line) or as pts_; heavy_: it was simulated (a cabled value's re-run at most kLiveInterval apart, not per frame).
  doc::MathImpulse imp_;
  bool stems_ = false, bars_ = false, heavy_ = false;
  float stemBase_ = 0.0f;
  // BR21.C: the window the wheel set (0: automatic), what it shows, and the traced waveform through the stems.
  int32_t shownLen_ = 0;
  std::vector<double> shownH_, traceY_;
  std::vector<Vec2> tracePts_;
  // MX.14: the z-plane — the view, the camera, the cached grid (sized once) and its projection.
  int view_ = kViewZ;  // MX.14 / MX.22: the view shown (kViewResponse, kViewZ, kViewImpulse)
  bool drag_ = false, surface_ = false, recolour_ = true;
  Vec2 from_{};
  float az_ = kAz0, el_ = kEl0, az0_ = 0.0f, el0_ = 0.0f;
  float camAz_ = std::numeric_limits<float>::quiet_NaN(), camEl_ = 0.0f;
  uint64_t projections_ = 0, colourKey_ = 0;
  doc::MathTransfer tf_;  // MX.15: H from the expression (the roots' job takes a copy)
  doc::MathZPlane zp_;
  double zLo_ = 0.0, zHi_ = 0.0;
  int spokes_ = kMinSpokes;
  float poleK_ = 2.4f;  // the root markers' half size (element units)
  std::vector<Label> rootLabels_;  // what the roots say (unstable, beyond the rim, computing …): replaced when they land
  std::shared_ptr<RootJob> job_;   // the running root job (null: none)
  std::unique_ptr<media::AnalysisWorker> worker_;  // (a job holds its own copies: it reads nothing of the element)
  uint64_t jobs_ = 0;
  std::vector<float> gx_, gy_, gt_, shade_, depth_, qd_;  // by vertex (gt_: height 0 … 1); qd_ by quad: its depth
  std::vector<double> zdb_;
  std::vector<Vec2> gp_;
  std::vector<Rgba> cols_;
  std::vector<uint32_t> order_, idx_;  // quads back to front; their triangles
  std::vector<Vec2> rimP_, unitP_, traceP_;  // (spokes_ + 1 each)
  std::vector<Rgba> traceCols_;
  std::vector<char> traceBack_;
  std::array<Vec2, 4> axes_{};
  std::vector<std::array<float, 3>> poleW_, zeroW_;  // x, y on the floor; poles: 1 = on / outside the unit circle
  std::vector<Vec2> poleP_, poleFloorP_, zeroP_;
  std::array<Rect, kViews> chip_{};  // by view index
  std::array<Rect, 3> zoomChip_{};   // MX.24: − + ±R
  int32_t zoom_ = 0;                 // MX.24: the static view is ±2^zoom_ (the element's kMathPlotZoomField)
  bool dot_ = false;
  Vec2 dotAt_{};
};

std::unique_ptr<Element> makeMathPlot(const doc::PanelElement& d) { return std::make_unique<MathPlot>(d); }

}  // namespace

void registerMathPlotElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                         float, float, ElementFactory)) {
  reg(doc::kMathPlotKind, "Function Plot", kStyle, kSlots, 284, doc::kMathPlotH, &makeMathPlot);
}

namespace test {
std::optional<MathPlotState> mathPlotState(const Element& e) {
  const auto* m = dynamic_cast<const MathPlot*>(&e);
  if (m == nullptr) return std::nullopt;
  return m->state();
}
bool mathPlotWaitRoots(const Element& e) {
  auto* m = dynamic_cast<const MathPlot*>(&e);
  if (m == nullptr) return false;
  const_cast<MathPlot*>(m)->waitRoots();  // (test access: blocks on the worker, changes nothing it draws)
  return true;
}
}  // namespace test

}  // namespace pq::views::panel
