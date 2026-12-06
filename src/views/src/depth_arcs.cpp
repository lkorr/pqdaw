#include "pq/views/depth_arcs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

#include "pq/document/edit_ops.h"
#include "pq/document/wire_depth.h"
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
  auto e = doc::ops::setWireAmount(*s, wire, depth);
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
  if (w == nullptr || !w->depth()) return;
  auto e = doc::ops::setWirePolarity(*s, wire, !w->bipolar);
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

void paintDepthArcs(ui::FacePainter& p, const DepthTrack& t, std::span<const DepthArc> arcs, ui::Rgba body, bool hot) {
  const float s = t.scale;
  for (size_t i = 0; i < arcs.size(); ++i) {
    const DepthArc& a = arcs[i];
    const bool lit = a.focused || hot;  // MD.3: idle rings thin and quiet; the focus or the pointer lights them
    const bool handle = a.focused || (hot && i + 1 == arcs.size());
    const float w = (lit ? 2.2f : 1.5f) * s;
    const ui::Rgba col = ui::withAlpha(a.colour, lit ? 235 : 150);
    const float hr = w * 0.5f + 1.3f * s;  // the depth handle at knob + depth
    if (t.kind == DepthTrack::Kind::Rotary) {
      auto ang = [&](float x) { return t.a0 + t.sweep * std::clamp(x, 0.0f, 1.0f); };
      const float r = t.r0 + t.step * static_cast<float>(i);
      // the arc's track: the whole travel, faint
      p.arc(t.c, r, std::min(t.a0, t.a0 + t.sweep), std::max(t.a0, t.a0 + t.sweep), 0.75f * s, ui::withAlpha(a.colour, 40));
      const float m0 = std::min(ang(a.lo), ang(a.hi)), m1 = std::max(ang(a.lo), ang(a.hi));
      if (m1 - m0 > 1e-4f) p.arc(t.c, r, m0, m1, w, col, ui::LineCap::Round);
      if (handle) {
        p.disc(polarAt(t.c, r, ang(a.end)), hr, col);
        p.ring(polarAt(t.c, r, ang(a.end)), hr, 0.75f * s, body);
      }
      continue;
    }
    const float lo = std::clamp(a.lo, t.shownLo, t.shownHi), hi = std::clamp(a.hi, t.shownLo, t.shownHi);
    p.line(t.at(t.shownLo, i), t.at(t.shownHi, i), 0.75f * s, ui::withAlpha(a.colour, 40));
    if (hi - lo > 1e-4f) {
      const ui::Vec2 pts[2] = {t.at(lo, i), t.at(hi, i)};
      p.line(pts[0], pts[1], w, col);
      for (const ui::Vec2 q : pts) p.disc(q, w * 0.5f, col);  // (round ends, as the rotary arcs have)
    }
    if (handle && a.end >= t.shownLo && a.end <= t.shownHi) {
      p.disc(t.at(a.end, i), hr, col);
      p.ring(t.at(a.end, i), hr, 0.75f * s, body);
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
  return "Modulation: " + mod + ". Drag the ring to set the depth (Shift: fine), Alt+click it: unipolar / bipolar; the knob sets the base. ";
}

void DepthArcDrag::press(const FacePointer& e, const DepthTrack& t, const DepthArc& a, DepthGestures& g) {
  if ((e.mods & ui::mod::kAlt) != 0) {
    g.togglePolarity(a.wire);
    return;
  }
  wire_ = a.wire;
  start_ = a.depth;
  startDev_ = e.device;
  const float l = len(t.dragDir);
  dir_ = l > 0.0f ? ui::Vec2{t.dragDir.x / l, t.dragDir.y / l} : ui::Vec2{0.0f, -1.0f};
  px_ = std::max({t.dragUnits * e.pxPerUnit, t.dragPx * e.uiScale, 1e-3f});
  g.beginDepth(a.wire);
}

bool DepthArcDrag::pointer(const FacePointer& e, DepthGestures& g) {
  if (!active()) return false;
  using K = FacePointer::Kind;
  if (e.kind == K::Move) {
    const double px = dot({e.device.x - startDev_.x, e.device.y - startDev_.y}, dir_);
    const double fine = (e.mods & ui::mod::kShift) != 0 ? 0.1 : 1.0;
    const double d = std::clamp(start_ + fine * px / static_cast<double>(px_), -1.0, 1.0);
    g.setDepth(wire_, std::round(d * 1000.0) / 1000.0);
    return true;
  }
  if (e.kind == K::Up) {
    wire_ = {};
    g.endDepth();
  }
  return true;  // (the wheel, a leave: nothing else while the drag runs)
}

void DepthArcDrag::cancel(DepthGestures& g) {
  if (!active()) return;
  wire_ = {};
  g.cancelDepth();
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

ui::Rgba depthColour(const doc::Wire& w) noexcept {
  // (no amber or yellow: the knobs' own value arcs are amber)
  static constexpr ui::Rgba kPalette[] = {
      ui::signal_theme::kAccent, ui::rgba(110, 226, 170), ui::signal_theme::kViolet,
      ui::rgba(255, 128, 160),   ui::rgba(90, 214, 236),  ui::rgba(170, 230, 90),
  };
  const uint32_t key = w.fromNoteSource() ? w.noteSource.value * 7u + 3u : w.from.value;
  return kPalette[key % std::size(kPalette)];
}

std::span<const DepthWireIndex::Entry> DepthWireIndex::into(const doc::Project& p, doc::DeviceId device) {
  if (!built_ || of_ != p.wires) {
    of_ = p.wires;
    built_ = true;
    byDevice_.clear();
    const doc::WireList& ws = doc::wiresOf(p);
    for (uint32_t i = 0; i < ws.size(); ++i)
      if (ws[i].depth() && !ws[i].toMixer()) byDevice_.push_back({ws[i].to.value, i});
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
               std::string_view param, double pos, std::vector<DepthArc>& out, doc::WireId last) {
  out.clear();
  const doc::WireList& ws = doc::wiresOf(p);
  for (const DepthWireIndex::Entry& e : index.into(p, device)) {
    const doc::Wire& w = ws[e.wire];
    if (w.param != param) continue;
    DepthArc a;
    a.wire = w.id;
    a.depth = w.amount;
    a.bipolar = w.bipolar;
    a.focused = std::binary_search(focus.begin(), focus.end(), w.id);
    a.colour = depthColour(w);
    depthArcSpan(pos, w.amount, w.bipolar, a.lo, a.hi, a.end);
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
    if (const doc::Wire* w = doc::findWire(p, id); w != nullptr && w->depth()) out.push_back(id);
  if (!devices.empty())
    for (const doc::Wire& w : doc::wiresOf(p)) {
      if (!w.depth() || w.fromNoteSource() || !w.from.valid()) continue;
      const doc::DeviceLoc from = doc::findDevice(p, w.from);
      if (from.device == nullptr || from.track == nullptr) continue;
      for (const doc::DeviceId d : devices)
        if (w.from == d || doc::groupContains(from.track->devices, d, w.from)) {
          out.push_back(w.id);
          break;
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

std::string depthText(const doc::Project& p, const doc::Wire& w) {
  char buf[64];
  std::snprintf(buf, sizeof buf, ": depth %+.0f %% %s", w.amount * 100.0, w.bipolar ? "bipolar" : "unipolar");
  return depthSourceName(p, w) + buf;
}

void appendDepthItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, doc::WireId id) {
  const doc::Snapshot& s = ctx.doc();
  if (!s) return;
  const doc::Wire* w = doc::findWire(*s, id);
  if (w == nullptr || !doc::knobTarget(*s, *w)) return;
  ViewContext* c = &ctx;
  auto run = [c](doc::ops::EditResult e) {
    if (e && !e->empty()) (void)c->store().dispatch(e->command);
  };
  items.push_back(ui::MenuItem::sep());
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
