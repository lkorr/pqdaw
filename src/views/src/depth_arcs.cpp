#include "pq/views/depth_arcs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <unordered_map>

#include "pq/document/edit_devices.h"
#include "pq/document/lower.h"
#include "pq/document/meta.h"
#include "pq/document/wire_depth.h"
#include "pq/meta/registry.h"
#include "pq/ui/controls.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/view_context.h"

namespace pq::views {

// ---- MD.2: the document's side of the gestures ----------------------------------------------------------------------

void DepthEditor::begin() {
  if (!gesture_ && !ctx_.store().inGesture()) gesture_ = ctx_.store().beginGesture("Modulation Depth").ok();
}
void DepthEditor::set(doc::WireId wire, double depth) {
  const doc::Snapshot& s = ctx_.doc();
  if (!s) return;
  if (const doc::Wire* w = doc::findWire(*s, wire); w != nullptr && w->raw()) {  // BR22.C: the drag makes it a Depth cable
    if (auto law = doc::ops::setWireLaw(*s, wire, doc::WireLaw::Depth); law && !law->empty()) (void)ctx_.store().dispatch(law->command);
  }
  auto e = doc::ops::setWireAmount(*ctx_.doc(), wire, depth);
  if (!e) {
    ctx_.setStatus(e.error().message);
    return;
  }
  if (!e->empty()) (void)ctx_.store().dispatch(e->command);
  ctx_.setLastDepthWire(wire);  // MD.3: drawn on top of the control's other rings from now on
  if (const doc::Wire* w = doc::findWire(*ctx_.doc(), wire)) ctx_.setStatus(depthText(*ctx_.doc(), *w));
}
void DepthEditor::end() {
  if (gesture_ && ctx_.store().inGesture()) (void)ctx_.store().commitGesture();
  gesture_ = false;
}
void DepthEditor::cancel() {
  if (gesture_ && ctx_.store().inGesture()) (void)ctx_.store().cancelGesture();
  gesture_ = false;
}
void DepthEditor::togglePolarity(doc::WireId wire) {
  const doc::Snapshot& s = ctx_.doc();
  const doc::Wire* w = s ? doc::findWire(*s, wire) : nullptr;
  if (w == nullptr) return;
  auto e = w->raw() ? doc::ops::setWireLaw(*s, wire, doc::WireLaw::Depth) : doc::ops::setWirePolarity(*s, wire, !w->bipolar);
  if (!e) {
    ctx_.setStatus(e.error().message);
    return;
  }
  if (!e->empty()) (void)ctx_.store().dispatch(e->command);
  ctx_.setLastDepthWire(wire);
  if (const doc::Wire* x = doc::findWire(*ctx_.doc(), wire)) ctx_.setStatus(depthText(*ctx_.doc(), *x));
}
void DepthEditor::reset(doc::WireId wire) {
  const doc::Snapshot& s = ctx_.doc();
  const doc::Wire* w = s ? doc::findWire(*s, wire) : nullptr;
  if (w == nullptr) return;
  auto e = w->raw() ? doc::ops::setWireLaw(*s, wire, doc::WireLaw::Depth) : doc::ops::setWireAmount(*s, wire, doc::kDefaultWireAmount);
  if (!e) {
    ctx_.setStatus(e.error().message);
    return;
  }
  if (!e->empty()) (void)ctx_.store().dispatch(e->command);
  ctx_.setLastDepthWire(wire);
  if (const doc::Wire* x = doc::findWire(*ctx_.doc(), wire)) ctx_.setStatus(depthText(*ctx_.doc(), *x));
}
std::string DepthEditor::help(doc::WireId wire) const {
  const doc::Snapshot& s = ctx_.doc();
  const doc::Wire* w = s ? doc::findWire(*s, wire) : nullptr;
  return w != nullptr ? depthText(*s, *w) : std::string();
}

// ---- MD.2: the shared drawer and gesture ------------------------------------------------------------------------------

namespace {
constexpr float kTau = 2.0f * std::numbers::pi_v<float>;
float len(ui::Vec2 v) noexcept { return std::sqrt(v.x * v.x + v.y * v.y); }
float dot(ui::Vec2 a, ui::Vec2 b) noexcept { return a.x * b.x + a.y * b.y; }
ui::Vec2 polarAt(ui::Vec2 c, float r, float a) noexcept { return {c.x + r * std::cos(a), c.y + r * std::sin(a)}; }
}  // namespace

DepthTrack DepthTrack::rotary(ui::Vec2 c, float r0, float a0, float sweep, float dragPx, float scale) noexcept {
  DepthTrack t;
  t.kind = Kind::Rotary;
  t.c = c;
  t.r0 = r0;
  t.a0 = a0;
  t.sweep = sweep;
  t.dragPx = dragPx;
  t.scale = scale;
  t.step = 2.75f * scale;
  return t;
}

DepthTrack DepthTrack::linear(ui::Vec2 p0, ui::Vec2 p1, ui::Vec2 side, float off0, float dragPx, float scale) noexcept {
  DepthTrack t;
  t.kind = Kind::Linear;
  t.p0 = p0;
  t.p1 = p1;
  const float sl = len(side);
  t.side = sl > 0.0f ? ui::Vec2{side.x / sl, side.y / sl} : ui::Vec2{0.0f, 1.0f};
  t.off0 = off0;
  t.scale = scale;
  t.step = 2.75f * scale;
  const ui::Vec2 d{p1.x - p0.x, p1.y - p0.y};
  const float l = len(d);
  t.dragDir = l > 0.0f ? ui::Vec2{d.x / l, d.y / l} : ui::Vec2{0.0f, -1.0f};
  t.dragUnits = l;
  t.dragPx = dragPx;
  return t;
}

DepthTrack& DepthTrack::clipTo(const ui::Rect& r) noexcept {
  // Each axis the line moves along: the positions inside [lo, hi] of that axis.
  auto clip = [&](float a0, float a1, float lo, float hi) {
    if (std::fabs(a1 - a0) < 1e-6f) return;
    float u = (lo - a0) / (a1 - a0), v = (hi - a0) / (a1 - a0);
    if (u > v) std::swap(u, v);
    shownLo = std::max(shownLo, u);
    shownHi = std::min(shownHi, v);
  };
  clip(p0.x, p1.x, r.x0, r.x1);
  clip(p0.y, p1.y, r.y0, r.y1);
  return *this;
}

ui::Vec2 DepthTrack::at(float t, size_t i) const noexcept {
  const float o = off0 + step * static_cast<float>(i);
  return {p0.x + (p1.x - p0.x) * t + side.x * o, p0.y + (p1.y - p0.y) * t + side.y * o};
}

// ---- MD.4: the generic track, stepped arcs ----------------------------------------------------------------------------

DepthTrack& DepthTrack::translate(ui::Vec2 d) noexcept {
  c = {c.x + d.x, c.y + d.y};
  p0 = {p0.x + d.x, p0.y + d.y};
  p1 = {p1.x + d.x, p1.y + d.y};
  return *this;
}

DepthTrack& DepthTrack::outward(float by) noexcept {
  if (kind == Kind::Rotary) r0 += by;
  else off0 += by;
  return *this;
}

ui::Rect DepthTrack::bounds(size_t count) const noexcept {
  const float reach = step * static_cast<float>(count > 0 ? count - 1 : 0) + 4.0f * scale;  // (the handle's radius)
  if (kind == Kind::Rotary) {
    const float r = r0 + reach;
    return {c.x - r, c.y - r, c.x + r, c.y + r};
  }
  const ui::Vec2 a = at(shownLo, 0), b = at(shownHi, 0);
  const float o = reach + 2.0f * scale;
  return {std::min(a.x, b.x) - o, std::min(a.y, b.y) - o, std::max(a.x, b.x) + o, std::max(a.y, b.y) + o};
}

DepthTrack genericDepthTrack(const ui::Rect& r) noexcept {
  const float w = std::max(r.x1 - r.x0, 1e-3f), h = std::max(r.y1 - r.y0, 1e-3f);
  constexpr float kGap = 2.5f, kSquare = 1.6f, kKnobDragPx = 200.0f, kBandDragPx = 150.0f;
  if (std::max(w, h) <= kSquare * std::min(w, h)) {
    // a knob's sweep: 270° from the lower left, clockwise (y down), round the control's circumscribed circle
    constexpr float kSweep = 1.5f * std::numbers::pi_v<float>;
    const float a0 = 0.5f * std::numbers::pi_v<float> + (2.0f * std::numbers::pi_v<float> - kSweep) * 0.5f;
    return DepthTrack::rotary({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}, 0.5f * std::hypot(w, h) + kGap, a0, kSweep, kKnobDragPx);
  }
  if (w > h) return DepthTrack::linear({r.x0, r.y1}, {r.x1, r.y1}, {0.0f, 1.0f}, kGap, kBandDragPx);
  return DepthTrack::linear({r.x1, r.y1}, {r.x1, r.y0}, {1.0f, 0.0f}, kGap, kBandDragPx);
}

void snapDepthArcs(std::span<DepthArc> arcs, int32_t steps) noexcept {
  if (steps < 2) return;
  const float n = static_cast<float>(steps - 1);
  auto snap = [n](float x) { return std::round(std::clamp(x, 0.0f, 1.0f) * n) / n; };
  for (DepthArc& a : arcs) {
    a.lo = snap(a.lo);
    a.hi = snap(a.hi);
    a.end = snap(a.end);
  }
}

void paintDepthArcs(ui::FacePainter& p, const DepthTrack& t, std::span<const DepthArc> arcs, ui::Rgba body, bool hot, DepthLive live) {
  const float s = t.scale;
  const bool zoomed = t.viewLo > 0.0f || t.viewHi < 1.0f;  // BR22.E: knob positions → places on the shown part
  auto place = [&](float x) { return std::clamp((x - t.viewLo) / std::max(t.viewHi - t.viewLo, 1e-6f), 0.0f, 1.0f); };
  if (zoomed && live.hi >= live.lo) live = {place(live.lo), place(live.hi)};
  for (size_t i = 0; i < arcs.size(); ++i) {
    DepthArc a = arcs[i];
    if (zoomed) {
      a.overLo = a.overLo || std::min(a.lo, a.hi) < t.viewLo;
      a.overHi = a.overHi || std::max(a.lo, a.hi) > t.viewHi;
      a.lo = place(a.lo), a.hi = place(a.hi), a.end = place(a.end);
    }
    const bool lit = a.focused || hot;  // MD.3: idle rings thin and quiet; the focus or the pointer lights them
    const bool handle = a.focused || (hot && i + 1 == arcs.size());
    const float w = (lit ? 2.4f : 1.4f) * s;  // MD.5: idle against lit told apart at a glance (they were 1.5 / 2.2)
    // BR22.C: faint at rest, never gone — a depth of 0 or a Raw cable is only its track and handle.
    const ui::Rgba col = ui::withAlpha(a.colour, lit ? 245 : 160);
    const ui::Rgba travel = ui::withAlpha(a.colour, lit ? 110 : 80);
    // The depth handle at knob + depth; MD.5: a small one on every arc (what a press grabs), the big ringed one lit.
    const float hr = handle ? w * 0.5f + 1.3f * s : w * 0.5f + 1.0f * s;
    const bool swept = i + 1 == arcs.size() && live.hi >= live.lo;  // MD.5: the live range, on the outermost arc
    const ui::Rgba bright = ui::lerp(ui::withAlpha(a.colour, 255), ui::rgba(255, 255, 255), 0.6f);
    const float tick = w * 0.5f + 1.6f * s;  // MD.5: half the length of an overflow tick across the arc
    if (t.kind == DepthTrack::Kind::Rotary) {
      auto ang = [&](float x) { return t.a0 + t.sweep * std::clamp(x, 0.0f, 1.0f); };
      const float r = t.r0 + t.step * static_cast<float>(i);
      // the arc's track: the whole travel, faint
      p.arc(t.c, r, std::min(t.a0, t.a0 + t.sweep), std::max(t.a0, t.a0 + t.sweep), 1.0f * s, travel);
      const float m0 = std::min(ang(a.lo), ang(a.hi)), m1 = std::max(ang(a.lo), ang(a.hi));
      if (m1 - m0 > 1e-4f) p.arc(t.c, r, m0, m1, w, col, ui::LineCap::Round);
      if (swept) {
        const float l0 = std::min(ang(live.lo), ang(live.hi)), l1 = std::max(ang(live.lo), ang(live.hi));
        if (l1 - l0 > 1e-4f) p.arc(t.c, r, l0, l1, w, bright, ui::LineCap::Round);
        else p.disc(polarAt(t.c, r, l0), w * 0.5f, bright);
      }
      for (const bool hi : {false, true})
        if (hi ? a.overHi : a.overLo) {
          const float e = ang(hi ? 1.0f : 0.0f);
          p.line(polarAt(t.c, r - tick, e), polarAt(t.c, r + tick, e), 1.0f * s, col);
        }
      p.disc(polarAt(t.c, r, ang(a.end)), hr, col);
      if (a.raw) p.disc(polarAt(t.c, r, ang(a.end)), hr * 0.5f, body);  // (hollow)
      if (handle) p.ring(polarAt(t.c, r, ang(a.end)), hr, 0.75f * s, body);
      continue;
    }
    const float lo = std::clamp(a.lo, t.shownLo, t.shownHi), hi = std::clamp(a.hi, t.shownLo, t.shownHi);
    p.line(t.at(t.shownLo, i), t.at(t.shownHi, i), 1.0f * s, travel);
    if (hi - lo > 1e-4f) {
      const ui::Vec2 pts[2] = {t.at(lo, i), t.at(hi, i)};
      p.line(pts[0], pts[1], w, col);
      for (const ui::Vec2 q : pts) p.disc(q, w * 0.5f, col);  // (round ends, as the rotary arcs have)
    }
    if (swept) {
      const float l0 = std::clamp(live.lo, t.shownLo, t.shownHi), l1 = std::clamp(live.hi, t.shownLo, t.shownHi);
      if (l1 - l0 > 1e-4f) p.line(t.at(l0, i), t.at(l1, i), w, bright);
      else p.disc(t.at(l0, i), w * 0.5f, bright);
    }
    for (const bool top : {false, true})
      if (const float e = top ? 1.0f : 0.0f; (top ? a.overHi : a.overLo) && e >= t.shownLo && e <= t.shownHi) {
        const ui::Vec2 q = t.at(e, i);
        p.line({q.x - t.side.x * tick, q.y - t.side.y * tick}, {q.x + t.side.x * tick, q.y + t.side.y * tick}, 1.0f * s, col);
      }
    if (a.end >= t.shownLo && a.end <= t.shownHi) {
      p.disc(t.at(a.end, i), hr, col);
      if (a.raw) p.disc(t.at(a.end, i), hr * 0.5f, body);
      if (handle) p.ring(t.at(a.end, i), hr, 0.75f * s, body);
    }
  }
}

std::optional<size_t> depthArcAt(const DepthTrack& t, ui::Vec2 l, size_t count, float pxPerUnit) noexcept {
  if (count == 0) return std::nullopt;
  const float s = t.scale;
  float d = 0.0f;  // across the track: past the first arc's radius, or beside the line past the first band
  if (t.kind == DepthTrack::Kind::Rotary) {
    const ui::Vec2 v{l.x - t.c.x, l.y - t.c.y};
    const float r = len(v);
    if (std::fabs(t.sweep) < kTau - 0.01f && r > 0.0f) {  // a partial circle: only along its travel (a little past)
      float ang = (std::atan2(v.y, v.x) - t.a0) * (t.sweep < 0.0f ? -1.0f : 1.0f);
      ang = std::fmod(std::fmod(ang, kTau) + kTau, kTau);
      const float margin = 0.12f, sw = std::fabs(t.sweep);
      if (ang > sw + margin && ang < kTau - margin) return std::nullopt;
    }
    d = r - t.r0;
  } else {
    const ui::Vec2 dir{t.p1.x - t.p0.x, t.p1.y - t.p0.y};
    const float l2 = dot(dir, dir);
    if (!(l2 > 0.0f)) return std::nullopt;
    const ui::Vec2 v{l.x - t.p0.x, l.y - t.p0.y};
    const float along = dot(v, dir) / l2, margin = 3.0f * s / std::sqrt(l2);
    if (along < t.shownLo - margin || along > t.shownHi + margin) return std::nullopt;
    d = dot(v, t.side) - t.off0;
  }
  const float last = t.step * static_cast<float>(count - 1);
  const float out = std::max(2.0f * s, pxPerUnit > 0.0f ? kDepthGrabPx / pxPerUnit : 0.0f);  // MD.4: outward only
  if (d < -2.0f * s || d > last + out) return std::nullopt;
  size_t best = count - 1;  // the focused one (outermost) unless another is clearly nearer
  float bestD = std::fabs(d - last) - 0.75f * s;
  for (size_t i = 0; i < count; ++i)
    if (const float x = std::fabs(d - t.step * static_cast<float>(i)); x < bestD) best = i, bestD = x;
  return best;
}

std::string depthArcsHelp(std::span<const DepthArc> arcs, const DepthGestures& g) {
  if (arcs.empty()) return {};
  std::string mod;
  for (auto it = arcs.rbegin(); it != arcs.rend(); ++it) mod += (mod.empty() ? "" : "; ") + g.depthHelp(it->wire);
  return "Modulation: " + mod +
         ". Drag the ring to set the depth (Shift: fine), double-click it: the default depth, Alt+click it: unipolar / bipolar; the "
         "knob sets the base. ";
}

void DepthArcDrag::press(const FacePointer& e, const DepthTrack& t, const DepthArc& a, DepthGestures& g) {
  const bool alt = (e.mods & ui::mod::kAlt) != 0;
  if (e.clicks >= 2 && !alt) {  // MD.5: a double-click: the default depth (the first click's press left no step)
    g.resetDepth(a.wire);
    return;
  }
  wire_ = a.wire;
  flip_ = alt;
  moved_ = false;
  pressDev_ = startDev_ = e.device;
  slop_ = kDepthClickPx * std::max(e.uiScale, 1e-3f);
  if (flip_) return;  // MD.5: the polarity flips on the release, when the pointer has stayed (an Alt+drag flips nothing)
  origin_ = start_ = last_ = a.depth;
  fine_ = (e.mods & ui::mod::kShift) != 0;
  const float l = len(t.dragDir);
  dir_ = l > 0.0f ? ui::Vec2{t.dragDir.x / l, t.dragDir.y / l} : ui::Vec2{0.0f, -1.0f};
  px_ = std::max({t.dragUnits * e.pxPerUnit, t.dragPx * e.uiScale, 1e-3f});
  if (a.unitTravel > 0.0f) px_ *= std::clamp(a.unitTravel, kDepthMinUnitTravel, 1.0f);  // BR.X: depth in units
  const double view = std::clamp(static_cast<double>(t.viewHi) - t.viewLo, 1e-5, 1.0);  // BR22.E: a zoomed track
  px_ = static_cast<float>(px_ / view);
  steps_ = 1000.0 * std::pow(10.0, std::ceil(-std::log10(view) - 1e-6));
  g.beginDepth(a.wire);
}

bool DepthArcDrag::pointer(const FacePointer& e, DepthGestures& g) {
  if (!active()) return false;
  using K = FacePointer::Kind;
  if (flip_) {
    if (e.kind == K::Move && len({e.device.x - pressDev_.x, e.device.y - pressDev_.y}) > slop_) moved_ = true;
    if (e.kind == K::Up) {
      const doc::WireId w = wire_;
      wire_ = {};
      flip_ = false;
      if (!moved_) g.togglePolarity(w);
    }
    return true;
  }
  if (e.kind == K::Move) {
    // MD.5: Shift pressed or released mid-drag: the drag carries on from the depth it has reached, at the new rate.
    if (const bool fine = (e.mods & ui::mod::kShift) != 0; fine != fine_) {
      fine_ = fine;
      start_ = last_;
      startDev_ = e.device;
    }
    const double px = dot({e.device.x - startDev_.x, e.device.y - startDev_.y}, dir_);
    const double d = std::clamp(start_ + (fine_ ? 0.1 : 1.0) * px / static_cast<double>(px_), -1.0, 1.0);
    last_ = std::round(d * steps_) / steps_;
    g.setDepth(wire_, last_);
    return true;
  }
  if (e.kind == K::Up) {
    wire_ = {};
    // MD.5: back where it began (a plain click, a drag there and back): no undo step.
    if (last_ == origin_) g.cancelDepth();
    else g.endDepth();
  }
  return true;  // (the wheel, a leave: nothing else while the drag runs)
}

void DepthArcDrag::cancel(DepthGestures& g) {
  if (!active()) return;
  const bool flip = flip_;
  wire_ = {};
  flip_ = false;
  if (!flip) g.cancelDepth();
}

void depthArcSpan(double pos, double depth, bool bipolar, float& lo, float& hi, float& end) noexcept {
  const double p = std::clamp(pos, 0.0, 1.0);
  const double e = std::clamp(p + depth, 0.0, 1.0);
  const double a = bipolar ? std::clamp(p - std::fabs(depth), 0.0, 1.0) : std::min(p, e);
  const double b = bipolar ? std::clamp(p + std::fabs(depth), 0.0, 1.0) : std::max(p, e);
  lo = static_cast<float>(a);
  hi = static_cast<float>(b);
  end = static_cast<float>(e);
}

void depthArcSpan(double pos, DepthArc& a) noexcept {
  depthArcSpan(pos, a.depth, a.bipolar, a.lo, a.hi, a.end);
  const double p = std::clamp(pos, 0.0, 1.0), d = std::fabs(a.depth);
  constexpr double kEps = 1e-9;
  a.overHi = (a.bipolar || a.depth > 0.0) && p + d > 1.0 + kEps;
  a.overLo = (a.bipolar || a.depth < 0.0) && p - d < -kEps;
}

ui::Rgba depthPaletteColour(size_t index) noexcept {
  // (no amber or yellow: the knobs' own value arcs are amber)
  static constexpr ui::Rgba kPalette[kDepthColours] = {
      ui::signal_theme::kAccent, ui::rgba(110, 226, 170), ui::signal_theme::kViolet,
      ui::rgba(255, 128, 160),   ui::rgba(90, 214, 236),  ui::rgba(170, 230, 90),
  };
  return kPalette[index % kDepthColours];
}

std::span<const DepthWireIndex::Entry> DepthWireIndex::into(const doc::Project& p, doc::DeviceId device) {
  if (built_ && of_ != p.wires && of_ && p.wires && doc::sameWireEnds(*of_, *p.wires)) of_ = p.wires;  // AQ.6: a depth moved
  if (!built_ || of_ != p.wires) {
    of_ = p.wires;
    built_ = true;
    byDevice_.clear();
    const doc::WireList& ws = doc::wiresOf(p);
    // MD.5: the colour key — a note source's own, a block's id, or the id of the module an atom block (or an unnamed
    // block) is a part of: the LFO module's cable leaves from the block that feeds its Out. One map of the devices,
    // made only when there is a Depth cable.
    std::unordered_map<uint32_t, const doc::Device*> devices;
    auto sourceOf = [&](const doc::Wire& w) -> uint32_t {
      if (w.fromNoteSource()) return w.noteSource.value * 7u + 3u;
      if (devices.empty())
        doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track&) { devices.emplace(d.id.value, &d); });
      const auto it = devices.find(w.from.value);
      if (it == devices.end()) return w.from.value;
      const doc::Device& d = *it->second;
      return d.group.valid() && (doc::isAtomDevice(d) || d.name.empty()) ? d.group.value : d.id.value;
    };
    // BR22.C: a Raw cable into a knob (doc::knobTarget, by the map: a project has thousands of raw cables into inputs).
    auto rawKnob = [&](const doc::Wire& w) {
      if (!w.raw() || w.normal || w.chain || w.toRecordInput() || w.fromMixerOut() || w.param.empty()) return false;
      if (devices.empty())
        doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track&) { devices.emplace(d.id.value, &d); });
      const auto it = devices.find(w.to.value);
      if (it == devices.end() || doc::isGroupDevice(*it->second) || doc::isAtomDevice(*it->second)) return false;
      if (doc::isValueDevice(*it->second)) return w.param == doc::kValueParam;
      if (doc::isMetaDevice(*it->second)) {
        const meta::Type* t = meta::findType(doc::metaDeviceType(*it->second));
        return t != nullptr && t->inputIndex(w.param) < 0;
      }
      return false;  // (a patch's param or input: not told apart here)
    };
    for (uint32_t i = 0; i < ws.size(); ++i)
      if (!ws[i].toMixer() && (ws[i].depth() || rawKnob(ws[i]))) byDevice_.push_back({ws[i].to.value, i, sourceOf(ws[i])});
    std::sort(byDevice_.begin(), byDevice_.end(), [](const Entry& a, const Entry& b) {
      return a.device != b.device ? a.device < b.device : a.wire < b.wire;
    });
  }
  const auto lo = std::lower_bound(byDevice_.begin(), byDevice_.end(), device.value, [](const Entry& e, uint32_t d) { return e.device < d; });
  auto hi = lo;
  while (hi != byDevice_.end() && hi->device == device.value) ++hi;
  return {lo, hi};
}

void depthArcs(const doc::Project& p, DepthWireIndex& index, std::span<const doc::WireId> focus, doc::DeviceId device,
               std::string_view param, double pos, std::vector<DepthArc>& out, doc::WireId last,
               const dsp::Curve* curve) {
  const bool units = curve != nullptr && doc::depthInUnits(*curve);
  out.clear();
  const doc::WireList& ws = doc::wiresOf(p);
  // MD.5: a colour per SOURCE on this control: its own (source % palette) unless another source here has it — then
  // the next free one (wire order: stable while the cables are).
  uint32_t owner[kDepthColours] = {};
  bool taken[kDepthColours] = {};
  for (const DepthWireIndex::Entry& e : index.into(p, device)) {
    const doc::Wire& w = ws[e.wire];
    if (w.param != param) continue;
    DepthArc a;
    a.wire = w.id;
    a.raw = w.raw();
    a.depth = a.raw ? 0.0 : w.amount;
    a.bipolar = w.bipolar;
    a.focused = std::binary_search(focus.begin(), focus.end(), w.id);
    size_t c = e.source % kDepthColours;
    for (size_t k = 0; k < kDepthColours && taken[c] && owner[c] != e.source; ++k) c = (c + 1) % kDepthColours;
    if (!taken[c]) taken[c] = true, owner[c] = e.source;
    a.colour = depthPaletteColour(c);
    depthArcSpan(pos, a);
    if (units) {  // MX.5: depth in the curve's units (lower.h depthInUnits): the positions of value ± depth
      const double p0 = std::clamp(pos, 0.0, 1.0), u0 = dsp::evalCurveUnits(*curve, p0);
      auto posOf = [&](double d) { return std::clamp(dsp::curvePosition(*curve, dsp::curveOutput(*curve, u0 + d), p0), 0.0, 1.0); };
      const double mag = std::fabs(a.depth);
      double endPos = posOf(a.depth), hiPos = posOf(mag), loPos = posOf(-mag);
      a.unitTravel = static_cast<float>(0.5 * std::fabs(posOf(1.0) - posOf(-1.0)));
      if (mag > 0.0) {  // BR.X: at least kDepthMinUnitArc of the travel (on the side the depth goes)
        auto widen = [&](double q, double sign) {
          return std::clamp(p0 + sign * std::max(std::fabs(q - p0), kDepthMinUnitArc), 0.0, 1.0);
        };
        const double up = posOf(1.0) >= posOf(-1.0) ? 1.0 : -1.0;  // (the curve's direction)
        endPos = widen(endPos, a.depth > 0.0 ? up : -up);
        hiPos = widen(hiPos, up);
        loPos = widen(loPos, -up);
      }
      a.end = static_cast<float>(endPos);
      a.lo = static_cast<float>(a.bipolar ? loPos : std::min(p0, endPos));
      a.hi = static_cast<float>(a.bipolar ? hiPos : std::max(p0, endPos));
      const double cmin = std::min(curve->min, curve->max), cmax = std::max(curve->min, curve->max);
      a.overHi = (a.bipolar || a.depth > 0.0) && u0 + mag > cmax;
      a.overLo = (a.bipolar || a.depth < 0.0) && u0 - mag < cmin;
    }
    out.push_back(a);
  }
  if (out.size() < 2) return;
  // MD.3: the focused ones outermost (on top), the one last touched under them, the rest in wire order.
  std::stable_partition(out.begin(), out.end(), [last](const DepthArc& a) { return !a.focused && a.wire != last; });
  std::stable_partition(out.begin(), out.end(), [](const DepthArc& a) { return !a.focused; });
}

std::vector<doc::WireId> modulationFocusOf(const doc::Project& p, std::span<const doc::WireId> wires,
                                           std::span<const doc::DeviceId> devices) {
  std::vector<doc::WireId> out;
  for (const doc::WireId id : wires)
    if (const doc::Wire* w = doc::findWire(p, id); w != nullptr && (w->depth() || doc::knobTarget(p, *w))) out.push_back(id);
  if (!devices.empty()) {
    // MD.5 (perf): one map of the devices and the selection sorted, then each Depth cable's source walked up through
    // its groups — it was a linear device search and a walk of the track per cable per selected device (select-all on
    // a large project, again on every structural change).
    std::vector<uint32_t> picked;
    picked.reserve(devices.size());
    for (const doc::DeviceId d : devices) picked.push_back(d.value);
    std::sort(picked.begin(), picked.end());
    std::unordered_map<uint32_t, const doc::Device*> byId;
    for (const doc::Wire& w : doc::wiresOf(p)) {
      if (!w.depth() || w.fromNoteSource() || !w.from.valid()) continue;
      if (byId.empty()) doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track&) { byId.emplace(d.id.value, &d); });
      auto it = byId.find(w.from.value);
      for (uint32_t k = 0; it != byId.end() && k <= doc::kMaxGroupDepth; ++k) {
        if (std::binary_search(picked.begin(), picked.end(), it->first)) {
          out.push_back(w.id);
          break;
        }
        if (!it->second->group.valid()) break;
        it = byId.find(it->second->group.value);
      }
    }
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

std::string depthSourceName(const doc::Project& p, const doc::Wire& w) {
  if (w.fromNoteSource()) {
    const doc::Track* t = doc::findTrackPtr(p, w.noteSource);
    const doc::NoteOutput* o = doc::findNoteOutput(w.port);
    return (t != nullptr ? t->name : std::string("Track")) + " " + (o != nullptr ? std::string(o->label) : std::string("notes"));
  }
  const doc::DeviceLoc l = doc::findDevice(p, w.from);
  const doc::Device* d = l.device;
  // A block inside a group (the LFO's adder, an envelope's engine) is named by its group.
  for (uint32_t k = 0; d != nullptr && d->name.empty() && d->group.valid() && l.track != nullptr && k < doc::kMaxGroupDepth; ++k) {
    const doc::Device* g = nullptr;
    for (const doc::DevicePtr& x : l.track->devices)
      if (x->id == d->group) g = x.get();
    if (g == nullptr) break;
    d = g;
  }
  if (d != nullptr && !d->name.empty()) return d->name;
  return d != nullptr ? d->patch : std::string("Modulation");
}

std::string depthTargetName(const doc::Project& p, const doc::Wire& w) {
  if (w.toMixer()) return "Mixer";
  const doc::DeviceLoc l = doc::findDevice(p, w.to);
  const doc::Device* d = l.device;
  if (d == nullptr) return w.param;
  if (doc::isValueDevice(*d) && !d->name.empty()) return d->name;
  // An unnamed block inside a group (a module's engine) is named by its group, as a source is.
  for (uint32_t k = 0; d->name.empty() && d->group.valid() && l.track != nullptr && k < doc::kMaxGroupDepth; ++k) {
    const doc::Device* g = nullptr;
    for (const doc::DevicePtr& x : l.track->devices)
      if (x->id == d->group) g = x.get();
    if (g == nullptr) break;
    d = g;
  }
  const std::string name = !d->name.empty() ? d->name : d->patch;
  return w.param.empty() || w.param == doc::kValueParam ? name : name + " " + w.param;
}

namespace {
// BR.AL: " (a … b)" — the control's value at the source's two ends (unipolar: knob … knob + depth; bipolar: knob − depth
// … knob + depth; clamped to the travel), in its units; a pitch source names the ends' notes. "" where the document
// does not know the control's curve (a patch's or a plugin's param: its library does).
std::string depthSpanText(const doc::Project& p, const doc::Wire& w) {
  const doc::Device* d = w.toMixer() ? nullptr : doc::findDevice(p, w.to).device;
  if (d == nullptr) return {};
  dsp::Curve curve;
  double knob = 0.0;
  if (doc::isValueDevice(*d) && w.param == doc::kValueParam) {
    const dsp::Curve* c = d->curve(doc::kValueParam);
    const doc::DeviceValue* v = d->param(doc::kValueParam);
    if (c == nullptr) return {};
    curve = *c;
    knob = v != nullptr ? v->value : d->defaultPosition.value_or(0.0);  // (unset: its default position)
  } else if (doc::isMetaDevice(*d)) {
    const meta::Type* t = meta::findType(doc::metaDeviceType(*d));
    const int32_t i = t != nullptr ? t->paramIndex(w.param) : -1;
    if (i < 0) return {};
    curve = doc::metaParamCurve(*d, "", *t, static_cast<size_t>(i));
    knob = doc::metaParamPosition(*d, "", *t, static_cast<size_t>(i));
  } else {
    return {};
  }
  const double a = w.bipolar ? knob - w.amount : knob, b = knob + w.amount;
  const double lo = dsp::evalCurveUnits(curve, std::clamp(a, 0.0, 1.0)), hi = dsp::evalCurveUnits(curve, std::clamp(b, 0.0, 1.0));
  std::string s = " (" + formatCurveUnits(curve, lo) + " … " + formatCurveUnits(curve, hi);
  static_assert(doc::kPitchOctaves == 5.0, "the notes named below");
  if (doc::declaredRange(p, w).pitch) s += " over C−2 … C8";  // middle C (C3 here) ± 5 octaves
  return s + ")";
}
}  // namespace

std::string depthText(const doc::Project& p, const doc::Wire& w) {
  char buf[64];
  if (w.raw()) return depthSourceName(p, w) + " \u2192 " + depthTargetName(p, w) + ": raw, added in the knob's units (drag its ring for a depth)";
  if (doc::depthInUnits(p, w)) {  // MX.5: a number curve's depth is in its units (100 % = ±1)
    std::snprintf(buf, sizeof buf, ": depth %+.3g %s (units)", w.amount, w.bipolar ? "bipolar" : "unipolar");
    return depthSourceName(p, w) + " → " + depthTargetName(p, w) + buf;
  }
  const double pct = w.amount * 100.0;
  // MD.5: one decimal below 10 % (a Shift-fine step is 0.1 %; "+0 %" said nothing).
  // BR22.E: and as many more as a depth set on a zoomed control has.
  if (std::fabs(pct) < 9.95 && std::fabs(pct * 10.0 - std::round(pct * 10.0)) > 1e-6)
    std::snprintf(buf, sizeof buf, ": depth %+.3f %% %s", pct, w.bipolar ? "bipolar" : "unipolar");
  else std::snprintf(buf, sizeof buf, std::fabs(pct) < 9.95 ? ": depth %+.1f %% %s" : ": depth %+.0f %% %s", pct, w.bipolar ? "bipolar" : "unipolar");
  return depthSourceName(p, w) + " \u2192 " + depthTargetName(p, w) + buf + depthSpanText(p, w);
}

namespace {
bool reaches(double x, double t) noexcept { return x >= t * (1.0 - 1e-9); }
}  // namespace

std::optional<double> parseCurveUnits(const dsp::Curve& c, std::string_view text, double now, std::string_view unit) {
  const std::optional<ui::TypedNumber> n = ui::readNumber(text);
  if (!n) return std::nullopt;
  const double v = n->value;
  const auto is = [&](std::string_view u) { return ui::sameUnit(n->rest, u); };
  const bool bare = n->rest.empty() || (!unit.empty() && is(unit));
  // A bare number is in the unit shown, unless only the other one puts it within the control's range.
  const auto within = [&](double x) { return x >= std::min(c.min, c.max) && x <= std::max(c.min, c.max); };
  const auto likelier = [&](double shown, double other) { return !within(shown) && within(other) ? other : shown; };
  switch (c.unit) {
    case dsp::CurveUnit::Hz:
      if (bare) return reaches(now, 1000.0) ? likelier(v * 1000.0, v) : likelier(v, v * 1000.0);
      if (is("Hz")) return v;
      if (is("k") || is("kHz")) return v * 1000.0;
      break;
    case dsp::CurveUnit::Db:
      if (bare || is("dB")) return v;
      break;
    case dsp::CurveUnit::Percent:
      if (bare || is("%")) return v / 100.0;
      break;
    case dsp::CurveUnit::Seconds:
      if (bare) return reaches(now, 1.0) ? likelier(v, v / 1000.0) : likelier(v / 1000.0, v);
      if (is("s")) return v;
      if (is("ms")) return v / 1000.0;
      break;
    case dsp::CurveUnit::Cents:
      if (bare || is("c") || is("ct") || is("cents") || is("\xC2\xA2")) return v;
      break;
    case dsp::CurveUnit::None:
      if (bare) return v;
      if (is("k")) return v * 1000.0;
      break;
  }
  return std::nullopt;
}

std::string formatCurveUnits(const dsp::Curve& c, double v) {
  char b[64];
  auto fmt = [&](const char* f, double x) {
    std::snprintf(b, sizeof b, f, x);
    return std::string(b);
  };
  switch (c.unit) {
    case dsp::CurveUnit::Hz:
      if (reaches(v, 10000.0)) return fmt("%.1f kHz", v / 1000.0);
      if (reaches(v, 1000.0)) return fmt("%.2f kHz", v / 1000.0);
      return fmt(reaches(v, 100.0) ? "%.0f Hz" : "%.1f Hz", v);
    case dsp::CurveUnit::Db: return fmt("%.1f dB", v);
    case dsp::CurveUnit::Percent: return fmt("%.0f %%", v * 100.0);
    case dsp::CurveUnit::Seconds: {
      if (reaches(v, 1.0)) return fmt("%.2f s", v);
      // A fraction below 10 ms shows a decimal (0.5 ms read "1 ms"); a whole number stays whole.
      const double ms = v * 1000.0;
      return fmt(ms < 9.95 && std::fabs(ms - std::round(ms)) >= 0.05 ? "%.1f ms" : "%.0f ms", ms);
    }
    case dsp::CurveUnit::Cents: return fmt(std::fabs(v) < 100.0 && std::fabs(v - std::round(v)) >= 0.05 ? "%.1f c" : "%.0f c", v);
    case dsp::CurveUnit::None: break;
  }
  if (c.step >= 1.0) return fmt("%.0f", v);
  return fmt(std::fabs(v) >= 10.0 ? "%.1f" : "%.2f", v);
}

void appendControlDepthItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, doc::DeviceId device, std::string_view param) {
  const doc::Snapshot& s = ctx.doc();
  if (!s || !device.valid() || param.empty()) return;
  const doc::WireList& ws = doc::wiresOf(*s);
  bool any = false;
  for (const DepthWireIndex::Entry& e : ctx.depthWires().into(*s, device)) {
    const doc::Wire& w = ws[e.wire];
    if (w.param != param) continue;
    std::vector<ui::MenuItem> sub;
    appendDepthItems(sub, ctx, w.id, false);
    if (sub.empty()) continue;
    items.push_back(ui::MenuItem::sub("Modulation: " + depthSourceName(*s, w), std::move(sub)));
    any = true;
  }
  if (any) items.push_back(ui::MenuItem::sep());
}

void appendDepthItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, doc::WireId id, bool separator) {
  const doc::Snapshot& s = ctx.doc();
  if (!s) return;
  const doc::Wire* w = doc::findWire(*s, id);
  if (w == nullptr || !doc::knobTarget(*s, *w)) return;
  ViewContext* c = &ctx;
  auto run = [c](doc::ops::EditResult e) {
    if (e && !e->empty()) (void)c->store().dispatch(e->command);
  };
  if (separator) items.push_back(ui::MenuItem::sep());
  for (const bool bi : {false, true}) {
    ui::MenuItem it = ui::MenuItem::item(bi ? "Bipolar" : "Unipolar", [c, id, bi, run] {
      const doc::Wire* x = doc::findWire(*c->doc(), id);
      if (x == nullptr) return;
      run(x->raw() ? doc::ops::setWireLaw(*c->doc(), id, doc::WireLaw::Depth, bi) : doc::ops::setWirePolarity(*c->doc(), id, bi));
    });
    it.checked = w->depth() && w->bipolar == bi;
    items.push_back(std::move(it));
  }
  ui::MenuItem raw = ui::MenuItem::item("Raw (Adds in the Knob's Units)", [c, id, run] {
    const doc::Wire* x = doc::findWire(*c->doc(), id);
    if (x == nullptr) return;
    run(doc::ops::setWireLaw(*c->doc(), id, x->raw() ? doc::WireLaw::Depth : doc::WireLaw::Raw));
  });
  raw.checked = w->raw();
  items.push_back(std::move(raw));
  ui::MenuItem inv = ui::MenuItem::item("Invert", [c, id, run] {
    if (const doc::Wire* x = doc::findWire(*c->doc(), id)) run(doc::ops::setWireAmount(*c->doc(), id, -x->amount));
  });
  inv.enabled = w->depth();
  items.push_back(std::move(inv));
  ui::MenuItem reset = ui::MenuItem::item("Reset Depth (50 %)", [c, id, run] {
    run(doc::ops::setWireAmount(*c->doc(), id, doc::kDefaultWireAmount));
  });
  reset.enabled = w->depth();
  items.push_back(std::move(reset));
}

}  // namespace pq::views
