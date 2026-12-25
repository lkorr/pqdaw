// GU.3: the element base, the registry and the generic element kinds (pq/views/panel/element.h): knob, slider (h / v),
// number, toggle, button, menu, XY, label, shape, tabs, mod source. The curve editor is curve_element.cpp.
//
// Every kind draws in the meta faces' family (a dark body, quiet tracks, the value in the accent; theme tokens for
// every colour, so a style picks a token, never an RGB) and keeps its static part (tracks, grooves, frames: depends
// only on kind + style + size) apart from the live one (the value), so the face's tile cache shares the static part.

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <numbers>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "elements_internal.h"
#include "pq/document/lanes.h"
#include "pq/views/face_type_in.h"
#include "pq/views/panel/response_display.h"
#include "pq/ui/overlay.h"
#include "pq/ui/radial_menu.h"
#include "pq/views/devices/device_model.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

// ---- base ------------------------------------------------------------------------------------------------------

namespace {

uint64_t mix(uint64_t h, uint64_t v) noexcept {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  return h * 0xBF58476D1CE4E5B9ull;
}
uint64_t hashText(uint64_t h, std::string_view s) noexcept {
  uint64_t x = 0xCBF29CE484222325ull;
  for (const char c : s) x = (x ^ static_cast<uint8_t>(c)) * 0x100000001B3ull;
  return mix(h, x ^ s.size());
}

}  // namespace

Element::Element(doc::PanelElement desc) : desc_(std::move(desc)) { rekey(); }

void Element::setPlacement(float y, float h, float w) noexcept {
  if (desc_.y == y && desc_.h == h && (w < 0.0f || desc_.w == w)) return;
  const bool sized = desc_.h != h || (w >= 0.0f && desc_.w != w);
  desc_.y = y;
  desc_.h = h;
  if (w >= 0.0f) desc_.w = w;
  if (sized) rekey();
}

void Element::rekey() noexcept {
  uint64_t h = hashText(0x50414E454Cull, desc_.kind);
  for (const doc::StyleField& f : desc_.style) {
    h = hashText(h, f.name);
    if (f.isText) h = hashText(h, f.text);
    else h = mix(h, std::bit_cast<uint64_t>(f.number));
  }
  h = mix(h, static_cast<uint64_t>(std::lround(desc_.w * 64.0f)));
  h = mix(h, static_cast<uint64_t>(std::lround(desc_.h * 64.0f)));
  staticKey_ = h | 1u;
}

std::optional<ControlAnchor> Element::anchorFor(const doc::Binding& want, bool /*shownOnly*/) const {
  const doc::Binding* b = binding();
  if (b == nullptr || !(*b == want)) return std::nullopt;
  return anchor().value_or(ControlAnchor{{desc_.w * 0.5f, desc_.h * 0.5f}, 0.0f, desc_.w * 0.5f});
}

double PanelTarget::viewValue(uint32_t element, std::string_view key, double def) const {
  const std::string k = std::to_string(element) + ":" + std::string(key);
  for (const auto& [n, v] : view_)
    if (n == k) return v;
  return def;
}
void PanelTarget::setViewValue(uint32_t element, std::string_view key, double v) {
  std::string k = std::to_string(element) + ":" + std::string(key);
  for (auto& [n, x] : view_)
    if (n == k) {
      x = v;
      return;
    }
  view_.emplace_back(std::move(k), v);
}

std::optional<bool> PanelTarget::foldOpen(uint32_t id) const {
  for (const auto& [f, o] : folds_)
    if (f == id) return o;
  return std::nullopt;
}

void PanelTarget::setFoldOpen(uint32_t id, bool open) {
  for (auto& [f, o] : folds_)
    if (f == id) {
      o = open;
      return;
    }
  folds_.emplace_back(id, open);
}

uint64_t Element::liveKey(const PanelTarget& t) const { return bindingsKey(t, desc_.bindings); }

std::string PanelTarget::formatValue(const doc::Binding& /*b*/, double value) const {
  char s[48];
  std::snprintf(s, sizeof s, "%.2f", value);
  return s;
}

uint64_t Element::bindingsKey(const PanelTarget& t, std::span<const doc::Binding> bs) const {
  uint64_t h = 0x4C495645ull;
  for (const doc::Binding& b : bs) {
    if (!b.bound()) continue;
    if (b.kind != doc::BindingKind::Control && b.kind != doc::BindingKind::Setting) return kAnyChange;
    h = mix(h, t.info(b).generation);
    h = mix(h, std::bit_cast<uint64_t>(t.position(b)));
    h = mix(h, t.driven(b) ? 1u : 0u);
    // MD.5: a control with depth arcs draws them in place of the host's ring — of the ring only the live range shows
    // (a brighter segment on the outermost arc), so only that repaints it (it was every field, on every poll).
    const std::span<const DepthArc> arcs = t.depthArcs(b);
    if (const ui::ModulationRing* m = t.modulation(b)) {
      if (arcs.empty())
        for (const float x : {m->lo, m->hi, m->current, m->liveLo, m->liveHi}) h = mix(h, std::bit_cast<uint32_t>(x));
      else if (m->active)
        for (const float x : {m->liveLo, m->liveHi}) h = mix(h, std::bit_cast<uint32_t>(x));
    }
    for (const DepthArc& a : arcs) {  // MD.1: a depth arc moved, came or went
      h = mix(h, a.wire.value ^ (a.focused ? 1ull << 40 : 0) ^ (a.bipolar ? 1ull << 41 : 0) ^ (a.overLo ? 1ull << 42 : 0) ^
                     (a.overHi ? 1ull << 43 : 0) ^ (static_cast<uint64_t>(a.colour) << 44));
      h = mix(h, std::bit_cast<uint32_t>(a.lo) ^ (static_cast<uint64_t>(std::bit_cast<uint32_t>(a.hi)) << 32));
      h = mix(h, std::bit_cast<uint32_t>(a.end));
    }
    if (b.kind == doc::BindingKind::Control) {  // bug-mod-ghost: a ghost that moved repaints the element
      if (const std::optional<double> g = t.ghostPosition(b)) h = mix(h, std::bit_cast<uint64_t>(*g));
      PanelTarget::LaneTick ticks[doc::kMaxLaneTabs];  // FD.11 / FD.12: the lanes' ticks
      const uint32_t n = t.laneTicks(b, ticks, doc::kMaxLaneTabs);
      for (uint32_t i = 0; i < n; ++i)
        h = mix(h, std::bit_cast<uint32_t>(ticks[i].position) ^ (ticks[i].off ? 1ull << 32 : 0) ^ (ticks[i].shown ? 1ull << 33 : 0));
      if (n != 0) h = mix(h, n);
      if (const std::optional<PanelTarget::SpreadBand> sb = t.spreadBand(b)) {  // FD.12: the spread's band
        h = mix(h, std::bit_cast<uint64_t>(sb->lo));
        h = mix(h, std::bit_cast<uint64_t>(sb->hi) ^ (sb->lanePage ? 1u : 0u));
      }
      if (t.spreadTool(b)) h = mix(h, 0x5350u);
    }
  }
  return h == kAnyChange ? h - 1 : h;
}

// ---- FD.12: the spread tool's drag, the band and the lane ticks (elements_internal.h "SPREAD") ------------------------

bool ValueElement::spreadBegin(const FacePointer& e, PanelTarget& t, size_t slot, std::optional<double> p) {
  const doc::Binding* b = slot < kSlots ? binding(slot) : nullptr;
  if (b == nullptr || e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left || !t.spreadTool(*b)) return false;
  const std::optional<PanelTarget::SpreadBand> band = t.spreadBand(*b);
  const double all = band ? band->all : pos(t, slot);
  double& lo0 = lo0_[slot];
  double& hi0 = hi0_[slot];
  lo0 = band ? band->lo - all : 0.0;
  hi0 = band ? band->hi - all : 0.0;
  spreadEnd_[slot] = 0;
  if ((e.mods & ui::mod::kCtrl) != 0 && p) {  // (Ctrl, not Alt: Alt + a press pans the canvas under every face)
    // The end nearest the pointer on the travel (both at one place: the one the drag goes towards, chosen then).
    const double dLo = std::abs(*p - lanePlace(t, slot, std::clamp(all + lo0, 0.0, 1.0)));
    const double dHi = std::abs(*p - lanePlace(t, slot, std::clamp(all + hi0, 0.0, 1.0)));
    spreadEnd_[slot] = hi0 - lo0 < 1e-9 ? 2 : dLo < dHi ? -1 : 1;
  }
  if (!drag_) {
    drag_ = true;
    way_.press(e.device);
    for (size_t s = 0; s < kSlots; ++s) start_[s] = pos(t, s);
    spreadSlots_ = 0;
  }
  t.begin(*b, "Spread");  // (a second slot joining: its own begin inside the one gesture, as the XY pad's y)
  spread_ = true;
  spreadSlots_ |= static_cast<uint8_t>(1u << slot);
  return true;
}

bool ValueElement::spreadPress(const FacePointer& e, PanelTarget& t, const Arc& a, size_t slot) {
  std::optional<double> p;
  if ((e.mods & ui::mod::kCtrl) != 0) {  // the pointer's angle as a place on the travel (past it: its nearer end)
    const double tau = 2.0 * std::numbers::pi;
    const double sweep = std::max(1e-3, static_cast<double>(std::abs(a.sweep)));
    double ang = std::atan2(static_cast<double>(e.local.y - a.c.y), static_cast<double>(e.local.x - a.c.x)) - a.a0;
    if (a.sweep < 0.0f) ang = -ang;
    ang = std::fmod(std::fmod(ang, tau) + tau, tau);
    const double at = ang / sweep;
    p = at > 1.0 ? (at - 1.0 < (tau / sweep - at) ? 1.0 : 0.0) : at;
  }
  return spreadBegin(e, t, slot, p);
}

bool ValueElement::spreadPress(const FacePointer& e, PanelTarget& t, const Track& k, size_t slot) {
  std::optional<double> p;
  if ((e.mods & ui::mod::kCtrl) != 0) {  // the pointer projected onto the track
    const float dx = k.p1.x - k.p0.x, dy = k.p1.y - k.p0.y, len2 = std::max(1e-6f, dx * dx + dy * dy);
    p = std::clamp(static_cast<double>(((e.local.x - k.p0.x) * dx + (e.local.y - k.p0.y) * dy) / len2), 0.0, 1.0);
  }
  return spreadBegin(e, t, slot, p);
}

bool ValueElement::spreadMove(const FacePointer& e, PanelTarget& t, float axisPx, Vec2 dir, size_t slot) {
  if (!spread_ || !drag_ || e.kind != FacePointer::Kind::Move || slot >= kSlots || (spreadSlots_ >> slot & 1u) == 0) return false;
  turned(t, e);
  const double d = (way_.x() * dir.x + way_.y() * dir.y) * way_.rate() / std::max(4.0, static_cast<double>(axisPx));
  int end = spreadEnd_[slot];
  if (end == 2) end = d >= 0.0 ? 1 : -1;  // (Ctrl on a zero-width range: the end the drag goes towards)
  const double lo0 = lo0_[slot], hi0 = hi0_[slot];
  double lo = lo0, hi = hi0;
  if (end == 0) {
    lo = lo0 - d;
    hi = hi0 + d;  // (SL.4: narrowed past nothing, the ends cross: the lanes in reversed order)
  } else if (end > 0) {
    hi = hi0 + d;  // (SL.4: past the other end too)
  } else {
    lo = lo0 + d;
  }
  t.setSpread(*binding(slot), std::clamp(lo, -1.0, 1.0), std::clamp(hi, -1.0, 1.0));
  return true;
}

void ValueElement::paintLanes(ui::FacePainter& p, PanelTarget& t, const Arc& a, Rgba accent, Rgba ink, float scale, size_t slot) const {
  const doc::Binding* b = binding(slot);
  if (b == nullptr) return;
  auto angle = [&](double v) { return a.a0 + a.sweep * static_cast<float>(lanePlace(t, slot, std::clamp(v, 0.0, 1.0))); };
  auto pt = [&](float r, float an) { return Vec2{a.c.x + r * std::cos(an), a.c.y + r * std::sin(an)}; };
  const float outer = a.r + a.width * 0.5f;
  // The spread tool is on: a thin dashed-looking ring outside the track says a drag sets the range.
  if (t.spreadTool(*b)) p.ring(a.c, outer + 7.0f * scale, 1.0f * scale, ui::mulAlpha(accent, 0.45f));
  // The range: an arc band just outside the track, lo .. hi around All (clamped to the travel); faint on a lane page.
  if (const std::optional<PanelTarget::SpreadBand> sb = t.spreadBand(*b)) {
    const float a0 = angle(sb->lo), a1 = angle(sb->hi);
    const float rb = outer + 3.5f * scale;
    const Rgba col = ui::mulAlpha(accent, sb->lanePage ? 0.3f : 0.85f);
    if (std::abs(a1 - a0) > 1e-4f) p.arc(a.c, rb, std::min(a0, a1), std::max(a0, a1), 2.6f * scale, col, ui::LineCap::Round);
    for (const float an : {a0, a1}) p.line(pt(rb - 2.2f * scale, an), pt(rb + 2.2f * scale, an), 1.2f * scale, col);
  }
  // The lanes: a short tick across the track each (off: a hollow dot; the lane shown on its page: long and bright).
  PanelTarget::LaneTick ticks[doc::kMaxLaneTabs];
  const uint32_t n = t.laneTicks(*b, ticks, doc::kMaxLaneTabs);
  const float r0 = a.r - a.width * 0.5f - 1.5f * scale, r1 = outer + 1.5f * scale;
  for (uint32_t i = 0; i < n; ++i) {
    const float an = angle(ticks[i].position);
    if (ticks[i].off) {
      p.ring(pt(a.r, an), 1.6f * scale, 0.9f * scale, ui::mulAlpha(ink, 0.7f));
    } else if (ticks[i].shown) {
      p.line(pt(r0 - 1.5f * scale, an), pt(r1 + 2.0f * scale, an), 2.0f * scale, ink);
    } else {
      p.line(pt(r0, an), pt(r1, an), 1.2f * scale, ui::mulAlpha(accent, 0.75f));
    }
  }
}

void ValueElement::paintLanes(ui::FacePainter& p, PanelTarget& t, const Track& k, Rgba accent, Rgba ink, float scale, size_t slot) const {
  const doc::Binding* b = binding(slot);
  if (b == nullptr) return;
  auto at = [&](double v) {
    const float f = static_cast<float>(lanePlace(t, slot, std::clamp(v, 0.0, 1.0)));
    return Vec2{k.p0.x + (k.p1.x - k.p0.x) * f, k.p0.y + (k.p1.y - k.p0.y) * f};
  };
  auto off = [&](Vec2 c, float by) { return Vec2{c.x + k.side.x * by, c.y + k.side.y * by}; };
  const float half = k.width * 0.5f;
  // The spread tool is on: a thin outline round the track (the arc's ring) says a drag sets the range.
  if (t.spreadTool(*b)) {
    const float pad = half + 5.0f * scale;
    const Rect r{std::min(k.p0.x, k.p1.x) - pad, std::min(k.p0.y, k.p1.y) - pad, std::max(k.p0.x, k.p1.x) + pad,
                 std::max(k.p0.y, k.p1.y) + pad};
    outlineRect(p, r, pad, 1.0f * scale, ui::mulAlpha(accent, 0.45f));
  }
  // The range: a bar beside the track (on its side), lo .. hi around All, end caps across; faint on a lane page.
  if (const std::optional<PanelTarget::SpreadBand> sb = t.spreadBand(*b)) {
    const float ob = half + 3.5f * scale;
    const Vec2 e0 = off(at(sb->lo), ob), e1 = off(at(sb->hi), ob);
    const Rgba col = ui::mulAlpha(accent, sb->lanePage ? 0.3f : 0.85f);
    if (std::abs(e1.x - e0.x) + std::abs(e1.y - e0.y) > 1e-3f) p.line(e0, e1, 2.6f * scale, col);
    for (const Vec2 e : {e0, e1}) p.line(off(e, -2.2f * scale), off(e, 2.2f * scale), 1.2f * scale, col);
  }
  // The lanes: a short tick across the track each (off: a hollow dot; the lane shown on its page: long and bright), on a
  // dark underlay so that it reads over the track's fill (a slider's fill is the accent).
  PanelTarget::LaneTick ticks[doc::kMaxLaneTabs];
  const uint32_t n = t.laneTicks(*b, ticks, doc::kMaxLaneTabs);
  const float r0 = -half - 1.5f * scale, r1 = half + 1.5f * scale;
  const Rgba under = ui::rgba(0, 0, 0, 110);
  for (uint32_t i = 0; i < n; ++i)
    if (!ticks[i].off) p.line(off(at(ticks[i].position), r0), off(at(ticks[i].position), r1), 2.6f * scale, under);
  for (uint32_t i = 0; i < n; ++i) {
    const Vec2 c = at(ticks[i].position);
    if (ticks[i].off) {
      p.ring(c, 1.6f * scale, 0.9f * scale, ui::mulAlpha(ink, 0.7f));
    } else if (ticks[i].shown) {
      p.line(off(c, r0 - 1.5f * scale), off(c, r1 + 2.0f * scale), 2.0f * scale, ink);
    } else {
      p.line(off(c, r0), off(c, r1), 1.2f * scale, ui::mulAlpha(accent, 0.75f));
    }
  }
}

std::string ValueElement::spreadText(const PanelTarget& t, size_t slot) const {
  const doc::Binding* b = binding(slot);
  if (b == nullptr) return {};
  const std::optional<PanelTarget::SpreadBand> sb = t.spreadBand(*b);
  if (!sb) return {};
  PanelTarget::LaneTick ticks[doc::kMaxLaneTabs];
  const uint32_t n = t.laneTicks(*b, ticks, doc::kMaxLaneTabs);
  return " Spread " + t.format(*b, std::clamp(sb->lo, 0.0, 1.0)) + " … " + t.format(*b, std::clamp(sb->hi, 0.0, 1.0)) +
         (sb->lo > sb->hi ? " (reversed)" : "") + " on " + std::to_string(n) + " lanes.";
}

std::optional<double> PanelTarget::ghostPosition(const doc::Binding& b) const {
  const ui::ModulationRing* m = modulation(b);
  if (m == nullptr || !m->active || m->current < 0.0f) return std::nullopt;
  const double c = std::clamp(static_cast<double>(m->current), 0.0, 1.0);
  if (std::fabs(c - std::clamp(position(b), 0.0, 1.0)) < 1e-5) return std::nullopt;
  return c;
}

bool Element::ghosted(const PanelTarget& t) const {
  for (const doc::Binding& b : desc_.bindings)  // every slot (an XY pad's x and y)
    if (b.bound() && b.kind == doc::BindingKind::Control && t.ghostPosition(b)) return true;
  bool any = false;
  visitControls([&](const doc::Binding& b, const Rect&) { any = any || t.ghostPosition(b).has_value(); });
  return any;
}

void Element::tellShown(PanelTarget& t, const Rect& part) const {
  visitControls([&](const doc::Binding& b, const Rect& r) {
    if (r.x0 < part.x1 && r.x1 > part.x0 && r.y0 < part.y1 && r.y1 > part.y0) t.liveControl(b);
  });
}

void Element::visitControls(const ControlVisitor& fn) const {
  if (const doc::Binding* b = binding(); b != nullptr && b->kind == doc::BindingKind::Control) fn(*b, {0.0f, 0.0f, desc_.w, desc_.h});
}

bool Element::hit(Vec2 l) const noexcept { return l.x >= 0.0f && l.y >= 0.0f && l.x <= desc_.w && l.y <= desc_.h; }

const std::string& Element::labelText(const PanelTarget& t, size_t slot) const {
  static const std::string kNone;
  const std::string_view f = txt("label", "");
  if (f == "-") return kNone;
  const doc::Binding* b = binding(slot);
  const uint64_t gen = b != nullptr ? t.info(*b).generation : 0;
  if (gen != labelGen_) {
    labelGen_ = gen;
    label_ = !f.empty() ? std::string(f) : b != nullptr ? t.info(*b).label : std::string();
  }
  return label_;
}

const std::string& Element::readoutText(const PanelTarget& t, double position, size_t slot) const {
  static const std::string kNone;
  const doc::Binding* b = binding(slot);
  if (b == nullptr) return kNone;
  const BoundInfo& info = t.info(*b);
  const uint64_t gen = info.generation;
  if (gen != readoutGen_ || position != readoutPos_) {
    readoutGen_ = gen;
    readoutPos_ = position;
    // LF.1: a style "items" names the steps ("1/16|1/8|…": the LFO's synced Rate knob), as a menu's items do.
    const std::vector<std::string> items = slot == 0 ? splitItems(txt("items", "")) : std::vector<std::string>{};
    if (!items.empty()) {
      const size_t span = info.valid && info.steps >= 2 && static_cast<size_t>(info.steps) > items.size() ? static_cast<size_t>(info.steps) : items.size();
      const auto k = static_cast<size_t>(std::clamp(std::lround(std::clamp(position, 0.0, 1.0) * static_cast<double>(span - 1)), 0l, static_cast<long>(span - 1)));
      readout_ = items[std::min(k, items.size() - 1)];
    } else {
      readout_ = t.format(*b, position);
    }
  }
  return readout_;
}

void Element::describe(const PanelTarget& t, std::string& title, std::string& body) const {
  title = labelText(t);
  if (title.empty() && binding() != nullptr) title = t.info(*binding()).label;  // GU.13: a hidden label still names it
  if (title.empty()) title = std::string(desc_.kind);
  const doc::Binding* b = binding();
  if (b == nullptr) {
    body = std::string(txt("help", ""));  // SW.U2: an unbound control (view tabs) says what it shows
    if (!body.empty()) body += ".";
    return;
  }
  const BoundInfo& i = t.info(*b);
  if (!i.valid) {
    body = "Bound to something the group no longer has.";
    return;
  }
  // SW.U2: the value as the element names it (a menu's / tabs' items; a switch Off / On), not a bare step index.
  const double pos = t.position(*b);
  std::string now = readoutText(t, pos);
  if (i.isSwitch && i.choices.empty() && txt("items", "").empty()) now = pos >= 0.5 ? "On" : "Off";
  body = now + (i.setting ? " (a setting: a change recompiles the group's track)." : ".");
  // SW.U2: a continuous control says its range in its units.
  if (b->kind == doc::BindingKind::Control && i.steps < 2 && !i.isSwitch && i.choices.empty() && txt("items", "").empty()) {
    const std::string lo = t.format(*b, 0.0), hi = t.format(*b, 1.0);
    // BR22.H: a value that wraps (an oscillator's phase) reads the same at both ends ("Range 0.00 to 0.00").
    body += lo == hi ? " Turns round: its two ends are the same." : " Range " + lo + " to " + hi + ".";
  }
  // DR.4: the element's own help line (style field "help": what the control does, in plain words) comes first; else
  // (SW.U2) the module's (doc::controlHelp, BoundInfo::help).
  std::string_view help = txt("help", "");
  if (help.empty()) help = i.help;
  if (!help.empty()) body = std::string(help) + ". Now: " + body;
}

// TH.3 (Theme::Style::readout Led): the dark window LED digits sit in (one quad).
void ledWindow(ui::FacePainter& p, const ui::Theme& th, const Rect& r) {
  p.roundedRect(r, 1.5f, ui::lerp(th.face.body, ui::rgba(0, 0, 0), 0.7f));
  outlineRect(p, r, 1.5f, 0.8f, ui::lerp(th.face.frame, th.face.value, 0.25f));
}

Rgba themeToken(const ui::Theme& th, std::string_view k, Rgba fallback) noexcept {
  const ui::Theme::Face& f = th.face;
  if (k == "value" || k == "accent") return f.value;
  if (k == "on") return f.on;  // BR22.B
  if (k == "signal") return f.signal;
  if (k == "track") return f.track;
  if (k == "handle") return f.handle;
  if (k == "ink") return f.ink;
  if (k == "frame") return f.frame;
  if (k == "tick") return f.tick;
  if (k == "hover") return f.hover;
  if (k == "glow") return f.glow;
  if (k == "body") return f.body;
  if (k == "hub") return f.hub;
  if (k == "driven") return f.valueDriven;
  if (k == "selected") return th.circuit.selected;
  if (k == "instrument") return th.circuit.wireAudio;
  // MB.2: the Multiband Split's band colours (ui::signal_theme::kCrossoverBands: Low … High).
  if (k.size() == 5 && k.starts_with("band") && k[4] >= '1' && k[4] <= '5') return ui::signal_theme::kCrossoverBands[k[4] - '1'];
  return fallback;
}

void outlineRect(ui::FacePainter& p, const Rect& r, float rad, float t, Rgba col) {
  constexpr float kPi = std::numbers::pi_v<float>;
  if (ui::alphaOf(col) == 0) return;
  rad = std::min({rad, (r.x1 - r.x0) * 0.5f, (r.y1 - r.y0) * 0.5f});
  p.line({r.x0 + rad, r.y0}, {r.x1 - rad, r.y0}, t, col);
  p.line({r.x0 + rad, r.y1}, {r.x1 - rad, r.y1}, t, col);
  p.line({r.x0, r.y0 + rad}, {r.x0, r.y1 - rad}, t, col);
  p.line({r.x1, r.y0 + rad}, {r.x1, r.y1 - rad}, t, col);
  if (rad <= 0.0f) return;
  p.arc({r.x0 + rad, r.y0 + rad}, rad, kPi, 1.5f * kPi, t, col);
  p.arc({r.x1 - rad, r.y0 + rad}, rad, -0.5f * kPi, 0.0f, t, col);
  p.arc({r.x1 - rad, r.y1 - rad}, rad, 0.0f, 0.5f * kPi, t, col);
  p.arc({r.x0 + rad, r.y1 - rad}, rad, 0.5f * kPi, kPi, t, col);
}

namespace {
void ellipsePoints(Vec2 c, float rx, float ry, std::array<Vec2, kEllipseSegments + 1>& pts) {
  for (uint32_t k = 0; k <= kEllipseSegments; ++k) {
    const float a = 2.0f * std::numbers::pi_v<float> * static_cast<float>(k % kEllipseSegments) / static_cast<float>(kEllipseSegments);
    pts[k] = {c.x + rx * std::cos(a), c.y + ry * std::sin(a)};
  }
}
}  // namespace

void ellipseDisc(ui::FacePainter& p, Vec2 c, float rx, float ry, Rgba col) {
  if (ui::alphaOf(col) == 0) return;
  std::array<Vec2, kEllipseSegments + 1> pts;
  ellipsePoints(c, rx, ry, pts);
  p.convex(std::span<const Vec2>(pts.data(), kEllipseSegments), col);
}

void ellipseRing(ui::FacePainter& p, Vec2 c, float rx, float ry, float t, Rgba col) {
  if (ui::alphaOf(col) == 0 || !(t > 0.0f)) return;
  std::array<Vec2, kEllipseSegments + 1> pts;  // closed: the first point again
  ellipsePoints(c, rx, ry, pts);
  p.polyline(pts, t, col);
}

// ---- shared behaviour ---------------------------------------------------------------------------------------------

std::vector<std::string> splitItems(std::string_view s) {
  std::vector<std::string> out;
  if (s.empty()) return out;
  size_t a = 0;
  while (true) {
    const size_t b = s.find('|', a);
    out.emplace_back(s.substr(a, b == std::string_view::npos ? std::string_view::npos : b - a));
    if (b == std::string_view::npos) break;
    a = b + 1;
  }
  return out;
}

double ValueElement::pos(const PanelTarget& t, size_t slot) const {
  const doc::Binding* b = binding(slot);
  return b != nullptr ? std::clamp(t.position(*b), 0.0, 1.0) : 0.0;
}
const BoundInfo& ValueElement::bound(const PanelTarget& t, size_t slot) const {
  static const BoundInfo kNone;
  const doc::Binding* b = binding(slot);
  return b != nullptr ? t.info(*b) : kNone;
}
bool ValueElement::editable(const PanelTarget& t, size_t slot) const {
  const doc::Binding* b = binding(slot);
  if (b == nullptr) return false;
  const BoundInfo& i = t.info(*b);
  return i.valid && i.editable;
}
void ValueElement::startDrag(PanelTarget& t, const FacePointer& e, const char* label) {
  drag_ = true;
  way_.press(e.device);
  for (size_t s = 0; s < kSlots; ++s) start_[s] = pos(t, s);
  if (const doc::Binding* b = binding()) t.begin(*b, label);
}
void ValueElement::turned(const PanelTarget& t, const FacePointer& e) {
  if (!way_.turned(e.device, e.mods)) return;
  for (size_t s = 0; s < kSlots; ++s) {
    start_[s] = pos(t, s);
    if ((spreadSlots_ >> s & 1u) == 0) continue;
    const std::optional<PanelTarget::SpreadBand> band = t.spreadBand(*binding(s));
    const double lo = band ? band->lo - band->all : 0.0, hi = band ? band->hi - band->all : 0.0;
    // (Ctrl on a zero-width range: by now the drag has chosen the end, if it moved at all)
    if (spreadEnd_[s] == 2 && lo != hi) spreadEnd_[s] = std::abs(hi - hi0_[s]) > std::abs(lo - lo0_[s]) ? 1 : -1;
    lo0_[s] = lo, hi0_[s] = hi;
  }
}
void ValueElement::endDrag(PanelTarget& t) {
  if (!drag_) return;
  drag_ = false;
  spread_ = false;
  spreadSlots_ = 0;
  t.end();
}
void ValueElement::cancelDrag(PanelTarget& t) {
  if (depth_.active()) {  // MD.2: a depth drag: nothing changes
    depth_.cancel(t);
    return;
  }
  if (!drag_) return;
  drag_ = false;
  spread_ = false;
  spreadSlots_ = 0;
  t.cancel();
}
double ValueElement::quantise(const PanelTarget& t, double p, size_t slot) const {
  const BoundInfo& i = bound(t, slot);
  if (i.steps >= 2) return std::round(p * (i.steps - 1)) / (i.steps - 1);
  return p;
}

// A relative drag: `axisPx` device px of pointer travel per whole range (Shift: a tenth).
double ValueElement::dragged(const PanelTarget& t, const FacePointer& e, size_t slot, float dx, float dy, double axisPx) {
  return std::clamp(travelled(t, e, slot, dx, dy, axisPx), 0.0, 1.0);
}

// TX.detent: the sticky zone, ±kDetentPx device px at the knob's 200 px travel (3 % of the drag's length), scaled with
// the drag's length within 0.75 … 1.5 of that.
double ValueElement::detentZone(const FacePointer& e, double axisPx) noexcept {
  constexpr double kDetentPx = 6.0, kRefPx = 200.0;
  const double s = std::max(1e-3, static_cast<double>(e.uiScale));
  const double px = kDetentPx * s * std::clamp(axisPx / (kRefPx * s), 0.75, 1.5);
  return px / std::max(4.0, axisPx);
}

double ValueElement::travelled(const PanelTarget& t, const FacePointer& e, size_t slot, float dx, float dy, double axisPx) {
  turned(t, e);
  const double d = (way_.x() * dx - way_.y() * dy) * way_.rate() / std::max(4.0, axisPx);
  const BoundInfo& i = bound(t, slot);
  if (way_.fine() || !i.valid) return start_[slot] + d;  // (fine: no detents)
  return dsp::detentDrag(i.curve, start_[slot], d, detentZone(e, axisPx));
}

double ValueElement::stepped(const PanelTarget& t, double from, double to, size_t slot) const {
  const BoundInfo& i = bound(t, slot);
  return i.valid ? dsp::detentStep(i.curve, from, to) : to;
}

void ValueElement::describe(const PanelTarget& t, std::string& title, std::string& body) const {
  Element::describe(t, title, body);
  if (!body.empty() && interactive()) body += hint();
  if (!body.empty() && binding() != nullptr && binding()->kind == doc::BindingKind::Control && keys_) {
    body += " Wheel: steps; type a number to enter a value; Delete: default.";
    if (t.info(*binding()).curveSwitched) body += " Off its default curve (right-click: Knob Curve).";
  }
  if (!body.empty())  // LV.1: a spread's range in its units (every value control; the number box's only text of it)
    for (size_t slot = 0; slot < kSlots; ++slot) body += spreadText(t, slot);
  // MD.1 / MD.2: the arcs' sources, depths and polarities first.
  for (size_t slot = kSlots; slot-- > 0;)
    if (const doc::Binding* b = binding(slot); b != nullptr && depthTrack(slot))
      if (const std::string help = depthArcsHelp(t.depthArcs(*b), t); !help.empty()) body = help + body;
}

// ---- MD.2: depth arcs ----------------------------------------------------------------------------------------------

bool ValueElement::paintDepth(ui::FacePainter& p, const ElementEnv& env, size_t slot) const {
  if (env.ghost || slot >= kSlots) return false;
  const doc::Binding* b = binding(slot);
  const std::optional<DepthTrack> tr = b != nullptr ? depthTrack(slot) : std::nullopt;
  const std::span<const DepthArc> arcs = tr ? env.target->depthArcs(*b) : std::span<const DepthArc>{};
  arcCount_[slot] = static_cast<uint32_t>(arcs.size());
  arcPpu_ = p.transform().scale;  // MD.4: device px per unit (depthCovers' grab)
  if (arcs.empty()) return false;
  DepthLive live;  // MD.5: what the modulation sweeps now, where the host measures it
  if (const ui::ModulationRing* m = env.target->modulation(*b); m != nullptr && m->active) live = {m->liveLo, m->liveHi};
  paintDepthArcs(p, *tr, arcs, env.theme->face.body, env.hovered || depth_.active(), live);  // MD.3: lit under the pointer
  return true;
}

// MD.4: a control's rings lie round it, inside its element's rect but for the stacked ones and the handle: a press
// further out is a neighbour's or a label's, never a ring's.
bool ValueElement::nearRings(Vec2 l, size_t count, float pxPerUnit) const noexcept {
  const float m = 2.0f + kDepthStep * static_cast<float>(count) + kDepthHandle + (pxPerUnit > 0.0f ? kDepthGrabPx / pxPerUnit : 0.0f);
  return l.x >= -m && l.y >= -m && l.x <= desc_.w + m && l.y <= desc_.h + m;
}

std::optional<ValueElement::DepthHit> ValueElement::depthAt(Vec2 l, const PanelTarget& t, float pxPerUnit) const {
  for (size_t slot = 0; slot < kSlots; ++slot) {
    const doc::Binding* b = binding(slot);
    const std::optional<DepthTrack> tr = b != nullptr ? depthTrack(slot) : std::nullopt;
    if (!tr) continue;
    const size_t n = t.depthArcs(*b).size();
    if (n == 0 || !nearRings(l, n, pxPerUnit)) continue;
    if (const std::optional<size_t> k = depthArcAt(*tr, l, n, pxPerUnit)) return DepthHit{slot, *k};
  }
  return std::nullopt;
}

bool ValueElement::depthPress(const FacePointer& e, PanelTarget& t) {
  if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
  const std::optional<DepthHit> h = depthAt(e.local, t, e.pxPerUnit);
  if (!h) return false;
  if (!editable(t, h->slot)) return true;  // (an arc's press is never the control under it)
  const std::span<const DepthArc> arcs = t.depthArcs(*binding(h->slot));
  if (h->arc >= arcs.size()) return false;
  const DepthArc a = arcs[h->arc];
  depth_.press(e, *depthTrack(h->slot), a, t);
  return true;
}

std::optional<DepthTrack> ValueElement::depthTrackFor(const doc::Binding& b, const Rect& r) const {
  for (size_t slot = 0; slot < kSlots; ++slot)
    if (const doc::Binding* s = binding(slot); s != nullptr && *s == b && depthTrack(slot)) return std::nullopt;
  return Element::depthTrackFor(b, r);
}

bool ValueElement::depthCovers(Vec2 l) const {
  // (MD.4: as depthAt, at the scale the arcs were drawn at)
  for (size_t slot = 0; slot < kSlots; ++slot)
    if (arcCount_[slot] != 0 && nearRings(l, arcCount_[slot], arcPpu_))
      if (const std::optional<DepthTrack> tr = depthTrack(slot); tr && depthArcAt(*tr, l, arcCount_[slot], arcPpu_)) return true;
  return false;
}

// ---- GU.13: the device-panel gestures -----------------------------------------------------------------------------

double ValueElement::stepOf(const PanelTarget& t, bool fine) const {
  const BoundInfo& i = bound(t);
  const double step = i.steps >= 2 ? 1.0 / static_cast<double>(i.steps - 1) : 0.0;
  const double d = 0.01 * viewWidth() * (fine ? 0.1 : 1.0);  // ui::ValueControl's key step (1 % of the travel; Shift: a tenth)
  return step > 0.0 ? std::max(d, step) : d;
}

void ValueElement::noteGestures(const FacePointer& e, PanelTarget& t) {
  if (e.kind == FacePointer::Kind::Down) {
    keys_ = e.valueGestures;
    endWheel(t);
  }
}

bool ValueElement::wheelStep(const FacePointer& e, PanelTarget& t) {
  if (!e.valueGestures || e.kind != FacePointer::Kind::Wheel || drag_ || !editable(t)) return false;
  if ((e.mods & (ui::mod::kCtrl | ui::mod::kAlt | ui::mod::kSuper)) != 0 || e.wheel.y == 0.0f) return false;
  const doc::Binding& b = *binding();
  if (!wheel_) {  // a new run: one gesture until the host ends it (endWheel)
    wheel_ = true;
    wheelPos_ = pos(t);
    t.begin(b, "Panel Wheel");
  }
  const double to = std::clamp(wheelPos_ + stepOf(t, (e.mods & ui::mod::kShift) != 0) * static_cast<double>(e.wheel.y), 0.0, 1.0);
  wheelPos_ = stepped(t, wheelPos_, to);  // TX.detent: a step across a detent lands on it
  t.setPosition(b, quantise(t, wheelPos_));
  return true;  // consumed at a limit too: the view under the panel does not scroll instead
}

void ValueElement::endWheel(PanelTarget& t) {
  if (!wheel_) return;
  wheel_ = false;
  t.end();
}

bool ValueElement::valueKey(const ui::KeyEvent& e, PanelTarget& t) {
  if (!e.down || drag_ || !editable(t)) return false;
  const ui::Mods chord = e.mods & ui::mod::kChordMask;
  const doc::Binding& b = *binding();
  // BR.AA: Up / Down step the control after a press on it wherever it is (a module's face on the canvas too: the face's
  // focus is the control last pressed); Delete / Backspace only with the device-panel gestures (on the canvas Delete
  // removes the selected block).
  const bool arrow = (e.key == ui::key::kUp || e.key == ui::key::kDown) && (chord & ~ui::mod::kShift) == 0;
  if (!keys_ && !arrow) return false;
  if ((e.key == ui::key::kDelete || e.key == ui::key::kBackspace) && chord == ui::mod::kNone) {
    endWheel(t);
    t.reset(b);
    return true;
  }
  if (arrow) {
    endWheel(t);
    const bool shift = (chord & ui::mod::kShift) != 0;
    const double from = pos(t);
    const BoundInfo& i = bound(t);
    if (i.valid && i.curve.unit == dsp::CurveUnit::Cents) {
      // BR.AA: a PITCH control steps by the unit it shows — a semitone (100 cents, its readout's "st") —, Shift by the
      // tuning's period (an octave in 12-EDO: PanelTarget::equaveCents). One undo step per press.
      const double cents = (shift ? t.equaveCents() : 100.0) * (e.key == ui::key::kUp ? 1.0 : -1.0);
      const double v = std::clamp(dsp::evalCurve(i.curve, from) + cents, std::min(i.curve.min, i.curve.max), std::max(i.curve.min, i.curve.max));
      t.setOnce(b, std::clamp(dsp::curvePosition(i.curve, v, from), 0.0, 1.0), "Panel Key");
      return true;
    }
    const double d = stepOf(t, shift);
    const double to = std::clamp(from + (e.key == ui::key::kUp ? d : -d), 0.0, 1.0);
    t.setOnce(b, quantise(t, stepped(t, from, to)), "Panel Key");
    return true;
  }
  return false;
}

// ---- knob ---------------------------------------------------------------------------------------------------------

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float kLabelPx = 7.5f, kValuePx = 8.0f;
Vec2 polar(Vec2 c, float r, float a) noexcept { return {c.x + r * std::cos(a), c.y + r * std::sin(a)}; }

constexpr std::array<std::string_view, 4> kPointers = {"arc", "pie", "dot", "line"};
constexpr std::array<std::string_view, 4> kReadouts = {"below", "above", "inside", "none"};
constexpr std::array<std::string_view, 3> kOrient = {"auto", "horizontal", "vertical"};
constexpr std::array<std::string_view, 2> kHandles = {"bar", "dot"};
constexpr std::array<std::string_view, 2> kIconPos = {"foot", "label"};  // PU.1 (knob)
constexpr std::array<std::string_view, 2> kToggleLooks = {"switch", "button"};
constexpr std::array<std::string_view, 2> kBeyond = {"last", "first"};  // SM.17 (tabs)
constexpr std::array<std::string_view, 5> kShapes = {"rect", "round", "circle", "line", "ellipse"};  // SM.9: ellipse
constexpr std::array<std::string_view, 3> kAligns = {"centre", "left", "right"};
constexpr std::array<std::string_view, 1> kValueSlot = {"value"};
constexpr std::array<std::string_view, 2> kXySlots = {"x", "y"};
constexpr std::array<std::string_view, 1> kSignalSlot = {"signal"};
constexpr std::array<std::string_view, 1> kPortSlot = {"port"};  // MX.4: an input or an output

class Knob final : public ValueElement {
public:
  using ValueElement::ValueElement;
  static constexpr StyleSpec kStyle[] = {
      {"pointer", StyleSpec::Type::Choice, 0, "arc", kPointers},
      {"track", StyleSpec::Type::Number, 3.0, {}, {}, 0.5, 12.0},
      {"sweep", StyleSpec::Type::Number, 270.0, {}, {}, 30.0, 360.0},
      {"origin", StyleSpec::Type::Number, 0.0, {}, {}, 0.0, 1.0},  // where the value fill starts (0.5: a bipolar knob)
      {"colour", StyleSpec::Type::Token, 0, "value"},
      {"readout", StyleSpec::Type::Choice, 0, "below", kReadouts},
      {"label", StyleSpec::Type::Text, 0, ""},
      {"items", StyleSpec::Type::Text, 0, ""},  // LF.1: the readout names the steps ("1/16|1/8|…")
      // PU.1: a live glyph (paintGlyph) drawn at the knob's value: "foot" in the gap under the dial, "label" before the
      // label.
      {"icon", StyleSpec::Type::Choice, 0, "none", kGlyphNames},
      {"iconpos", StyleSpec::Type::Choice, 0, "foot", kIconPos},
  };

  bool interactive() const noexcept override { return true; }
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return th.face.track; }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    const Rgba w = ui::rgba(255, 255, 255);
    const G g = geom();
    if (pointer() == "pie") p.disc(g.c, g.r, ui::mulAlpha(w, 0.55f));
    else p.arc(g.c, g.r, g.a0, g.a0 + g.sweep, track(), w, ui::LineCap::Round);
    // (The ends of the travel — two short ticks outside the track — are painted live since MD.5 (paintLive), so that
    // they give way to the modulation rings, whose first one lies across them.)
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    const G g = geom();
    const double v = pos(t);
    const bool ok = editable(t);
    const Rgba accent = ok ? colour(th, "colour", "value", th.face.value) : ui::lerp(th.face.track, th.face.value, 0.35f);
    const float a = g.a0 + g.sweep * static_cast<float>(v);
    const float ao = g.a0 + g.sweep * static_cast<float>(std::clamp(num("origin", 0.0), 0.0, 1.0));  // the fill's start
    const float f0 = std::min(a, ao), f1 = std::max(a, ao);
    const bool hot = env.hovered || drag_;
    const std::string_view ptr = pointer();
    if (hot) p.ring(g.c, g.r, track() + 2.0f, th.face.hover);
    // GU.5: a cable drives the control — its modulation ring, just outside the track (and its end ticks). GU.13: the
    // host's live ring when it set one (the old device panel's: the range the wires sweep faint, what they swept since
    // the last poll bright, a dot where the modulation puts it).
    // MD.1: the focused cables' DEPTH ARCS (pq/views/depth_arcs.h; MD.2: ValueElement::paintDepth) replace the ring
    // while they show.
    if (!paintDepth(p, env)) {
      if (g.sweep < 2.0f * kPi - 0.01f && !env.ghost)  // the ends of the travel (the static layer's, before MD.5)
        for (const float e : {g.a0, g.a0 + g.sweep})
          p.line(polar(g.c, g.r + track() * 0.5f + 1.0f, e), polar(g.c, g.r + track() * 0.5f + 3.5f, e), 1.0f, th.face.tick);
      if (const ui::ModulationRing* m = binding() != nullptr ? t.modulation(*binding()) : nullptr; m != nullptr && m->active)
        paintRing(p, g, *m);
      else if (binding() != nullptr && t.driven(*binding()))
        p.ring(g.c, g.r + track() * 0.5f + 5.0f, 1.5f, th.face.valueDriven);
    }
    if (ptr == "pie") {
      // A filled wedge from the start to the value: an arc as thick as the radius (one primitive, no seams).
      if (f1 > f0 + 1e-4f) p.arc(g.c, g.r * 0.5f, f0, f1, g.r, ui::mulAlpha(accent, 0.9f));
      p.line(g.c, polar(g.c, g.r, a), 1.5f, th.face.handle);
    } else if (ptr == "arc" && !env.ghost && th.style.knob != ui::Theme::KnobStyle::Arc) {
      paintStyledKnob(p, th, g, a, f0, f1, static_cast<float>(v), accent, hot);  // TH.2
    } else if (ptr == "arc") {
      if (f1 > f0 + 1e-4f) p.arc(g.c, g.r, f0, f1, track(), accent, ui::LineCap::Round);
      // (bug-mod-ghost: a ghost is its arc and needle; its body would dim the solid needle under it)
      if (!env.ghost) p.disc(g.c, std::max(1.0f, g.r - track() - 1.5f), ui::lerp(th.face.body, th.face.track, 0.5f));
      p.line(polar(g.c, std::max(0.0f, g.r * 0.25f), a), polar(g.c, g.r - track() * 0.5f - 1.0f, a), hot ? 2.0f : 1.6f, th.face.handle);
    } else if (ptr == "dot") {
      p.disc(polar(g.c, g.r, a), track() * 0.5f + 1.6f, accent);
    } else {  // line
      if (!env.ghost) p.disc(g.c, std::max(1.0f, g.r - track() * 0.5f - 1.0f), ui::lerp(th.face.body, th.face.track, 0.45f));
      p.line(g.c, polar(g.c, g.r, a), std::max(1.2f, track() * 0.6f), accent);
    }
    // FD.11 / FD.12: the lanes as ticks across the track, a spread's range as a band outside it (ValueElement::paintLanes).
    if (!env.ghost && ptr != "pie") paintLanes(p, t, Arc{g.c, g.r, track(), g.a0, g.sweep}, accent, th.face.handle, 1.0f);
    // TX.knob-curves / GU.13: a knob switched off its declared curve shows that curve, boxed beside the arc's lower right.
    if (binding() != nullptr && g.r >= 8.0f && !env.ghost)
      if (const BoundInfo& bi = t.info(*binding()); bi.curveSwitched) paintCurveGlyph(p, g, bi.curve, th);
    const std::string& label = labelText(t);
    // PU.1: the live glyph at the value (in the dial's foot, or before the label).
    const std::string_view icon = txt("icon", "none");
    const bool iconLabel = icon != "none" && txt("iconpos", "foot") == "label" && g.labelY > 0.0f;
    if (icon != "none" && !iconLabel && g.r >= 6.0f && !env.ghost) {
      const float gw = g.r * 1.1f, gh = g.r * 0.5f, gy = g.c.y + g.r * 0.93f;
      paintGlyph(p, icon, {g.c.x - gw * 0.5f, gy - gh * 0.5f, g.c.x + gw * 0.5f, gy + gh * 0.5f}, ui::mulAlpha(th.face.ink, 0.85f),
                 static_cast<float>(v), 1.0f);
    }
    if (iconLabel) {
      const float gh = 6.0f, gw = 11.0f, tw = label.empty() ? 0.0f : p.textWidth(label, kLabelPx);
      const float x0 = std::max(0.5f, (desc_.w - gw - 2.0f - tw) * 0.5f);
      if (!env.ghost)
        paintGlyph(p, icon, {x0, g.labelY - gh * 0.5f, x0 + gw, g.labelY + gh * 0.5f}, ui::mulAlpha(th.face.ink, 0.85f), static_cast<float>(v), 1.0f);
      if (!label.empty()) p.textAligned({x0 + gw + 2.0f, g.labelY}, label, kLabelPx, th.face.ink, 0.0f);
    } else if (!label.empty()) {
      p.text({desc_.w * 0.5f, g.labelY}, label, kLabelPx, th.face.ink);
    }
    if (typing_) {  // GU.13: the type-in over the readout
      const float y = g.readoutY > 0.0f ? g.readoutY : g.c.y;
      const Rect box{1.0f, y - 5.5f, desc_.w - 1.0f, y + 5.5f};
      p.roundedRect(box, 2.0f, ui::lerp(th.face.body, th.face.track, 0.6f));
      outlineRect(p, box, 2.0f, 1.0f, th.circuit.selected);
      text_.paint(p, th, box, {.px = kValuePx, .ink = th.face.ink});  // TI.1: caret, selection
    } else if (g.readoutY > 0.0f && binding() != nullptr) {
      const std::string& ro = readoutText(t, v);
      const float px = g.inside ? kLabelPx : kValuePx;
      if (th.style.readout == ui::Theme::ReadoutStyle::Led && !g.inside) {  // TH.3: LED digits in a dark window
        const float hw = std::min(desc_.w * 0.5f, p.textWidth(ro, px) * 0.5f + 2.5f);
        ledWindow(p, th, {desc_.w * 0.5f - hw, g.readoutY - px * 0.62f, desc_.w * 0.5f + hw, g.readoutY + px * 0.62f});
        p.text({desc_.w * 0.5f, g.readoutY}, ro, px, ok ? th.face.value : th.face.ink);
      } else {
        p.text({desc_.w * 0.5f, g.readoutY}, ro, px, ok ? accent : th.face.ink);
      }
    }
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    noteGestures(e, t);
    if (typing_ && text_.pointer(e)) return true;  // TI.1: a click / drag in the type-in edits it
    if (wheelStep(e, t)) return true;
    if (e.kind == K::Down) {
      if (typing_) commit(t);
      if (e.button != ui::PointerButton::Left || !editable(t)) return false;
      // MD.1: a press on a depth arc: Alt toggles its polarity, else a drag sets its depth (the knob's drag law).
      if (depthPress(e, t)) return true;
      if ((e.mods & ui::mod::kAlt) != 0 && arcCount_[0] != 0) return false;  // (Alt off the arcs: the host's)
      if (const G g = geom(); spreadPress(e, t, Arc{g.c, g.r, track(), g.a0, g.sweep})) return true;  // FD.12
      if ((e.mods & ui::mod::kCtrl) != 0) {  // Ctrl+click types a value, as on the number box (a double one too: no reset)
        typing_ = true;
        text_.start(std::string());
        return true;
      }
      if (e.clicks >= 2) {
        t.reset(*binding());
        return true;
      }
      startDrag(t, e, "Panel Knob");
      return true;
    }
    if (depthPointer(e, t)) return true;  // MD.1: the depth drag (200 device px = the whole travel; Shift: a tenth)
    if (spreadMove(e, t, 200.0f * e.uiScale)) return true;  // FD.12: the range, not the value
    if (e.kind == K::Move && drag_) {
      t.setPosition(*binding(), quantise(t, dragged(t, e, 0, 0.0f, 1.0f, 200.0f * e.uiScale)));
      return true;
    }
    if (e.kind == K::Up && drag_) {
      endDrag(t);
      return true;
    }
    return false;
  }
  ui::Cursor cursor() const noexcept override { return typing_ ? ui::Cursor::Text : ui::Cursor::ResizeNS; }
  bool dragging() const noexcept override { return ValueElement::dragging() || text_.selecting(); }
  // TI.1: the type-in's caret blink while typing (the host repaints this element only).
  bool update(double now) override { return text_.blink(now, typing_); }
  double nextWake() const noexcept override { return text_.blinkDue(typing_); }
  // GU.13 (the old device panel's T4.17): after a press, a number key opens a type-in over the readout (Enter commits
  // one undo step, Esc cancels; an unparsable entry reverts); Delete / Up / Down as ValueElement::valueKey.
  bool wantsText() const noexcept override { return typing_; }
  bool onText(const ui::TextEvent& e, PanelTarget&) override {
    if (!typing_) return false;
    text_.insert(e.text());
    return true;
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (typing_) {
      if (!e.down) return true;
      if (e.key == ui::key::kReturn) {
        commit(t);
      } else if (e.key == ui::key::kEscape) {
        typing_ = false;
      } else if (e.key == ui::key::kTab) {
        commit(t);
        return false;
      } else {
        (void)text_.key(e, FaceTypeIn::clipboardOf(t.menuHost()));  // SW-A-27: caret, arrows, paste, UTF-8
      }
      return true;  // nothing else while typing
    }
    if (keys_ && e.down && !e.repeat && (e.mods & ui::mod::kChordMask) == 0 && editable(t) && !drag_ &&
        ((e.key >= '0' && e.key <= '9') || e.key == '.' || e.key == '-' || e.key == ui::key::kReturn)) {
      endWheel(t);
      typing_ = true;  // SW.U4: Enter opens the type-in empty, as the number box's
      text_.start(e.key == ui::key::kReturn ? std::string() : std::string(1, static_cast<char>(e.key)));
      return true;
    }
    return valueKey(e, t);
  }
  void focusLost(PanelTarget& t) override {
    if (typing_) commit(t);
  }
  bool typing() const noexcept { return typing_; }
  // GU.5b: the dial and a little around it (its label and readout are the panel's: a value block's knob is moved by them).
  bool hit(Vec2 l) const noexcept override {
    const G g = geom();
    const float r = g.r + track() * 0.5f + 4.0f;
    return (l.x - g.c.x) * (l.x - g.c.x) + (l.y - g.c.y) * (l.y - g.c.y) <= r * r || depthCovers(l);  // MD.1: and its arcs
  }
  std::optional<ControlAnchor> anchor() const override {
    const G g = geom();
    return ControlAnchor{g.c, g.r + track() * 0.5f, desc_.w * 0.5f};
  }

private:
  struct G {
    Vec2 c;
    float r, a0, sweep, labelY, readoutY;
    bool inside;
  };
  std::string_view pointer() const noexcept { return txt("pointer", "arc"); }
  float track() const noexcept { return static_cast<float>(std::clamp(num("track", 3.0), 0.5, 12.0)); }
  // TH.2 (Theme::Style::knob, an arc knob): the body drawn over the static track in the theme's style. Orb: a glossy
  // sphere with a lit dot at the value; Rosette: a hexagon with six petals turned to the value, the value's petal lit,
  // the arc kept outside; Led: a dark plate with a bar of ten segments lit up to the value.
  void paintStyledKnob(ui::FacePainter& p, const ui::Theme& th, const G& g, float a, float f0, float f1, float v, Rgba accent,
                       bool hot) const {
    const float outer = g.r + track() * 0.5f + 1.0f;
    switch (th.style.knob) {
      case ui::Theme::KnobStyle::Orb: {
        p.disc(g.c, outer, ui::lerp(th.face.body, ui::rgba(0, 0, 0), 0.45f));
        p.disc(g.c, outer * 0.86f, ui::lerp(th.face.body, accent, 0.16f));
        p.disc({g.c.x - outer * 0.28f, g.c.y - outer * 0.32f}, outer * 0.34f, ui::rgba(255, 255, 255, 34));  // the gloss
        p.disc({g.c.x - outer * 0.34f, g.c.y - outer * 0.38f}, outer * 0.14f, ui::rgba(255, 255, 255, 70));
        p.disc(polar(g.c, outer * 0.6f, a), std::max(1.2f, outer * 0.15f), accent);
        if (hot) p.ring(g.c, outer, 1.0f, th.face.hover);
        return;
      }
      case ui::Theme::KnobStyle::Rosette: {
        if (f1 > f0 + 1e-4f) p.arc(g.c, g.r, f0, f1, track(), accent, ui::LineCap::Round);
        const float hr = std::max(1.0f, g.r - track() - 1.0f);
        p.disc(g.c, hr, th.face.body);
        Vec2 hex[6];
        for (int k = 0; k < 6; ++k) hex[k] = polar(g.c, hr, a + static_cast<float>(k) * kPi / 3.0f);
        for (int k = 0; k < 6; ++k) p.line(hex[k], hex[(k + 1) % 6], 1.0f, th.face.ink);
        for (int k = 0; k < 6; ++k)
          p.disc(polar(g.c, hr * 0.5f, a + static_cast<float>(k) * kPi / 3.0f), hr * 0.2f, k == 0 ? accent : th.face.track);
        p.disc(g.c, hr * 0.16f, th.face.handle);
        return;
      }
      case ui::Theme::KnobStyle::Led: {
        const Rect plate{g.c.x - outer, g.c.y - outer, g.c.x + outer, g.c.y + outer};
        p.roundedRect(plate, 2.0f, ui::lerp(th.face.body, ui::rgba(0, 0, 0), 0.55f));
        outlineRect(p, plate, 2.0f, 1.0f, hot ? th.face.hover : th.face.frame);
        constexpr int kSegs = 10;
        const float gap = std::max(0.6f, outer * 0.04f), sw = (2.0f * outer - 4.0f - gap * (kSegs - 1)) / kSegs;
        const float y0 = g.c.y + outer * 0.3f, y1 = g.c.y + outer * 0.75f;
        const int lit = static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * kSegs));
        for (int k = 0; k < kSegs; ++k) {
          const float x = plate.x0 + 2.0f + static_cast<float>(k) * (sw + gap);
          p.roundedRect({x, y0, x + sw, y1}, 0.5f, k < lit ? accent : ui::lerp(th.face.track, accent, 0.18f));
        }
        return;
      }
      case ui::Theme::KnobStyle::Arc: return;
    }
  }
  G geom() const noexcept {
    const std::string_view ro = txt("readout", "below");
    const bool label = txt("label", "") != "-";
    const float rowH = 10.0f;
    float top = label && ro != "above" ? rowH : 0.0f, bottom = desc_.h - (ro == "below" || (ro == "above" && label) ? rowH : 0.0f);
    if (ro == "above") top = rowH;
    G g{};
    const float avail = std::max(4.0f, std::min(desc_.w, bottom - top));
    g.c = {desc_.w * 0.5f, top + (bottom - top) * 0.5f};
    g.r = std::max(2.0f, avail * 0.5f - track() * 0.5f - 4.0f);
    g.sweep = static_cast<float>(std::clamp(num("sweep", 270.0), 30.0, 360.0)) * kPi / 180.0f;
    g.a0 = 0.5f * kPi + (2.0f * kPi - g.sweep) * 0.5f;
    g.inside = ro == "inside";
    if (ro == "above") {
      g.readoutY = 5.0f;
      g.labelY = desc_.h - 5.0f;
    } else {
      g.labelY = 5.0f;
      g.readoutY = ro == "below" ? desc_.h - 5.0f : ro == "inside" ? g.c.y : -1.0f;
    }
    if (!label) g.labelY = -100.0f;
    return g;
  }
  std::string hint() const override { return " Drag up / down (Shift: fine), double-click: default, Ctrl+click: type a value."; }
  void commit(PanelTarget& t) {
    typing_ = false;
    const doc::Binding* b = binding();
    if (b == nullptr || text_.empty()) return;
    if (const std::optional<double> p = t.parse(*b, text_.text())) t.setOnce(*b, quantise(t, std::clamp(*p, 0.0, 1.0)), "Panel Value");
    else t.notice("'" + text_.text() + "' is not a value");
  }
  // MD.1 / MD.2: the depth arcs just outside the track (arc i at radius r0 + 2.75 i); a drag on one follows the knob's
  // law (200 device px for the whole travel).
  std::optional<DepthTrack> depthTrack(size_t slot) const override {
    if (slot != 0) return std::nullopt;
    const G g = geom();
    return DepthTrack::rotary(g.c, g.r + track() * 0.5f + 3.0f, g.a0, g.sweep, 200.0f);
  }
  void paintRing(ui::FacePainter& p, const G& g, const ui::ModulationRing& m) const {
    const float mr = g.r + track() * 0.5f + 2.5f;
    auto ang = [&](float x) { return g.a0 + g.sweep * std::clamp(x, 0.0f, 1.0f); };
    const float m0 = ang(std::min(m.lo, m.hi)), m1 = ang(std::max(m.lo, m.hi));
    if (m1 - m0 > 1e-4f) p.arc(g.c, mr, m0, m1, 1.5f, ui::withAlpha(ui::signal_theme::kAccent, 90), ui::LineCap::Round);
    if (m.liveHi >= m.liveLo) {
      const float l0 = ang(m.liveLo), l1 = ang(m.liveHi);
      if (l1 - l0 > 1e-4f) p.arc(g.c, mr, l0, l1, 2.0f, ui::withAlpha(ui::signal_theme::kAccent, 235), ui::LineCap::Round);
    }
    // (bug-mod-ghost: where the modulation has it now is the knob's ghost, not a dot on the ring)
  }
  void paintCurveGlyph(ui::FacePainter& p, const G& g, const dsp::Curve& c, const ui::Theme& th) const {
    const float bw = 10.0f, bh = 8.0f;
    float bx = g.c.x + g.r + track() * 0.5f + 1.5f;
    if (bx + bw > desc_.w) bx = g.c.x - g.r - track() * 0.5f - 1.5f - bw;  // no room: left
    const Rect box{bx, g.c.y + 0.15f * g.r, bx + bw, g.c.y + 0.15f * g.r + bh};
    p.roundedRect(box, 1.5f, th.surface.sunken);
    outlineRect(p, box, 1.5f, 0.75f, ui::withAlpha(th.face.ink, 140));
    std::array<Vec2, devices::kCurveGlyphPoints> pts;
    devices::curveGlyphPoints(c, {box.x0 + 2.0f, box.y0 + 2.0f, box.x1 - 2.0f, box.y1 - 2.0f}, pts);
    p.polyline(pts, 0.75f, ui::withAlpha(th.face.ink, 230));
  }
  bool typing_ = false;
  FaceTypeIn text_;  // SW-A-27
};

// ---- slider -------------------------------------------------------------------------------------------------------

class Slider final : public ValueElement {
public:
  using ValueElement::ValueElement;
  static constexpr StyleSpec kStyle[] = {
      {"orientation", StyleSpec::Type::Choice, 0, "auto", kOrient},
      {"track", StyleSpec::Type::Number, 4.0, {}, {}, 1.0, 16.0},
      {"handle", StyleSpec::Type::Choice, 0, "bar", kHandles},
      {"origin", StyleSpec::Type::Number, 0.0, {}, {}, 0.0, 1.0},  // where the value fill starts, as the knob's (0.5: bipolar)
      // SI.4: marked positions, a small dot beside the groove at each (left of a vertical groove, above a horizontal
      // one): a list of travel positions 0 … 1 as `origin`'s, separated by spaces ("0.25 0.5 0.75": −100 %, 0, +100 % of
      // a linear ±200 % control). "": none.
      {"marks", StyleSpec::Type::Text, 0, ""},
      {"colour", StyleSpec::Type::Token, 0, "value"},
      {"readout", StyleSpec::Type::Choice, 0, "below", kReadouts},
      {"label", StyleSpec::Type::Text, 0, ""},
  };
  bool interactive() const noexcept override { return true; }
  uint32_t staticLayerCount() const noexcept override { return txt("marks", "").empty() ? 1 : 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override { return layer == 0 ? th.face.track : th.face.tick; }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const G g = geom();
    if (layer == 0) {
      p.roundedRect(g.groove, std::min(g.groove.x1 - g.groove.x0, g.groove.y1 - g.groove.y0) * 0.5f, ui::rgba(255, 255, 255));
      return;
    }
    // SI.4: the marks, clear of the handle (which reaches g.half + 3 from the centre line).
    std::array<float, kMaxMarks> m;
    const size_t n = marks(m);
    const float off = g.half + 5.5f;
    for (size_t i = 0; i < n; ++i) {
      const Vec2 c = at(g, m[i]);
      p.disc(g.vertical ? Vec2{c.x - off, c.y} : Vec2{c.x, c.y - off}, 1.1f, ui::rgba(255, 255, 255));
    }
  }
  // SI.4: the `marks` style's positions (at most kMaxMarks; what is not a number in 0 … 1 is left out).
  static constexpr size_t kMaxMarks = 16;
  size_t marks(std::array<float, kMaxMarks>& out) const noexcept {
    const std::string_view s = txt("marks", "");
    size_t n = 0;
    for (size_t i = 0; i < s.size() && n < kMaxMarks;) {
      if (s[i] == ' ' || s[i] == ',' || s[i] == '|') {
        ++i;
        continue;
      }
      size_t j = i;
      while (j < s.size() && s[j] != ' ' && s[j] != ',' && s[j] != '|') ++j;
      double v = 0.0;
      const auto r = std::from_chars(s.data() + i, s.data() + j, v);
      if (r.ec == std::errc{} && r.ptr == s.data() + j && v >= 0.0 && v <= 1.0) out[n++] = static_cast<float>(v);
      i = j;
    }
    return n;
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    const G g = geom();
    const double v = pos(t);
    const bool ok = editable(t);
    const Rgba accent = ok ? colour(th, "colour", "value", th.face.value) : ui::lerp(th.face.track, th.face.value, 0.35f);
    const Vec2 h = at(g, v);
    // The fill: from the origin (the travel's start; 0.5 on a bipolar control: nothing filled at its centre) to the handle.
    const Vec2 o = at(g, std::clamp(num("origin", 0.0), 0.0, 1.0));
    Rect fill = g.groove;
    if (g.vertical) fill.y0 = std::min(h.y, o.y), fill.y1 = std::max(h.y, o.y);
    else fill.x0 = std::min(h.x, o.x), fill.x1 = std::max(h.x, o.x);
    const float rr = std::min(g.groove.x1 - g.groove.x0, g.groove.y1 - g.groove.y0) * 0.5f;
    // GU.5: a cable drives the control — its modulation ring: an outline round the groove. MD.2: the focused cables'
    // depth bands beside the groove replace it while they show.
    if (!paintDepth(p, env) && binding() != nullptr && t.driven(*binding()))
      outlineRect(p, {g.groove.x0 - 2.5f, g.groove.y0 - 2.5f, g.groove.x1 + 2.5f, g.groove.y1 + 2.5f}, rr + 2.5f, 1.2f, th.face.valueDriven);
    if (fill.x1 - fill.x0 > 0.2f && fill.y1 - fill.y0 > 0.2f) p.roundedRect(fill, rr, accent);
    const bool hot = env.hovered || drag_;
    const Rgba cap = hot ? ui::lerp(th.face.handle, th.face.value, 0.35f) : th.face.handle;
    if (txt("handle", "bar") == "dot") {
      p.disc(h, rr + 3.0f, ui::mulAlpha(th.face.body, 0.9f));
      p.disc(h, rr + 2.0f, cap);
    } else if (g.vertical) {
      p.roundedRect({h.x - g.half - 3.0f, h.y - 3.0f, h.x + g.half + 3.0f, h.y + 3.0f}, 2.0f, ui::mulAlpha(th.face.body, 0.9f));
      p.roundedRect({h.x - g.half - 2.0f, h.y - 2.0f, h.x + g.half + 2.0f, h.y + 2.0f}, 1.5f, cap);
    } else {
      p.roundedRect({h.x - 3.0f, h.y - g.half - 3.0f, h.x + 3.0f, h.y + g.half + 3.0f}, 2.0f, ui::mulAlpha(th.face.body, 0.9f));
      p.roundedRect({h.x - 2.0f, h.y - g.half - 2.0f, h.x + 2.0f, h.y + g.half + 2.0f}, 1.5f, cap);
    }
    // LV.1: the lanes as ticks across the groove, a spread's range as a bar beside it (ValueElement::paintLanes).
    if (!env.ghost) paintLanes(p, t, lanes(g), accent, th.face.handle, 1.0f);
    const std::string& label = labelText(t);
    if (!label.empty()) p.textAligned({g.vertical ? desc_.w * 0.5f : 2.0f, 5.0f}, label, kLabelPx, th.face.ink, g.vertical ? 0.5f : 0.0f);
    if (txt("readout", "below") != "none" && binding() != nullptr)
      p.textAligned({g.vertical ? desc_.w * 0.5f : desc_.w - 2.0f, g.vertical ? desc_.h - 5.0f : 5.0f}, readoutText(t, v), kLabelPx,
                    ok ? accent : th.face.ink, g.vertical ? 0.5f : 1.0f);
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    noteGestures(e, t);
    if (wheelStep(e, t)) return true;
    if (e.kind == K::Down) {
      if (e.button != ui::PointerButton::Left || !editable(t)) return false;
      if (depthPress(e, t)) return true;  // MD.2: a press on a depth band: its depth (Alt: its polarity)
      if ((e.mods & ui::mod::kAlt) != 0 && arcCount_[0] != 0) return false;  // (Alt off the bands: the host's)
      if (spreadPress(e, t, lanes(geom()))) return true;  // LV.1: the spread tool's range drag
      if (e.clicks >= 2) {
        t.reset(*binding());
        return true;
      }
      startDrag(t, e, "Panel Slider");
      return true;
    }
    if (depthPointer(e, t)) return true;  // MD.2: the depth drag (the slider's length on screen = the whole travel)
    if (e.kind == K::Move && drag_) {
      const G g = geom();
      const float len = (g.vertical ? g.groove.y1 - g.groove.y0 : g.groove.x1 - g.groove.x0) * e.pxPerUnit;
      // LV.1: the range, not the value (along the groove: up / right wider; its length on screen = the whole range)
      if (spreadMove(e, t, len, g.vertical ? Vec2{0.0f, -1.0f} : Vec2{1.0f, 0.0f})) return true;
      t.setPosition(*binding(), quantise(t, g.vertical ? dragged(t, e, 0, 0.0f, 1.0f, len) : dragged(t, e, 0, 1.0f, 0.0f, len)));
      return true;
    }
    if (e.kind == K::Up && drag_) {
      endDrag(t);
      return true;
    }
    return false;
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override { return valueKey(e, t); }
  ui::Cursor cursor() const noexcept override { return geom().vertical ? ui::Cursor::ResizeNS : ui::Cursor::ResizeEW; }
  // DT.3: the groove and a little round it (its handle); its label and readout are the block's (a press there moves it),
  // as a knob's.
  bool hit(Vec2 l) const noexcept override {
    const G g = geom();
    constexpr float kPad = 6.0f;
    return (l.x >= g.groove.x0 - kPad && l.x <= g.groove.x1 + kPad && l.y >= g.groove.y0 - kPad && l.y <= g.groove.y1 + kPad) ||
           depthCovers(l);  // MD.2: and its bands
  }
  std::optional<ControlAnchor> anchor() const override {
    const G g = geom();
    return ControlAnchor{{(g.groove.x0 + g.groove.x1) * 0.5f, (g.groove.y0 + g.groove.y1) * 0.5f}, 0.0f, desc_.w * 0.5f};
  }

private:
  struct G {
    Rect groove;
    bool vertical;
    float half;
  };
  G geom() const noexcept {
    const std::string_view o = txt("orientation", "auto");
    G g{};
    g.vertical = o == "vertical" || (o == "auto" && desc_.h > desc_.w);
    const float tw = static_cast<float>(std::clamp(num("track", 4.0), 1.0, 16.0));
    g.half = tw * 0.5f;
    if (g.vertical) {
      const float cx = desc_.w * 0.5f;
      g.groove = {cx - g.half, 13.0f, cx + g.half, std::max(14.0f, desc_.h - 13.0f)};
    } else {
      const float cy = std::max(desc_.h * 0.5f + 4.0f, 14.0f);
      g.groove = {6.0f, cy - g.half, std::max(7.0f, desc_.w - 6.0f), cy + g.half};
    }
    return g;
  }
  static Vec2 at(const G& g, double v) noexcept {
    const float f = static_cast<float>(v);
    return g.vertical ? Vec2{(g.groove.x0 + g.groove.x1) * 0.5f, g.groove.y1 - (g.groove.y1 - g.groove.y0) * f}
                      : Vec2{g.groove.x0 + (g.groove.x1 - g.groove.x0) * f, (g.groove.y0 + g.groove.y1) * 0.5f};
  }
  std::string hint() const override { return " Drag along it (Shift: fine), double-click: default."; }
  // LV.1: the groove's centre line for the lanes' ticks; the spread's bar on the side away from the depth bands (left
  // of a vertical groove, above a horizontal one).
  static Track lanes(const G& g) noexcept {
    const Vec2 a = at(g, 0.0), b = at(g, 1.0);
    return Track{a, b, 2.0f * g.half, g.vertical ? Vec2{-1.0f, 0.0f} : Vec2{0.0f, -1.0f}};
  }
  // MD.2: the depth bands beside the groove (right of a vertical one, under a horizontal one), clear of the handle; a
  // drag along the groove sets the depth, its length on screen the whole travel (the slider's own law).
  std::optional<DepthTrack> depthTrack(size_t slot) const override {
    if (slot != 0) return std::nullopt;
    const G g = geom();
    const float off = g.half + 4.5f;
    if (g.vertical) {
      const float cx = (g.groove.x0 + g.groove.x1) * 0.5f;
      return DepthTrack::linear({cx, g.groove.y1}, {cx, g.groove.y0}, {1.0f, 0.0f}, off);
    }
    const float cy = (g.groove.y0 + g.groove.y1) * 0.5f;
    return DepthTrack::linear({g.groove.x0, cy}, {g.groove.x1, cy}, {0.0f, 1.0f}, off);
  }
};

// ---- number box ---------------------------------------------------------------------------------------------------

class Number final : public ValueElement {
public:
  // MX.21 (style `trace` ≥ 0): bindings 2 … are a trace tap's signals (pq/document/panel.h "Trace taps": the Math face's
  // one tap, the same signals as its scopes) and `trace` the slot of this number's own signal. While a cable replaces
  // the bound normal (PanelTarget::replaced: the Math module's typed B while In B is cabled) the box shows that
  // signal's LIVE value — the tap's newest sample, read from the window the face's scopes share (no read of its own) —
  // instead of the knob's own value, which is not played. Unbound slot 1 keeps ValueElement's second slot empty.
  explicit Number(const doc::PanelElement& d) : ValueElement(d) {
    const double slot = d.number("trace", -1.0);
    if (slot >= 0.0 && d.bindings.size() >= 4) {
      twin_.kind = "scope";
      twin_.bindings.assign(d.bindings.begin() + 2, d.bindings.end());
      traceSlot_ = static_cast<size_t>(slot);
      if (traceSlot_ >= twin_.bindings.size()) twin_.bindings.clear();
    }
  }
  ~Number() override { tail_.letGo(); }
  static constexpr StyleSpec kStyle[] = {
      {"colour", StyleSpec::Type::Token, 0, "value"},
      {"label", StyleSpec::Type::Text, 0, ""},
      {"size", StyleSpec::Type::Number, 8.5, {}, {}, 4.0, 32.0},
      // EQ.4b: the readout's own format: `decimals` ≥ 0 shows the value in its units with that many decimals (-1: the
      // control's readout, its unit included), between `prefix` and `suffix` ("Q 0.71", "×16").
      {"decimals", StyleSpec::Type::Number, -1.0, {}, {}, -1.0, 6.0},
      {"prefix", StyleSpec::Type::Text, 0, ""},
      {"suffix", StyleSpec::Type::Text, 0, ""},
      // AP.6: the text shown for the value 0 ("" : the value): a count where 0 means "no limit" (∞), a reference where it
      // means "the lowest".
      {"zero", StyleSpec::Type::Text, 0, ""},
      // MX.21: ≥ 0: the slot of the trace tap (bindings 2 …) whose live value the box shows while a cable replaces it.
      {"trace", StyleSpec::Type::Number, -1.0, {}, {}, -1.0, 31.0},
  };
  // bug-mod-ghost: a number's value is its text, and a ghost draws no text: no ghost (its box would only dim the text).
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  // AP.8b: a number is a visibility source by its value in its units (a count: the elements shown from n up list
  // the values n … max).
  std::optional<double> selection(const PanelTarget& t) const override {
    if (binding() == nullptr) return std::nullopt;
    const BoundInfo& i = bound(t);
    if (!i.valid) return std::nullopt;
    return dsp::evalCurveUnits(i.curve, std::clamp(pos(t), 0.0, 1.0));
  }
  bool interactive() const noexcept override { return true; }
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? ui::lerp(th.face.body, th.face.track, 0.5f) : th.face.frame;
  }
  // The readout shown (the style's format, else the control's own).
  std::string shownText(const PanelTarget& t, double position) const {
    const double decimals = num("decimals", -1.0);
    const std::string_view prefix = txt("prefix", ""), suffix = txt("suffix", "");
    const BoundInfo& i = bound(t);
    if (const std::string_view zero = txt("zero", ""); !zero.empty() && i.valid &&
        std::fabs(dsp::evalCurveUnits(i.curve, std::clamp(position, 0.0, 1.0))) < 1e-9)
      return std::string(zero);
    if (decimals < 0.0 || !i.valid) {
      if (prefix.empty() && suffix.empty()) return readoutText(t, position);
      return std::string(prefix) + readoutText(t, position) + std::string(suffix);
    }
    char b[48];
    std::snprintf(b, sizeof b, "%.*f", static_cast<int>(std::lround(decimals)), dsp::evalCurveUnits(i.curve, std::clamp(position, 0.0, 1.0)));
    return std::string(prefix) + b + std::string(suffix);
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rect r = box();
    if (layer == 0) p.roundedRect(r, 3.0f, ui::rgba(255, 255, 255));
    else outlineRect(p, r, 3.0f, 1.0f, ui::rgba(255, 255, 255));
  }
  // MX.21: the cable's live value while it replaces the bound normal (nullopt: none — not cabled, no tap, nothing yet).
  std::optional<double> liveValue(PanelTarget& t) const {
    if (twin_.bindings.empty() || binding() == nullptr || drag_ || typing_ || !t.replaced(*binding())) return std::nullopt;
    if (!tail_.held() && !tail_.hold(t, twin_)) return std::nullopt;
    const float x = tail_.newest(traceSlot_);
    if (!std::isfinite(x)) return std::nullopt;
    return static_cast<double>(x);
  }
  std::string liveText(const PanelTarget& t, double value) const {
    const double decimals = num("decimals", -1.0);
    const std::string_view prefix = txt("prefix", ""), suffix = txt("suffix", "");
    if (decimals < 0.0) return std::string(prefix) + t.formatValue(*binding(), value) + std::string(suffix);
    char b[48];
    std::snprintf(b, sizeof b, "%.*f", static_cast<int>(std::lround(decimals)), dsp::curveInput(bound(t).curve, value));
    return std::string(prefix) + b + std::string(suffix);
  }
  // What the box draws (test::numberText): the live value, else the knob's.
  std::string drawnText(PanelTarget& t) const {
    if (const std::optional<double> v = liveValue(t)) return liveText(t, *v);
    return shownText(t, pos(t));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    const Rect r = box();
    const bool ok = editable(t);
    Rgba accent = ok ? colour(th, "colour", "value", th.face.value) : th.face.ink;
    // MX.21: a cabled input's live value, in the signal colour (what plays, not the typed value).
    std::optional<double> live;
    if (!twin_.bindings.empty()) {
      probe_.seen(MetaFace::clockNow());
      live = liveValue(t);
      shown_ = live ? static_cast<float>(*live) : std::numeric_limits<float>::quiet_NaN();
      if (tail_.held() && (binding() == nullptr || !t.replaced(*binding()))) tail_.letGo();  // (the cable went)
    }
    // MX.5: a normal a cable replaces (the Math module's B while In B is cabled): the value dimmed, it is not played.
    if (live) accent = th.face.signal;
    else if (binding() != nullptr && t.replaced(*binding())) accent = ui::mulAlpha(th.face.ink, 0.35f);
    // TH.3: LED digits — the box a dark window (over its static fill), the digits in the value colour.
    if (th.style.readout == ui::Theme::ReadoutStyle::Led) ledWindow(p, th, {r.x0 + 1.0f, r.y0 + 1.0f, r.x1 - 1.0f, r.y1 - 1.0f});
    if (env.hovered || drag_ || typing_) outlineRect(p, r, 3.0f, 1.25f, typing_ ? th.circuit.selected : th.face.hover);
    const float px = static_cast<float>(std::clamp(num("size", 8.5), 4.0, 32.0));
    Vec2 c{(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f};
    // LV.1: the lanes' strip under the digits (they move up to clear it).
    if (paintStrip(p, t, accent, th.face.handle)) c.y -= std::min(2.0f, (r.y1 - r.y0) * 0.1f);
    if (typing_) {  // TI.1: caret, selection
      const float h = (r.y1 - r.y0) * 0.5f;
      text_.paint(p, th, {r.x0, c.y - h, r.x1, c.y + h}, {.px = px, .ink = th.face.ink});
    }
    else if (live) p.text(c, liveText(t, *live), px, accent);
    else if (const std::string range = rangeText(t, env.hovered || drag_); !range.empty())
      // BR17.J (ticket 2026-12-17_23-31-59): a spread number, hovered or dragged (or the spread tool on): the range its
      // lanes span, in units, in place of the value — as large as fits the box.
      p.text(c, range, std::max(4.5f, std::min(px, px * (r.x1 - r.x0 - 6.0f) / std::max(1.0f, p.textWidth(range, px)))), accent);
    else if (binding() != nullptr) p.text(c, shownText(t, pos(t)), px, accent);
    const std::string& label = labelText(t);
    if (!label.empty() && r.y0 > 6.0f) p.textAligned({r.x0, 4.5f}, label, kLabelPx, th.face.ink, 0.0f);
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    noteGestures(e, t);
    if (typing_ && text_.pointer(e)) return true;  // TI.1: a click / drag in the type-in edits it
    if (!typing_ && wheelStep(e, t)) return true;
    if (e.kind == K::Down) {
      if (e.button != ui::PointerButton::Left || !editable(t)) return false;
      if (typing_) return true;
      if (spreadPress(e, t, strip())) return true;  // LV.1: the spread tool's range drag (up: wider, as its value's)
      if (e.clicks >= 2) {  // SW.7 (SW-A-14): the default, as every value control (the first click's drag has ended)
        t.reset(*binding());
        return true;
      }
      if ((e.mods & ui::mod::kCtrl) != 0) {  // SW.7: Ctrl+click types a value (as Enter or a digit key)
        startTyping("");
        return true;
      }
      startDrag(t, e, "Panel Number");
      return true;
    }
    if (spreadMove(e, t, 300.0f * e.uiScale)) return true;  // LV.1: the range, not the value
    if (e.kind == K::Move && drag_) {
      const BoundInfo& i = bound(t);
      // A step per 6 px for a stepped value, else 300 px per range.
      const float per = i.steps >= 2 ? 6.0f * static_cast<float>(i.steps - 1) : 300.0f;
      t.setPosition(*binding(), quantise(t, dragged(t, e, 0, 0.0f, 1.0f, per * e.uiScale)));
      return true;
    }
    if (e.kind == K::Up && drag_) {
      endDrag(t);
      return true;
    }
    return false;
  }
  bool wantsText() const noexcept override { return typing_; }
  bool onText(const ui::TextEvent& e, PanelTarget&) override {
    if (!typing_) return false;
    text_.insert(e.text());
    return true;
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!typing_) {
      // SW.7: Enter or a digit types a value (the digit starts it), as the knob's type-in and ui::DragBox.
      if (keys_ && e.down && !e.repeat && (e.mods & ui::mod::kChordMask) == 0 && editable(t) && !drag_) {
        if (e.key == ui::key::kReturn) {
          endWheel(t);
          startTyping("");
          return true;
        }
        if ((e.key >= '0' && e.key <= '9') || e.key == '.' || e.key == '-') {
          endWheel(t);
          startTyping(std::string(1, static_cast<char>(e.key)));
          return true;
        }
      }
      return valueKey(e, t);
    }
    if (!e.down) return false;
    if (e.key == ui::key::kEscape) {
      typing_ = false;
      return true;
    }
    if (e.key == ui::key::kReturn) {
      commit(t);
      return true;
    }
    (void)text_.key(e, FaceTypeIn::clipboardOf(t.menuHost()));  // SW-A-27: caret, arrows, paste, UTF-8
    return true;  // the box holds the keys while typing
  }
  void focusLost(PanelTarget& t) override {
    if (typing_) commit(t);
  }
  ui::Cursor cursor() const noexcept override { return typing_ ? ui::Cursor::Text : ui::Cursor::ResizeNS; }
  bool dragging() const noexcept override { return ValueElement::dragging() || text_.selecting(); }
  // TI.1: the type-in's caret blink while typing (the host repaints this element only).
  bool update(double now) override { return text_.blink(now, typing_); }
  double nextWake() const noexcept override { return text_.blinkDue(typing_); }
  bool typing() const noexcept { return typing_; }
  // MX.21: the live value is the tap's (the face polls it with its scopes: one poll and a compare per displayed frame,
  // a repaint only when the shown value moved); let go when hidden. AQ.9: a value that stands still is not hidden (after
  // half a second of it the box let go, and showed the old value when the cable's moved again).
  bool pollVoices(PanelTarget& t) override {
    if (!tail_.held()) return false;
    const PaintProbe::Seen seen = probe_.poll(MetaFace::clockNow());
    if (seen == PaintProbe::Seen::Hidden) {
      tail_.letGo();
      return false;
    }
    if (!tail_.poll(t, twin_)) return seen == PaintProbe::Seen::Ask;
    const float x = tail_.newest(traceSlot_);
    return seen == PaintProbe::Seen::Ask || std::bit_cast<uint32_t>(x) != std::bit_cast<uint32_t>(shown_);
  }
  void bind(PanelTarget& /*t*/, FaceHost* host) override { tail_.attach(host); }
  void setShown(bool shown) override {
    if (!shown) tail_.letGo();
  }
  void stillShown() override { probe_.seen(MetaFace::clockNow()); }
  VoiceTapReader* voiceReader(PanelTarget& t) const override {
    if (twin_.bindings.empty() || binding() == nullptr || !t.replaced(*binding())) return nullptr;
    return tail_.reader(t, twin_);
  }
  bool animating() const noexcept override { return tail_.live(); }
  uint64_t liveKey(const PanelTarget& t) const override {
    if (twin_.bindings.empty()) return ValueElement::liveKey(t);
    // (the value slot as any number's; the tap's signals are not values: the shown live value instead)
    const uint64_t h = bindingsKey(t, std::span<const doc::Binding>(desc_.bindings).first(1)) ^ (0x9E3779B97F4A7C15ull * std::bit_cast<uint32_t>(shown_));
    return h == kAnyChange ? h - 1 : h;
  }

private:
  Rect box() const noexcept {
    const float top = labelRow() ? std::min(10.0f, desc_.h * 0.4f) : 0.0f;
    return {0.5f, top + 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
  }
  bool labelRow() const noexcept { return txt("label", "") != "-" && desc_.h >= 26.0f; }
  // LV.1: the number's MULTI-VALUE FORM (it has no track): a thin strip along the box's foot, the box's width the
  // travel — the spread's range a faint bar on it, the lanes a short tick each (off: a hollow dot; the lane shown on its
  // page: taller, in the ink), the box's outline in the accent while the spread tool is on. The range in units is the
  // hover info's (ValueElement::spreadText). true: there were ticks.
  Track strip() const noexcept {
    const Rect r = box();
    const float y = r.y1 - 3.5f;
    return Track{{r.x0 + 4.0f, y}, {r.x1 - 4.0f, y}, 1.0f, {0.0f, 1.0f}};
  }
  // BR17.J: "lo … hi" of the spread across the lanes (units), shown while `active` (hovered / dragged) or the spread
  // tool is on; "" when there is no spread.
  std::string rangeText(PanelTarget& t, bool active) const {
    const doc::Binding* b = binding();
    if (b == nullptr) return {};
    const std::optional<PanelTarget::SpreadBand> sb = t.spreadBand(*b);
    if (!sb || !(active || t.spreadTool(*b))) return {};
    return t.format(*b, std::clamp(sb->lo, 0.0, 1.0)) + " \xE2\x80\xA6 " + t.format(*b, std::clamp(sb->hi, 0.0, 1.0));
  }
  bool paintStrip(ui::FacePainter& p, PanelTarget& t, Rgba accent, Rgba ink) const {
    const doc::Binding* b = binding();
    if (b == nullptr) return false;
    PanelTarget::LaneTick ticks[doc::kMaxLaneTabs];
    const uint32_t n = t.laneTicks(*b, ticks, doc::kMaxLaneTabs);
    if (t.spreadTool(*b)) outlineRect(p, box(), 3.0f, 1.0f, ui::mulAlpha(accent, 0.6f));
    if (n == 0) return false;
    const Track k = strip();
    auto x = [&](double v) { return k.p0.x + (k.p1.x - k.p0.x) * static_cast<float>(std::clamp(v, 0.0, 1.0)); };
    const float y = k.p0.y;
    if (const std::optional<PanelTarget::SpreadBand> sb = t.spreadBand(*b)) {
      const float x0 = x(sb->lo), x1 = x(sb->hi);
      p.line({x0, y}, {std::max(x1, x0 + 0.5f), y}, 1.6f, ui::mulAlpha(accent, sb->lanePage ? 0.2f : 0.4f));
    }
    for (uint32_t i = 0; i < n; ++i) {
      const float xi = x(ticks[i].position);
      if (ticks[i].off) p.ring({xi, y}, 1.2f, 0.8f, ui::mulAlpha(ink, 0.7f));
      else if (ticks[i].shown) p.line({xi, y - 3.0f}, {xi, y + 2.0f}, 1.6f, ink);
      else p.line({xi, y - 2.0f}, {xi, y + 1.5f}, 1.0f, ui::mulAlpha(accent, 0.9f));
    }
    return true;
  }
  void commit(PanelTarget& t) {
    typing_ = false;
    const doc::Binding* b = binding();
    if (b == nullptr || text_.empty()) return;
    std::string_view typed = text_.text();  // (as the box shows it: its own words round the number are no unit)
    const std::string_view prefix = txt("prefix", ""), suffix = txt("suffix", "");
    if (!prefix.empty() && typed.starts_with(prefix)) typed.remove_prefix(prefix.size());
    if (!suffix.empty() && typed.ends_with(suffix)) typed.remove_suffix(suffix.size());
    if (const std::optional<double> p = t.parse(*b, typed)) t.setOnce(*b, *p, "Panel Value");
    else t.notice("'" + text_.text() + "' is not a value");
  }
  std::string hint() const override {
    return " Drag up / down (Shift: fine), double-click: the default, Ctrl+click or Enter: type a value.";
  }
  void startTyping(std::string first) {
    typing_ = true;
    text_.start(std::move(first));
  }
  bool typing_ = false;
  FaceTypeIn text_;  // SW-A-27
  // MX.21: the trace tap (a scope bound to its signals: the face's scopes' twin), this number's slot in it, the value
  // last drawn (NaN: the knob's).
  doc::PanelElement twin_;
  size_t traceSlot_ = 0;
  mutable TraceTail tail_;
  mutable float shown_ = std::numeric_limits<float>::quiet_NaN();
  PaintProbe probe_;
};

// ---- toggle / button ----------------------------------------------------------------------------------------------

class Toggle final : public ValueElement {
public:
  Toggle(doc::PanelElement d, bool momentary) : ValueElement(std::move(d)), momentary_(momentary) {}
  static constexpr StyleSpec kStyle[] = {
      {"look", StyleSpec::Type::Choice, 0, "switch", kToggleLooks},
      {"colour", StyleSpec::Type::Token, 0, "value"},
      {"text", StyleSpec::Type::Text, 0, ""},
      // PU.1: a glyph (paintGlyph at 1 on / 0 off) before the text; a button whose text is "-" shows the glyph alone.
      {"icon", StyleSpec::Type::Choice, 0, "none", kGlyphNames},
  };
  static constexpr StyleSpec kButtonStyle[] = {
      {"colour", StyleSpec::Type::Token, 0, "value"},
      {"text", StyleSpec::Type::Text, 0, ""},
      {"icon", StyleSpec::Type::Choice, 0, "none", kGlyphNames},  // PU.1
  };
  // bug-mod-ghost: a ghost only while the modulation has it in the other state (on / off): the same state drawn again
  // would only dim its label.
  void paintGhost(ui::FacePainter& p, const ElementEnv& env) override {
    if ((pos(*env.target) >= 0.5) != shownOn_) paintLive(p, env);
  }
  bool interactive() const noexcept override { return true; }
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return th.face.track; }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    if (switchLook()) {
      const Rect s = pill();
      p.roundedRect(s, (s.y1 - s.y0) * 0.5f, ui::rgba(255, 255, 255));
    } else {
      p.roundedRect({0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f}, 3.5f, ui::rgba(255, 255, 255));
    }
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    const bool on = pos(t) >= 0.5;
    if (!env.ghost) shownOn_ = on;
    const bool ok = editable(t);
    const Rgba accent = ok ? colour(th, "colour", "on", th.face.on) : ui::lerp(th.face.track, th.face.on, 0.35f);
    std::string label(txt("text", ""));
    if (label.empty()) label = labelText(t);
    const std::string_view icon = txt("icon", "none");
    if (label == "-" && icon != "none") label.clear();
    // PU.1: the glyph's box (h high, about 2:1) at x
    auto glyphAt = [&](float x, float cy, Rgba ink) {
      const float gh = std::clamp(desc_.h - 7.0f, 5.0f, 9.0f), gw = std::min(gh * 1.6f, desc_.w - 4.0f);
      return paintGlyph(p, icon, {x, cy - gh * 0.5f, x + gw, cy + gh * 0.5f}, ink, on ? 1.0f : 0.0f) ? gw : 0.0f;
    };
    if (switchLook()) {
      const Rect s = pill();
      const float rr = (s.y1 - s.y0) * 0.5f;
      if (on) p.roundedRect(s, rr, accent);
      if (env.hovered) outlineRect(p, s, rr, 1.0f, th.face.hover);
      const float cx = on ? s.x1 - rr : s.x0 + rr;
      p.disc({cx, (s.y0 + s.y1) * 0.5f}, rr - 1.5f, th.face.handle);
      const float gw = icon != "none" && !env.ghost ? glyphAt(s.x1 + 4.0f, (s.y0 + s.y1) * 0.5f, th.face.ink) : 0.0f;
      if (!label.empty()) p.textAligned({s.x1 + 4.0f + (gw > 0.0f ? gw + 3.0f : 0.0f), (s.y0 + s.y1) * 0.5f}, label, kLabelPx, th.face.ink, 0.0f);
    } else if (icon != "none") {
      const Rect r{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
      if (on) p.roundedRect(r, 3.5f, accent);
      if (env.hovered) outlineRect(p, r, 3.5f, 1.0f, th.face.hover);
      const Rgba ink = on ? th.face.body : th.face.ink;
      const float gh = std::clamp(desc_.h - 7.0f, 5.0f, 9.0f), gw = std::min(gh * 1.6f, desc_.w - 4.0f);
      const float tw = label.empty() ? 0.0f : p.textWidth(label, kLabelPx) + 3.0f;
      const float x0 = std::max(2.0f, (desc_.w - gw - tw) * 0.5f);
      if (!env.ghost) glyphAt(x0, desc_.h * 0.5f, ink);
      if (!label.empty()) p.textAligned({x0 + gw + 3.0f, desc_.h * 0.5f}, label, kLabelPx, ink, 0.0f);
    } else {
      const Rect r{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
      if (on) {
        p.roundedRect(r, 3.5f, accent);
        p.beginGlow();
        p.glow({desc_.w * 0.5f, desc_.h * 0.5f}, std::max(desc_.w, desc_.h) * 0.45f, ui::mulAlpha(accent, 0.22f));
        p.endGlow();
      }
      if (env.hovered) outlineRect(p, r, 3.5f, 1.0f, th.face.hover);
      p.text({desc_.w * 0.5f, desc_.h * 0.5f}, label, kLabelPx, on ? th.face.body : th.face.ink);
    }
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    const doc::Binding* b = binding();
    if (e.kind == K::Down) {
      if (e.button != ui::PointerButton::Left || !editable(t)) return false;
      if (momentary_) {  // pressed: on until released, one undo step
        startDrag(t, e, "Panel Button");
        t.setPosition(*b, 1.0);
        return true;
      }
      t.setOnce(*b, pos(t) >= 0.5 ? 0.0 : 1.0, "Panel Toggle");
      return true;
    }
    if (e.kind == K::Up && drag_) {
      t.setPosition(*b, 0.0);
      endDrag(t);
      return true;
    }
    return e.kind == K::Move && drag_;
  }
  std::optional<double> selection(const PanelTarget& t) const override {
    if (binding() == nullptr) return std::nullopt;
    return pos(t) >= 0.5 ? 1.0 : 0.0;
  }

private:
  bool switchLook() const noexcept { return !momentary_ && txt("look", "switch") == "switch"; }
  Rect pill() const noexcept {
    const float h = std::min(desc_.h - 1.0f, 12.0f), w = std::min(desc_.w - 1.0f, h * 2.0f);
    const float y0 = (desc_.h - h) * 0.5f;
    return {0.5f, y0, 0.5f + w, y0 + h};
  }
  std::string hint() const override { return momentary_ ? " Press: on while held." : " Click to switch."; }
  bool shownOn_ = false;  // bug-mod-ghost: the state the solid pass drew
  bool momentary_ = false;
};

// ---- menu ---------------------------------------------------------------------------------------------------------
// SM.17: look "radial" — a PILL showing the current item; a click opens the radial menu (pq/ui/radial_menu.h) centred on
// it with the element's items: "Category/Item" puts Item on the ring of Category (the pill shows "Item"), plain items sit
// on the first ring; the current item is opened to and marked; typing filters. A pick is the write the list makes
// (setOnce: one undo step). The wheel over the pill steps the value where the host allows value gestures (a run of
// notches is one step). Look "list" (the default) is the drop-down.
// SM.17: ITEMS FEWER THAN THE BINDING'S STEPS name its first steps (item k = step k), for menus and tabs alike: a
// control may offer only some of a setting's values (the Sampler's Warp in Slice mode: Off | Re-Pitch of seven). A
// stored value past the items shows as the last item — or, tabs style "beyond" = "first", as the first.

std::vector<std::string> choicesOf(const Element& e, const BoundInfo& i) {
  std::vector<std::string> items = splitItems(e.desc().text("items", ""));
  if (!items.empty()) return items;
  if (!i.choices.empty()) return i.choices;
  return {};
}
double indexPosition(size_t index, size_t count) noexcept {
  return count <= 1 ? 0.0 : static_cast<double>(index) / static_cast<double>(count - 1);
}
size_t positionIndex(double p, size_t count) noexcept {
  if (count <= 1) return 0;
  return static_cast<size_t>(std::clamp(std::lround(p * static_cast<double>(count - 1)), 0l, static_cast<long>(count - 1)));
}
// The positions the items are spread over: the binding's steps when it has more of them than there are items.
size_t itemSpan(const BoundInfo& i, size_t items) noexcept {
  return i.valid && i.steps >= 2 && static_cast<size_t>(i.steps) > items ? static_cast<size_t>(i.steps) : items;
}
// The item shown at position `p` (`beyondFirst`: a value past the items is the first item, else the last).
size_t itemAt(const BoundInfo& i, double p, size_t items, bool beyondFirst = false) noexcept {
  if (items == 0) return 0;
  const size_t k = positionIndex(p, itemSpan(i, items));
  return k < items ? k : beyondFirst ? 0 : items - 1;
}
double itemPosition(const BoundInfo& i, size_t index, size_t items) noexcept { return indexPosition(index, itemSpan(i, items)); }
// "Category/Item" → "Item" (the radial look's item name).
std::string_view itemName(std::string_view item) noexcept {
  const size_t s = item.find('/');
  return s == std::string_view::npos ? item : item.substr(s + 1);
}

constexpr std::array<std::string_view, 2> kMenuLooks = {"list", "radial"};

class MenuElement final : public ValueElement {
public:
  using ValueElement::ValueElement;
  static constexpr StyleSpec kStyle[] = {
      {"colour", StyleSpec::Type::Token, 0, "value"},
      {"items", StyleSpec::Type::Text, 0, ""},
      {"label", StyleSpec::Type::Text, 0, ""},
      {"look", StyleSpec::Type::Choice, 0, "list", kMenuLooks},  // SM.17
  };
  // bug-mod-ghost: a menu's value is its text: no ghost (as a number box).
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  bool interactive() const noexcept override { return true; }
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? ui::lerp(th.face.body, th.face.track, 0.5f) : th.face.frame;
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rect r = box();
    const float rad = corner(r);
    if (layer == 0) {
      p.roundedRect(r, rad, ui::rgba(255, 255, 255));
      return;
    }
    outlineRect(p, r, rad, 1.0f, ui::rgba(255, 255, 255));
    const float cy = (r.y0 + r.y1) * 0.5f;
    if (radial()) {  // a small ring: the choices open around the pill
      p.ring({r.x1 - rad - 0.5f, cy}, 2.2f, 1.0f, ui::rgba(255, 255, 255));
      return;
    }
    const float cx = r.x1 - 6.0f;  // the chevron
    p.line({cx - 2.5f, cy - 1.2f}, {cx, cy + 1.3f}, 1.1f, ui::rgba(255, 255, 255));
    p.line({cx, cy + 1.3f}, {cx + 2.5f, cy - 1.2f}, 1.1f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    const Rect r = box();
    const bool rad = radial();
    if (rad && *open_) outlineRect(p, r, corner(r), 1.5f, th.circuit.selected);
    else if (env.hovered) outlineRect(p, r, corner(r), 1.25f, th.face.hover);
    const BoundInfo& i = bound(t);
    const std::vector<std::string> items = choicesOf(*this, i);
    std::string shown;
    if (binding() != nullptr) shown = items.empty() ? readoutText(t, pos(t)) : items[itemAt(i, pos(t), items.size())];
    const Rgba ink = editable(t) ? colour(th, "colour", "value", th.face.value) : th.face.ink;
    if (rad) p.text({(r.x0 + r.x1) * 0.5f - 2.5f, (r.y0 + r.y1) * 0.5f}, itemName(shown), kLabelPx, ink);
    else p.textAligned({r.x0 + 5.0f, (r.y0 + r.y1) * 0.5f}, shown, kLabelPx, ink, 0.0f);
    const std::string& label = labelText(t);
    if (!label.empty() && r.y0 > 6.0f) p.textAligned({r.x0, 4.5f}, label, kLabelPx, th.face.ink, 0.0f);
  }
  uint64_t liveKey(const PanelTarget& t) const override {
    const uint64_t k = Element::liveKey(t);
    return k == kAnyChange ? k : mix(k, *open_ ? 2u : 1u);
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (radial()) {
      noteGestures(e, t);
      if (e.kind == FacePointer::Kind::Wheel) return wheelStep(e, t);
    }
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left || !editable(t)) return false;
    ui::Widget* host = t.menuHost();
    const doc::Binding* b = binding();
    const BoundInfo& info = bound(t);
    const std::vector<std::string> items = choicesOf(*this, info);
    if (host == nullptr || b == nullptr || items.empty()) return true;
    const size_t now = itemAt(info, pos(t), items.size());
    PanelTarget* target = &t;
    const doc::Binding bound = *b;
    if (radial()) {
      // Each item a leaf keyed by its whole text; its position worked out now (the pick handler touches only the target:
      // a pick may rebuild the panel, and this element with it).
      std::vector<ui::RadialItem> ring;
      std::vector<std::pair<std::string, double>> at;
      for (size_t k = 0; k < items.size(); ++k) {
        if (k < info.unavailable.size() && !info.unavailable[k].empty()) continue;  // VP.13a (review L10)
        const std::string_view name = itemName(items[k]);
        ui::RadialItem leaf = ui::RadialItem::leaf(items[k], std::string(name));
        at.emplace_back(items[k], itemPosition(info, k, items.size()));
        if (name.size() == items[k].size()) {
          ring.push_back(std::move(leaf));
          continue;
        }
        const std::string_view cat = std::string_view(items[k]).substr(0, items[k].size() - name.size() - 1);
        auto c = std::find_if(ring.begin(), ring.end(), [&](const ui::RadialItem& x) { return !x.children.empty() && x.label == cat; });
        if (c == ring.end()) {
          ring.push_back(ui::RadialItem::category(std::string(cat), {}));
          c = ring.end() - 1;
        }
        c->children.push_back(std::move(leaf));
      }
      const Rect r = box();
      const auto dev = [&](float x, float y) {
        return Vec2{e.device.x + (x - e.local.x) * e.pxPerUnit, e.device.y + (y - e.local.y) * e.pxPerUnit};
      };
      const Vec2 a = dev(r.x0, r.y0), z = dev(r.x1, r.y1);
      const ui::IRect anchor{static_cast<int32_t>(std::lround(a.x)), static_cast<int32_t>(std::lround(a.y)),
                             static_cast<int32_t>(std::lround(z.x - a.x)), static_cast<int32_t>(std::lround(z.y - a.y))};
      ui::RadialMenuOptions o;
      o.current = items[now];
      o.onPick = [target, bound, at = std::move(at)](std::string_view key) {
        for (const auto& [item, position] : at)
          if (item == key) {
            target->setOnce(bound, position, "Panel Menu");
            return;
          }
      };
      o.onClosed = [open = open_] { *open = false; };  // (the menu can outlive the element: the flag is shared)
      *open_ = ui::openRadialMenu(*host, anchor, std::move(ring), std::move(o)) != nullptr;
      return true;
    }
    std::vector<ui::MenuItem> menu;
    for (size_t k = 0; k < items.size(); ++k) {
      ui::MenuItem m = ui::MenuItem::item(items[k], [target, bound, p = itemPosition(info, k, items.size())] { target->setOnce(bound, p, "Panel Menu"); });
      m.checked = k == now;
      if (k < info.unavailable.size() && !info.unavailable[k].empty()) {  // VP.13a (review L10): greyed, with why
        m.enabled = false;
        m.label += " (" + info.unavailable[k] + ")";
      }
      menu.push_back(std::move(m));
    }
    (void)ui::openContextMenu(*host, e.device, std::move(menu));
    return true;
  }
  // (SW.U4: a list menu steps by the arrows only with the device-panel keys: keyboard focus, a press in a PanelHost)
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override { return (radial() || keys_) && valueKey(e, t); }
  std::optional<double> selection(const PanelTarget& t) const override {
    if (binding() == nullptr) return std::nullopt;
    const size_t own = itemCount(txt("items", ""));
    return static_cast<double>(itemAt(bound(t), pos(t), std::max<size_t>(own != 0 ? own : bound(t).choices.size(), 2)));
  }

private:
  bool radial() const noexcept { return txt("look", "list") == "radial"; }
  float corner(const Rect& r) const noexcept { return radial() ? (r.y1 - r.y0) * 0.5f : 3.0f; }
  Rect box() const noexcept {
    const float top = txt("label", "") != "-" && desc_.h >= 26.0f ? std::min(10.0f, desc_.h * 0.4f) : 0.0f;
    return {0.5f, top + 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
  }
  std::string hint() const override { return radial() ? " Click to choose (type to search)." : " Click to choose."; }
  std::shared_ptr<bool> open_ = std::make_shared<bool>(false);
};

// ---- XY pad -------------------------------------------------------------------------------------------------------

class XyPad final : public ValueElement {
public:
  using ValueElement::ValueElement;
  static constexpr StyleSpec kStyle[] = {
      {"colour", StyleSpec::Type::Token, 0, "value"},
      {"grid", StyleSpec::Type::Number, 4.0, {}, {}, 0.0, 16.0},
  };
  bool interactive() const noexcept override { return true; }
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? ui::lerp(th.face.body, th.face.track, 0.35f) : th.face.track;
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rect r = pad();
    const Rgba w = ui::rgba(255, 255, 255);
    if (layer == 0) {
      p.roundedRect(r, 4.0f, w);
      return;
    }
    const int n = static_cast<int>(std::clamp(num("grid", 4.0), 0.0, 16.0));
    for (int k = 1; k < n; ++k) {
      const float fx = r.x0 + (r.x1 - r.x0) * static_cast<float>(k) / static_cast<float>(n);
      const float fy = r.y0 + (r.y1 - r.y0) * static_cast<float>(k) / static_cast<float>(n);
      p.line({fx, r.y0 + 1.0f}, {fx, r.y1 - 1.0f}, 0.75f, ui::mulAlpha(w, 0.6f));
      p.line({r.x0 + 1.0f, fy}, {r.x1 - 1.0f, fy}, 0.75f, ui::mulAlpha(w, 0.6f));
    }
    outlineRect(p, r, 4.0f, 1.0f, w);
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    const Rect r = pad();
    const Vec2 h = handle(t);
    const Rgba accent = colour(th, "colour", "value", th.face.value);
    p.line({h.x, r.y0 + 1.0f}, {h.x, r.y1 - 1.0f}, 1.0f, ui::mulAlpha(accent, 0.5f));
    p.line({r.x0 + 1.0f, h.y}, {r.x1 - 1.0f, h.y}, 1.0f, ui::mulAlpha(accent, 0.5f));
    p.beginGlow();
    p.glow(h, 10.0f, ui::mulAlpha(th.face.glow, env.hovered || drag_ ? 0.5f : 0.3f));
    p.endGlow();
    p.disc(h, 4.0f, accent);
    p.disc(h, 1.8f, th.face.handle);
    paintDepth(p, env, 0);  // MD.2: x's bands along the bottom edge, y's up the left edge
    paintDepth(p, env, 1);
    if (!env.ghost)  // LV.1: x's lanes as ticks along the bottom edge, y's up the left edge, their ranges inside
      for (size_t slot = 0; slot < 2; ++slot) paintLanes(p, t, lanes(slot), accent, th.face.handle, 1.0f, slot);
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    if (e.kind == K::Down) {
      if (e.button != ui::PointerButton::Left || !editable(t, 0)) return false;
      if (depthPress(e, t)) return true;  // MD.2
      if ((e.mods & ui::mod::kAlt) != 0 && (arcCount_[0] != 0 || arcCount_[1] != 0)) return false;
      // LV.1: the spread tool's range drag: x's range by the horizontal drag, y's by the vertical (one gesture).
      const bool sx = spreadPress(e, t, lanes(0), 0);
      if (spreadPress(e, t, lanes(1), 1) || sx) return true;
      startDrag(t, e, "Panel XY");
      if (const doc::Binding* by = binding(1)) t.begin(*by, "Panel XY");
      jump(t, e.local);  // the handle goes where it was pressed
      return true;
    }
    if (depthPointer(e, t)) return true;  // MD.2: the depth drag (the pad's width / height on screen: the whole travel)
    if (spread_ && e.kind == K::Move) {  // LV.1: the ranges, not the values (the pad's width / height: the whole range)
      const Rect r = pad();
      spreadMove(e, t, (r.x1 - r.x0) * e.pxPerUnit, {1.0f, 0.0f}, 0);
      spreadMove(e, t, (r.y1 - r.y0) * e.pxPerUnit, {0.0f, -1.0f}, 1);
      return true;
    }
    if (e.kind == K::Move && drag_) {
      jump(t, e.local);
      return true;
    }
    if (e.kind == K::Up && drag_) {
      endDrag(t);
      return true;
    }
    return false;
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Crosshair; }

private:
  Rect pad() const noexcept { return {0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f}; }
  Vec2 handle(const PanelTarget& t) const {
    const Rect r = pad();
    return {r.x0 + (r.x1 - r.x0) * static_cast<float>(pos(t, 0)), r.y1 - (r.y1 - r.y0) * static_cast<float>(pos(t, 1))};
  }
  void jump(PanelTarget& t, Vec2 l) {
    const Rect r = pad();
    const double x = std::clamp(static_cast<double>((l.x - r.x0) / std::max(1.0f, r.x1 - r.x0)), 0.0, 1.0);
    const double y = std::clamp(static_cast<double>((r.y1 - l.y) / std::max(1.0f, r.y1 - r.y0)), 0.0, 1.0);
    if (const doc::Binding* bx = binding(0)) t.setPosition(*bx, quantise(t, x, 0));
    if (const doc::Binding* by = binding(1)) t.setPosition(*by, quantise(t, y, 1));
  }
  std::string hint() const override { return " Drag the handle: x and y."; }
  // LV.1: x's lanes along the bottom edge, y's up the left one (their bars inside the pad).
  Track lanes(size_t slot) const noexcept {
    const Rect r = pad();
    if (slot == 0) return Track{{r.x0, r.y1 - 2.5f}, {r.x1, r.y1 - 2.5f}, 2.0f, {0.0f, -1.0f}};
    return Track{{r.x0 + 2.5f, r.y1}, {r.x0 + 2.5f, r.y0}, 2.0f, {1.0f, 0.0f}};
  }
  // MD.2: inside the pad, x's bands along its bottom edge, y's up its left edge.
  std::optional<DepthTrack> depthTrack(size_t slot) const override {
    const Rect r = pad();
    if (slot == 0) return DepthTrack::linear({r.x0, r.y1}, {r.x1, r.y1}, {0.0f, -1.0f}, 3.5f);
    if (slot == 1) return DepthTrack::linear({r.x0, r.y1}, {r.x0, r.y0}, {1.0f, 0.0f}, 3.5f);
    return std::nullopt;
  }
};

// ---- label / shape --------------------------------------------------------------------------------------------------

class Label final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"text", StyleSpec::Type::Text, 0, ""},
      {"size", StyleSpec::Type::Number, 9.0, {}, {}, 3.0, 64.0},
      {"align", StyleSpec::Type::Choice, 0, "centre", kAligns},
      {"colour", StyleSpec::Type::Token, 0, "ink"},
  };
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    std::string s(txt("text", ""));
    if (s.empty()) s = labelText(*env.target);
    const std::string_view a = txt("align", "centre");
    const float align = a == "left" ? 0.0f : a == "right" ? 1.0f : 0.5f;
    p.textAligned({desc_.w * align, desc_.h * 0.5f}, s, static_cast<float>(std::clamp(num("size", 9.0), 3.0, 64.0)),
                  colour(*env.theme, "colour", "ink", env.theme->face.ink), align);
  }
};

class Shape final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"shape", StyleSpec::Type::Choice, 0, "round", kShapes},
      {"fill", StyleSpec::Type::Token, 0, "track"},
      {"stroke", StyleSpec::Type::Token, 0, "frame"},
      {"radius", StyleSpec::Type::Number, 6.0, {}, {}, 0.0, 256.0},
      {"thickness", StyleSpec::Type::Number, 1.0, {}, {}, 0.0, 32.0},
      {"opacity", StyleSpec::Type::Number, 1.0, {}, {}, 0.0, 1.0},
      {"plate", StyleSpec::Type::Number, 0.0, {}, {}, 0.0, 1.0},  // GU.7: at the bottom, the panel's plate takes its corner
  };
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    const float a = static_cast<float>(std::clamp(num("opacity", 1.0), 0.0, 1.0));
    if (layer == 0) return txt("fill", "track") == "none" ? 0u : ui::mulAlpha(colour(th, "fill", "track", th.face.track), a);
    return txt("stroke", "frame") == "none" ? 0u : ui::mulAlpha(colour(th, "stroke", "frame", th.face.frame), a);
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rgba w = ui::rgba(255, 255, 255);
    const std::string_view s = txt("shape", "round");
    const float t = static_cast<float>(std::clamp(num("thickness", 1.0), 0.0, 32.0));
    const Rect r{t * 0.5f, t * 0.5f, desc_.w - t * 0.5f, desc_.h - t * 0.5f};
    const float rad = s == "rect" ? 0.0f : static_cast<float>(std::clamp(num("radius", 6.0), 0.0, 256.0));
    if (s == "line") {
      if (layer == 1) p.line({0.0f, desc_.h * 0.5f}, {desc_.w, desc_.h * 0.5f}, std::max(0.5f, t), w);
      return;
    }
    if (s == "circle") {
      const Vec2 c{desc_.w * 0.5f, desc_.h * 0.5f};
      const float rr = std::min(desc_.w, desc_.h) * 0.5f - t * 0.5f;
      if (layer == 0) p.disc(c, rr, w);
      else if (t > 0.0f) p.ring(c, rr, t, w);
      return;
    }
    if (s == "ellipse") {  // SM.9: filling the rect (an oval plate)
      const Vec2 c{desc_.w * 0.5f, desc_.h * 0.5f};
      const float rx = std::max(0.5f, desc_.w * 0.5f - t * 0.5f), ry = std::max(0.5f, desc_.h * 0.5f - t * 0.5f);
      if (layer == 0) ellipseDisc(p, c, rx, ry, w);
      else if (t > 0.0f) ellipseRing(p, c, rx, ry, t, w);
      return;
    }
    if (layer == 0) p.roundedRect(r, rad, w);
    else if (t > 0.0f) outlineRect(p, r, rad, t, w);
  }
  // EQ.4: a shape bound to a group (a Panel binding: the EQ's band columns) lights up while that group is the panel's
  // selected one (a node picked on a response display).
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const doc::Binding* b = binding();
    if (b == nullptr || b->kind != doc::BindingKind::Panel || env.target == nullptr || !b->device.valid() ||
        env.target->selectedGroup() != b->device)
      return;
    const float rad = txt("shape", "round") == "rect" ? 0.0f : static_cast<float>(std::clamp(num("radius", 6.0), 0.0, 256.0));
    const Rect r{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
    p.roundedRect(r, rad, ui::mulAlpha(env.theme->device.response, 0.07f));
    outlineRect(p, r, rad, 1.2f, ui::mulAlpha(env.theme->device.response, 0.75f));
  }
  bool hit(Vec2) const noexcept override { return false; }  // a decoration: presses go through it
  // GU.5b: a circle at the bottom of a panel makes the panel round.
  std::optional<FaceShape> outline() const noexcept override {
    if (num("plate", 0.0) >= 0.5 && txt("shape", "round") == "round")  // GU.7: the plate's corner (a rounded rect)
      return FaceShape{false, {desc_.w * 0.5f, desc_.h * 0.5f}, static_cast<float>(std::clamp(num("radius", 6.0), 0.0, 256.0))};
    const std::string_view s = txt("shape", "round");
    if (s != "circle" && s != "ellipse") return std::nullopt;
    const float t = static_cast<float>(std::clamp(num("thickness", 1.0), 0.0, 32.0));
    if (s == "ellipse")  // SM.9: an oval panel
      return FaceShape{true, {desc_.w * 0.5f, desc_.h * 0.5f}, std::max(0.5f, desc_.w * 0.5f - t * 0.5f), std::max(0.5f, desc_.h * 0.5f - t * 0.5f)};
    return FaceShape{true, {desc_.w * 0.5f, desc_.h * 0.5f}, std::min(desc_.w, desc_.h) * 0.5f - t * 0.5f};
  }
};

// ---- SM.9: fold (a section header) ----------------------------------------------------------------------------------
// A chevron (down: open, right: folded) and the section's title, a hairline under the row. A click folds / unfolds its
// section (pq/document/panel.h foldLayout): view state through the target (PanelTarget::setFoldOpen), never an edit.
// Its selection is 1 open / 0 folded, so a visibility condition can follow it too.
// SM.10: look "chevron" — an EXPAND chevron alone, centred (down: folded, "more below"; up: open), no title or line: the
// Sampler's closed face grows its settings out of it.
// AR.4: look "band" — NO header at all (nothing drawn, no press): a layout band alone. With a visibility condition its
// section is taken out of a fit panel while the condition fails (the arpeggiator's step lanes: a lane switched off
// is only its name strip; the lane's element spans the band and shrinks by it).
// (DS.3's look "side" went with DF.2: the Drum Sequencer's drum values open below the grid out of a "chevron".)
constexpr std::array<std::string_view, 3> kFoldLooks = {"header", "chevron", "band"};
class Fold final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"look", StyleSpec::Type::Choice, 0, "header", kFoldLooks},
      {"title", StyleSpec::Type::Text, 0, "Section"},
      {"open", StyleSpec::Type::Number, 1.0, {}, {}, 0.0, 1.0},  // the default (until the user folds it)
      {"size", StyleSpec::Type::Number, 8.0, {}, {}, 3.0, 64.0},
      {"colour", StyleSpec::Type::Token, 0, "ink"},
      // PU.1: the INDICATOR — element ids ("12|17") whose value, when not zero in its units (an amount off its detent, a
      // switch on), lights a dot beside the title while the section is folded: nothing folded away changes the sound
      // unseen.
      {"lit", StyleSpec::Type::Text, 0, ""},
  };
  void linkPeers(std::span<const std::unique_ptr<Element>> all) override {
    peers_.clear();
    for (const std::string& s : splitItems(txt("lit", ""))) {
      uint32_t id = 0;
      if (std::from_chars(s.data(), s.data() + s.size(), id).ec != std::errc{} || id == 0) continue;
      for (const std::unique_ptr<Element>& e : all)
        if (e->id() == id && e.get() != this) peers_.push_back(e.get());
    }
  }
  // PU.1: whether a "lit" peer's value is not zero now.
  bool lit(const PanelTarget& t) const {
    for (const Element* e : peers_) {
      const doc::Binding* b = e->binding();
      if (b == nullptr) continue;
      const BoundInfo& i = t.info(*b);
      if (i.valid && std::fabs(dsp::evalCurve(i.curve, t.position(*b))) > 1e-6) return true;
    }
    return false;
  }
  bool open(const PanelTarget& t) const { return t.foldOpen(desc_.id).value_or(doc::foldOpenByDefault(desc_)); }
  bool band() const noexcept { return txt("look", "header") == "band"; }
  bool interactive() const noexcept override { return !band(); }
  bool hit(Vec2 l) const noexcept override { return !band() && Element::hit(l); }
  bool chevron() const { return txt("look", "header") == "chevron"; }
  uint32_t staticLayerCount() const noexcept override { return chevron() || band() ? 0 : 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return ui::mulAlpha(th.face.frame, 0.8f); }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    p.line({1.0f, desc_.h - 0.5f}, {desc_.w - 1.0f, desc_.h - 0.5f}, 1.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    if (band()) return;
    const bool o = open(*env.target);
    if (chevron()) {  // SM.10: a chevron stroke, pointing down while folded (there is more), up while open
      const float cx = desc_.w * 0.5f, cy = desc_.h * 0.5f;
      const float s = std::min(desc_.w * 0.32f, desc_.h * 0.36f), dy = (o ? -1.0f : 1.0f) * s * 0.5f;
      const Rgba ink = colour(th, "colour", "ink", th.face.ink);
      if (env.hovered) p.roundedRect({0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f}, 3.0f, ui::mulAlpha(th.face.hover, 0.45f));
      const Vec2 pts[3] = {{cx - s, cy - dy}, {cx, cy + dy}, {cx + s, cy - dy}};
      p.polyline(pts, 1.3f, ui::mulAlpha(ink, env.hovered ? 1.0f : 0.8f));
      if (!o && lit(*env.target)) litDot(p, th, {cx + s + 3.5f, cy});  // PU.1
      return;
    }
    const float px = static_cast<float>(std::clamp(num("size", 8.0), 3.0, 64.0));
    const float cy = (desc_.h - 1.0f) * 0.5f, s = std::min(px * 0.42f, cy), cx = 2.0f + s;
    if (env.hovered) p.roundedRect({0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 1.5f}, 3.0f, ui::mulAlpha(th.face.hover, 0.35f));
    const Rgba ink = colour(th, "colour", "ink", th.face.ink);
    if (o) p.triangle({cx - s, cy - s * 0.55f}, {cx + s, cy - s * 0.55f}, {cx, cy + s * 0.65f}, ink);
    else p.triangle({cx - s * 0.55f, cy - s}, {cx + s * 0.65f, cy}, {cx - s * 0.55f, cy + s}, ink);
    const std::string_view title = txt("title", "Section");
    p.textAligned({cx + s + 4.0f, cy}, title, px, ink, 0.0f);
    if (!o && lit(*env.target)) litDot(p, th, {cx + s + 4.0f + p.textWidth(title, px) + 5.0f, cy});  // PU.1
  }
  uint64_t liveKey(const PanelTarget& t) const override {
    const bool o = open(t);
    return mix(0x464F4C44ull, (o ? 1u : 2u) | (!o && lit(t) ? 4u : 0u));
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    t.setFoldOpen(desc_.id, !open(t));
    return true;
  }
  std::optional<double> selection(const PanelTarget& t) const override { return open(t) ? 1.0 : 0.0; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    if (chevron()) {
      title = open(t) ? "Collapse" : "Expand";
      body = open(t) ? "Click to fold the settings away." : "Click to show the settings.";
      return;
    }
    title = std::string(txt("title", "Section"));
    body = open(t) ? "Click to fold the section." : "Click to unfold the section.";
    if (!open(t) && lit(t)) body += " The lit dot: a control in it is on.";  // PU.1
  }

private:
  // PU.1: the indicator, a small glowing dot in the value colour.
  static void litDot(ui::FacePainter& p, const ui::Theme& th, Vec2 c) {
    p.disc(c, 3.2f, ui::mulAlpha(th.face.value, 0.3f));
    p.disc(c, 2.0f, th.face.value);
  }
  std::vector<const Element*> peers_;  // PU.1: the "lit" elements (linkPeers)
};

// ---- tabs ---------------------------------------------------------------------------------------------------------

// LF.1: "icons" (the glyph alone; an item without one: its text); PU.1: "both" (the glyph, then the name).
constexpr std::array<std::string_view, 3> kTabLooks = {"text", "icons", "both"};

// LF.1: the glyph named `name` in cell `c` (paintGlyph at kGlyphRest, about 2:1 and at most 8 high, centred). False:
// no such glyph (the caller writes the text). PU.1: `left` puts it at the cell's left (look "both": the name follows).
Rect tabGlyphBox(const Rect& c, bool left) noexcept {
  const float h = std::min(c.height() - 5.0f, 8.0f), w = std::min(c.width() - 6.0f, 2.2f * h);
  const float x0 = left ? c.x0 + 4.0f : (c.x0 + c.x1 - w) * 0.5f, cy = (c.y0 + c.y1) * 0.5f;
  return {x0, cy - h * 0.5f, x0 + w, cy + h * 0.5f};
}
bool tabGlyph(ui::FacePainter& p, std::string_view name, const Rect& c, Rgba ink) {
  return paintGlyph(p, name, tabGlyphBox(c, false), ink, kGlyphRest);
}

class Tabs final : public ValueElement {
public:
  using ValueElement::ValueElement;
  static constexpr StyleSpec kStyle[] = {
      {"items", StyleSpec::Type::Text, 0, "A|B"},
      {"colour", StyleSpec::Type::Token, 0, "value"},
      {"default", StyleSpec::Type::Number, 0.0, {}, {}, 0.0, 64.0},
      // SM.17: what a stored value past the items shows as (items fewer than the binding's steps: see the menu).
      {"beyond", StyleSpec::Type::Choice, 0, "last", kBeyond},
      // LF.1: "icons": an item naming a glyph (paintGlyph: the LFO's shapes, "note", …) is drawn as it, others as text.
      // PU.1: "both": the glyph, the item's name beside it.
      {"look", StyleSpec::Type::Choice, 0, "text", kTabLooks},
      // PU.1: the glyph of each item ("notches|comb|double"; "" or missing: the item's own name names it).
      {"icons", StyleSpec::Type::Text, 0, ""},
  };
  explicit Tabs(doc::PanelElement d) : ValueElement(std::move(d)) { local_ = std::max(0.0, std::round(num("default", 0.0))); }
  // bug-mod-ghost: a ghost only while the modulation selects another tab.
  void paintGhost(ui::FacePainter& p, const ElementEnv& env) override {
    if (selection(*env.target).value_or(0.0) != shownSel_) paintLive(p, env);
  }
  bool interactive() const noexcept override { return true; }
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return ui::lerp(th.face.body, th.face.track, 0.6f); }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    const size_t n = items().size();
    for (size_t k = 0; k < n; ++k) p.roundedRect(cell(k, n), 3.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const std::vector<std::string> it = items();
    const size_t sel = static_cast<size_t>(selection(*env.target).value_or(0.0));
    if (!env.ghost) shownSel_ = selection(*env.target).value_or(0.0);
    const Rgba accent = colour(th, "colour", "on", th.face.on);
    for (size_t k = 0; k < it.size(); ++k) {
      const Rect c = cell(k, it.size());
      if (k == sel) p.roundedRect(c, 3.0f, accent);
      else if (env.hovered && static_cast<int32_t>(k) == hoverCell_) outlineRect(p, c, 3.0f, 1.0f, th.face.hover);
      const Rgba ink = k == sel ? th.face.body : th.face.ink;
      const std::string_view g = glyphOf(it, k);
      if (both()) {  // PU.1: the glyph, then the name (centred together)
        const Rect box = tabGlyphBox(c, true);
        const float tw = p.textWidth(it[k], kLabelPx), gw = box.width() + 3.0f;
        const float x0 = std::max(c.x0 + 3.0f, (c.x0 + c.x1 - gw - tw) * 0.5f);
        if (paintGlyph(p, g, {x0, box.y0, x0 + box.width(), box.y1}, ink, kGlyphRest))
          p.textAligned({x0 + gw, (c.y0 + c.y1) * 0.5f}, it[k], kLabelPx, ink, 0.0f);
        else
          p.text({(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f}, it[k], kLabelPx, ink);
      } else if (!icons() || !tabGlyph(p, g, c, ink)) {
        p.text({(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f}, it[k], kLabelPx, ink);
      }
    }
  }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    ValueElement::describe(t, title, body);
    const std::vector<std::string> it = items();
    if (icons() && !both() && hoverCell_ >= 0 && static_cast<size_t>(hoverCell_) < it.size()) {  // (an icon names itself)
      std::string name = it[static_cast<size_t>(hoverCell_)];
      for (size_t i = 0; i < name.size(); ++i)
        if (i == 0 || name[i - 1] == ' ') name[i] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[i])));
      title += title.empty() ? name : ": " + name;
    }
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    const std::vector<std::string> it = items();
    if (e.kind == FacePointer::Kind::Move && !drag_) {
      const int32_t h = cellAt(e.local, it.size());
      const bool changed = h != hoverCell_;
      hoverCell_ = h;
      return changed;
    }
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    const int32_t k = cellAt(e.local, it.size());
    if (k < 0) return false;
    if (const doc::Binding* b = binding()) {
      if (editable(t)) t.setOnce(*b, itemPosition(bound(t), static_cast<size_t>(k), it.size()), "Panel Tab");
    } else {
      local_ = static_cast<double>(k);
    }
    return true;
  }
  std::optional<double> selection(const PanelTarget& t) const override {
    const size_t n = std::max<size_t>(itemCount(txt("items", "A|B")), 1);
    if (binding() != nullptr) return static_cast<double>(itemAt(bound(t), pos(t), n, txt("beyond", "last") == "first"));
    return std::min(local_, static_cast<double>(n - 1));
  }
  void setLocalSelection(double v) override { local_ = v; }
  // SW.U4: the arrows move to the next / previous tab (Right / Down: next), bound or not; one undo step each.
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!e.down || (e.mods & ui::mod::kChordMask) != 0) return false;
    const int dir = e.key == ui::key::kRight || e.key == ui::key::kDown ? 1 : e.key == ui::key::kLeft || e.key == ui::key::kUp ? -1 : 0;
    if (dir == 0) return false;
    const std::vector<std::string> it = items();
    const int n = static_cast<int>(it.size());
    const int k = std::clamp(static_cast<int>(selection(t).value_or(0.0)) + dir, 0, n - 1);
    if (const doc::Binding* b = binding()) {
      if (!editable(t)) return false;
      t.setOnce(*b, itemPosition(bound(t), static_cast<size_t>(k), it.size()), "Panel Tab");
    } else {
      local_ = static_cast<double>(k);
    }
    return true;
  }

private:
  std::vector<std::string> items() const {
    std::vector<std::string> v = splitItems(txt("items", "A|B"));
    if (v.empty()) v.emplace_back("A");
    return v;
  }
  Rect cell(size_t k, size_t n) const noexcept {
    const float gap = 2.0f, w = (desc_.w - gap * static_cast<float>(n - 1)) / static_cast<float>(n);
    const float x0 = static_cast<float>(k) * (w + gap);
    return {x0, 0.5f, x0 + w, desc_.h - 0.5f};
  }
  int32_t cellAt(Vec2 l, size_t n) const noexcept {
    for (size_t k = 0; k < n; ++k) {
      const Rect c = cell(k, n);
      if (l.x >= c.x0 && l.x <= c.x1 && l.y >= c.y0 && l.y <= c.y1) return static_cast<int32_t>(k);
    }
    return -1;
  }
  std::string hint() const override { return " Click a tab."; }
  bool icons() const noexcept { return txt("look", "text") == "icons"; }
  bool both() const noexcept { return txt("look", "text") == "both"; }
  // PU.1: item k's glyph: the "icons" field's k-th name, else the item's own.
  std::string_view glyphOf(const std::vector<std::string>& it, size_t k) const {
    glyphs_ = splitItems(txt("icons", ""));
    return k < glyphs_.size() && !glyphs_[k].empty() ? std::string_view(glyphs_[k]) : std::string_view(it[k]);
  }
  mutable std::vector<std::string> glyphs_;
  double local_ = 0.0;
  double shownSel_ = 0.0;  // bug-mod-ghost: the tab the solid pass drew
  int32_t hoverCell_ = -1;
};

// ---- mod source -----------------------------------------------------------------------------------------------------

class ModSource final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {"colour", StyleSpec::Type::Token, 0, "signal"},
      {"label", StyleSpec::Type::Text, 0, ""},
  };
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return th.face.jackRing; }
  void paintStatic(ui::FacePainter& p, uint32_t) const override { p.ring(centre(), radius(), 1.5f, ui::rgba(255, 255, 255)); }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const Rgba c = colour(th, "colour", "signal", th.face.signal);
    p.disc(centre(), radius() * 0.55f, c);
    if (env.hovered) {
      p.beginGlow();
      p.glow(centre(), radius() * 2.2f, ui::mulAlpha(c, 0.35f));
      p.endGlow();
    }
    std::string label(txt("label", ""));
    if (label.empty())
      if (const doc::Binding* b = binding()) label = b->name;
    if (label != "-" && !label.empty() && desc_.h >= 2.0f * radius() + 9.0f)
      p.text({desc_.w * 0.5f, desc_.h - 4.5f}, label, kLabelPx - 1.0f, th.face.ink);
  }
  void describe(const PanelTarget&, std::string& title, std::string& body) const override {
    const doc::Binding* b = binding();
    title = "Modulation source";
    body = b != nullptr ? "The output '" + b->name + "' of a block in the group. Drag it onto a control of the panel: the "
                                                     "cable from this output into that control (one undo step)."
                        : "Not bound to an output.";
  }
  // GU.5: bound to an output, a drag from the handle onto a control makes the cable (GroupPanelFace).
  bool interactive() const noexcept override { return signal(); }
  bool onPointer(const FacePointer& e, PanelTarget&) override {
    using K = FacePointer::Kind;
    if (e.kind == K::Down && e.button == ui::PointerButton::Left && signal()) return drag_ = true;
    if (e.kind == K::Move && drag_) return true;
    if (e.kind == K::Up && drag_) {
      drag_ = false;
      return true;
    }
    return false;
  }
  bool dragging() const noexcept override { return drag_; }
  void cancelDrag(PanelTarget&) override { drag_ = false; }
  ui::Cursor cursor() const noexcept override { return signal() ? ui::Cursor::Crosshair : ui::Cursor::Inherit; }
  std::optional<Vec2> cableHandle() const override { return signal() ? std::optional<Vec2>(centre()) : std::nullopt; }

private:
  bool signal() const noexcept {
    const doc::Binding* b = binding();
    return b != nullptr && b->kind == doc::BindingKind::Signal;
  }
  bool drag_ = false;
  Vec2 centre() const noexcept {
    const bool label = desc_.h >= 2.0f * std::min(desc_.w, desc_.h) * 0.3f + 9.0f;
    return {desc_.w * 0.5f, label ? (desc_.h - 9.0f) * 0.5f : desc_.h * 0.5f};
  }
  float radius() const noexcept { return std::max(2.0f, std::min(desc_.w, desc_.h - 9.0f) * 0.32f); }
};

// ---- jack (MX.4) ----------------------------------------------------------------------------------------------------

// A port of the closed block on the panel (an Input binding: a cable into it; a Signal binding: a cable out of it). The
// project patch puts the block's pin for that port here (project_patch.h Port::jack) and draws it as a socket over this
// (lit with the plugged cable's colour, its hover); the element itself is the socket's hole — what any other host of the
// panel shows. A decoration for the pointer: a press goes through to the host's pin.
class Jack final : public Element {
public:
  using Element::Element;
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override { return layer == 0 ? th.face.jack : th.face.jackRing; }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Vec2 c{desc_.w * 0.5f, desc_.h * 0.5f};
    const float r = std::max(1.5f, std::min(desc_.w, desc_.h) * 0.5f - 0.75f);
    if (layer == 0) p.disc(c, r, ui::rgba(255, 255, 255));
    else p.ring(c, r, 1.2f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter&, const ElementEnv&) override {}  // (static only: the host's socket shows the cable)
  uint64_t liveKey(const PanelTarget&) const override { return 0; }
  bool hit(Vec2) const noexcept override { return false; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    const doc::Binding* b = binding();
    const bool out = b != nullptr && b->kind == doc::BindingKind::Signal;
    title = out ? "Output jack" : "Input jack";
    if (b != nullptr && b->bound()) title += ": " + t.info(*b).label;
    body = out ? "Drag a cable from it to a block's input or control." : "Drop a cable on it: the signal goes into this input.";
  }
};

// ---- placeholder (an unknown kind) ----------------------------------------------------------------------------------

class Unknown final : public Element {
public:
  using Element::Element;
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const std::array<Vec2, 5> box = {Vec2{0.5f, 0.5f}, {desc_.w - 0.5f, 0.5f}, {desc_.w - 0.5f, desc_.h - 0.5f}, {0.5f, desc_.h - 0.5f}, {0.5f, 0.5f}};
    p.dashed(box, 1.0f, 3.0f, 2.0f, env.theme->face.frame);
    p.text({desc_.w * 0.5f, desc_.h * 0.5f}, desc_.kind, kLabelPx, env.theme->face.ink);
  }
};

// ---- registry ------------------------------------------------------------------------------------------------------

struct Registered {
  ElementSchema schema;
  ElementFactory factory;
};
std::vector<Registered>& registry() {
  static std::vector<Registered> r;
  return r;
}

template <class T>
std::unique_ptr<Element> make(const doc::PanelElement& d) {
  return std::make_unique<T>(d);
}
std::unique_ptr<Element> makeToggle(const doc::PanelElement& d) { return std::make_unique<Toggle>(d, false); }
std::unique_ptr<Element> makeButton(const doc::PanelElement& d) { return std::make_unique<Toggle>(d, true); }

void registerGeneric() {
  static std::once_flag once;
  std::call_once(once, [] {
    auto reg = [](std::string_view kind, std::string_view label, std::span<const StyleSpec> style, std::span<const std::string_view> slots,
                  float w, float h, ElementFactory f) {
      ElementSchema s;
      s.kind = kind;
      s.label = label;
      s.style = style;
      s.slots = slots;
      s.defaultW = w;
      s.defaultH = h;
      registry().push_back({s, f});
    };
    reg("knob", "Knob", Knob::kStyle, kValueSlot, 48, 60, &make<Knob>);
    reg("slider", "Slider", Slider::kStyle, kValueSlot, 120, 30, &make<Slider>);
    reg("number", "Number", Number::kStyle, kValueSlot, 56, 20, &make<Number>);
    reg("toggle", "Toggle", Toggle::kStyle, kValueSlot, 64, 16, &makeToggle);
    reg("button", "Button", Toggle::kButtonStyle, kValueSlot, 56, 20, &makeButton);
    reg("menu", "Menu", MenuElement::kStyle, kValueSlot, 80, 20, &make<MenuElement>);
    reg("xy", "XY Pad", XyPad::kStyle, kXySlots, 96, 96, &make<XyPad>);
    reg("label", "Label", Label::kStyle, kValueSlot, 80, 14, &make<Label>);
    reg("shape", "Shape", Shape::kStyle, {}, 80, 40, &make<Shape>);
    reg("tabs", "Tabs", Tabs::kStyle, kValueSlot, 120, 16, &make<Tabs>);
    reg(doc::kFoldKind, "Fold", Fold::kStyle, {}, 160, 16, &make<Fold>);  // SM.9
    reg("curve", "Curve Editor", curveElementStyle(), kValueSlot, 160, 96, &makeCurveElement);
    reg("modsource", "Mod Source", ModSource::kStyle, kSignalSlot, 24, 32, &make<ModSource>);
    reg("jack", "Jack", {}, kPortSlot, 10, 10, &make<Jack>);  // MX.4
    registerRichElements(reg);  // GU.5b
    registerEmbedElement(reg);  // GU.6
    registerEngineElements(reg);  // GU.7
    registerResponseElements(reg);  // EQ.4
    registerItemStripElements(reg);  // VS.45
    registerTempoSlider(reg);  // DT.1
    registerCableSource(reg);  // DY.2
    registerTransferElement(reg);  // DY.3
    registerPlotElement(reg);  // LF.1
    registerMathElement(reg);  // MX.3
    registerCircuitElement(reg);  // MX.11
    registerMathPlotElement(reg);  // MX.12
    registerLaneElement(reg);  // FD.2
    registerSpreadElements(reg);  // FD.3
    registerArpElements(reg);  // AP.6
    registerMatrixRouteElement(reg);  // LV.2
    registerConvElements(reg);  // CV.2
    registerPanCurveElement(reg);  // SI.2
    registerMonoEdgeElement(reg);  // SI.7
    registerCrossoverElements(reg);  // MB.2
    registerLevelStripElements(reg);  // MC.1
    registerResetElement(reg);  // MX.19
    registerMathLetterElement(reg);  // BR17.F
    registerDrumElements(reg);  // DR.1
    registerDrumSeqElements(reg);  // DR.4
    registerPresetElement(reg);  // PS.1
  });
}

}  // namespace

bool registerElement(const ElementSchema& schema, ElementFactory factory) {
  registerGeneric();
  for (const Registered& r : registry())
    if (r.schema.kind == schema.kind) return false;
  registry().push_back({schema, factory});
  return true;
}

std::unique_ptr<Element> makeElement(const doc::PanelElement& desc) {
  registerGeneric();
  for (const Registered& r : registry())
    if (r.schema.kind == desc.kind) return r.factory(desc);
  return std::make_unique<Unknown>(desc);
}

const ElementSchema* elementSchema(std::string_view kind) {
  registerGeneric();
  for (const Registered& r : registry())
    if (r.schema.kind == kind) return &r.schema;
  return nullptr;
}

// EQ.4b (pq/views/panel/response_display.h): a `number` element's readout as it draws it.
std::optional<std::string> test::numberText(const Element& e, const PanelTarget& t) {
  const auto* n = dynamic_cast<const Number*>(&e);
  if (n == nullptr || e.binding() == nullptr) return std::nullopt;
  return n->drawnText(const_cast<PanelTarget&>(t));  // (MX.21: a cabled input's live value, as drawn)
}

std::vector<std::string_view> elementKinds() {
  registerGeneric();
  std::vector<std::string_view> v;
  for (const Registered& r : registry()) v.push_back(r.schema.kind);
  return v;
}

}  // namespace pq::views::panel
