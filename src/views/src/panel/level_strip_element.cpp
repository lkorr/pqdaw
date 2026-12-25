// MC.1: the Multiband Compressor's own face elements (pq/document/modules_eq.h "the Multiband Compressor"):
//
//   levelstrip   one band's DYNAMICS on a level axis, −80 … 0 dB. Slots: 0 the band's meter (a Signal binding: left the level it
//                hears, linear; right the dB it is moved by), 1 Above Threshold, 2 Above Ratio, 3 Below Threshold, 4 Below Ratio
//                (Control bindings). Two BLOCKS: over the upper threshold and under the lower one, stronger the more they do,
//                each with its ratio. Under them the live level, and from its end a bar to where the band puts it.
//   bandremove   takes one band away (slot 0: a Signal binding on the module group's In, which names the group; style `band`).
//
// Gestures (edits through the PanelTarget, one undo step each; Shift: fine): drag a block's edge along x: its threshold; drag
// inside a block up / down: its ratio (up: more gain); a double-click on either: its default. A press between the blocks is the
// host's (a block: its move).
//
// Cost: a handful of rects per paint; repainted while the level moves by more than half a device pixel (at 2 px per unit).
// The meter's feed is held only while the strip is painted (PaintProbe). UI thread only.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>

#include "elements_internal.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/curve.h"
#include "pq/ui/fine_drag.h"
#include "pq/ui/theme.h"
#include "pq/views/panel/level_strip.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

std::string levelRatioText(double slope, bool above) {
  const double s = 1.0 + (above ? slope : -slope);  // the output's dB per dB of input past the threshold
  char b[32];
  if (std::fabs(slope) < 5e-4) return "1:1";
  if (s > 1.0) {
    std::snprintf(b, sizeof b, "1:%.1f", s);
    return b;
  }
  if (std::fabs(s) < 5e-4) return above ? "\xE2\x88\x9E:1" : "1:\xE2\x88\x9E";
  const double r = 1.0 / s;
  const char* const f = std::fabs(r) < 9.95 ? (above ? "%.1f:1" : "1:%.1f") : (above ? "%.0f:1" : "1:%.0f");
  std::snprintf(b, sizeof b, f, r);
  return b;
}

namespace {

constexpr double kLoDb = -80.0;
constexpr std::array<std::string_view, 5> kStripSlots = {"signal", "above", "above ratio", "below", "below ratio"};
constexpr std::array<std::string_view, 1> kRemoveSlots = {"input"};
constexpr StyleSpec kStripStyle[] = {{"colour", StyleSpec::Type::Token, 0, "value"}};
constexpr StyleSpec kRemoveStyle[] = {{"band", StyleSpec::Type::Number, 0.0, {}, {}, 0.0, 4.0}};

class LevelStrip final : public Element {
public:
  using Element::Element;
  bool interactive() const noexcept override { return true; }
  // The controls' ghosts are the knobs' and numbers' beside it; its own level is live already.
  bool ghosted(const PanelTarget&) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    probe_.seen(MetaFace::clockNow());
    if (!window_.acquired()) {
      window_.acquire(t, binding());
      (void)readLevel(t);
    }
    const Rgba col = colour(th, "colour", "value", th.face.value);
    const float w = desc_.w, h = desc_.h, blockBot = h - kMeterH - 2.0f;
    p.roundedRect({0.0f, 0.0f, w, h}, 3.0f, th.device.display);
    for (double db = -60.0; db < -1.0; db += 20.0) {
      const float x = xOf(db);
      p.line({x, 1.0f}, {x, h - 1.0f}, 0.6f, ui::mulAlpha(th.device.responseGrid, 1.6f));
    }
    for (const bool above : {false, true}) {
      const double at = units(t, above ? kAboveAt : kBelowAt), slope = units(t, above ? kAboveSlope : kBelowSlope);
      const float x = xOf(at), x0 = above ? x : 1.0f, x1 = above ? w - 1.0f : x;
      const Part edge = above ? Part::AboveEdge : Part::BelowEdge, block = above ? Part::AboveBlock : Part::BelowBlock;
      const Part hot = drag_ != Part::None ? drag_ : hover_;
      // At 1:1 the block does nothing: only its frame's tint.
      const float depth = static_cast<float>(std::min(std::fabs(slope), 1.0));
      if (x1 - x0 > 0.5f) p.roundedRect({x0, 1.5f, x1, blockBot}, 2.0f, ui::mulAlpha(col, 0.07f + 0.30f * depth + (hot == block ? 0.10f : 0.0f)));
      p.line({x, 1.5f}, {x, blockBot}, hot == edge ? 2.4f : 1.4f, ui::mulAlpha(col, hot == edge ? 1.0f : 0.85f));
      const std::string s = levelRatioText(slope, above);
      const float room = x1 - x0;
      if (room > 26.0f) p.textAligned({(x0 + x1) * 0.5f, blockBot * 0.5f + 0.5f}, s, 7.5f, ui::mulAlpha(th.face.ink, 0.45f + 0.5f * depth), 0.5f);
    }
    // The level and where the band puts it.
    const float y1 = h - 2.0f, y0 = y1 - kMeterH + 1.0f, from = xOf(levelDb());
    if (from > xOf(kLoDb)) {
      const float to = xOf(levelDb() + change_);
      p.roundedRect({xOf(kLoDb), y0, from, y1}, 1.0f, ui::mulAlpha(th.face.signal, 0.75f));
      if (std::fabs(to - from) > 0.25f) p.roundedRect({std::min(from, to), y0, std::max(from, to), y1}, 1.0f, col);
      p.line({to, y0 - 1.0f}, {to, y1}, 1.2f, th.face.handle);
    }
  }

  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    switch (e.kind) {
      case K::Move: {
        if (drag_ != Part::None) {
          dragTo(e, t);
          return true;
        }
        const Part h = partAt(e.local, t, e.pxPerUnit);
        const bool changed = h != hover_;
        hover_ = h;
        return changed;
      }
      case K::Down: {
        if (e.button != ui::PointerButton::Left || drag_ != Part::None) return false;
        const Part h = partAt(e.local, t, e.pxPerUnit);
        const doc::Binding* b = h == Part::None ? nullptr : binding(slotOf(h));
        if (b == nullptr || !t.info(*b).valid) return false;
        if (e.clicks >= 2) {
          t.reset(*b);
          return true;
        }
        drag_ = h;
        way_.press(e.device);
        start_ = units(t, slotOf(h));
        t.begin(*b, h == Part::AboveEdge || h == Part::BelowEdge ? "Move Threshold" : "Change Ratio");
        return true;
      }
      case K::Up:
        if (drag_ == Part::None) return false;
        drag_ = Part::None;
        t.end();
        return true;
      case K::Wheel: return false;
      case K::Leave: {
        const bool changed = hover_ != Part::None;
        hover_ = Part::None;
        return changed;
      }
    }
    return false;
  }
  bool dragging() const noexcept override { return drag_ != Part::None; }
  void cancelDrag(PanelTarget& t) override {
    if (drag_ == Part::None) return;
    drag_ = Part::None;
    t.cancel();
  }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    title = "Band Dynamics";
    char b[160];
    std::snprintf(b, sizeof b, "Over %.1f dB %s, under %.1f dB %s. ", units(t, kAboveAt), levelRatioText(units(t, kAboveSlope), true).c_str(),
                  units(t, kBelowAt), levelRatioText(units(t, kBelowSlope), false).c_str());
    body = std::string(b) +
           "Drag a block's edge for its threshold, inside a block up or down for its ratio (Shift: fine); double-click for the "
           "default. Below them: the band's level, and where the band puts it.";
  }

  // ---- the meter ----
  void bind(PanelTarget& /*t*/, FaceHost* host) override { window_.attach(host); }
  void setShown(bool shown) override {
    if (!shown) window_.release();
  }
  void stillShown() override { probe_.seen(MetaFace::clockNow()); }
  VoiceTapReader* voiceReader(PanelTarget& t) const override { return window_.reader(t, binding()); }
  bool pollVoices(PanelTarget& t) override {
    if (!window_.acquired()) return false;
    const PaintProbe::Seen seen = probe_.poll(MetaFace::clockNow());
    if (seen == PaintProbe::Seen::Hidden) {
      window_.release();
      return false;
    }
    return readLevel(t) || seen == PaintProbe::Seen::Ask;
  }
  bool animating() const noexcept override { return window_.live(); }

  void show(float level, float change) noexcept { level_ = level, change_ = change; }
  float xOf(double db) const noexcept {
    return 1.0f + static_cast<float>((std::clamp(db, kLoDb, 0.0) - kLoDb) / -kLoDb) * (desc_.w - 2.0f);
  }
  double levelDb() const noexcept { return level_ > 1e-6f ? 20.0 * std::log10(static_cast<double>(level_)) : -120.0; }

private:
  static constexpr float kMeterH = 6.0f;
  static constexpr double kUnitsPerSlope = 60.0;  // a vertical drag that long changes the slope by 1
  enum Slot : size_t { kAboveAt = 1, kAboveSlope = 2, kBelowAt = 3, kBelowSlope = 4 };
  enum class Part : uint8_t { None, AboveEdge, AboveBlock, BelowEdge, BelowBlock };
  static size_t slotOf(Part p) noexcept {
    switch (p) {
      case Part::AboveEdge: return kAboveAt;
      case Part::AboveBlock: return kAboveSlope;
      case Part::BelowEdge: return kBelowAt;
      case Part::BelowBlock: return kBelowSlope;
      case Part::None: break;
    }
    return 0;
  }
  double units(const PanelTarget& t, size_t slot) const {
    const doc::Binding* b = binding(slot);
    if (b == nullptr) return 0.0;
    const BoundInfo& i = t.info(*b);
    return i.valid ? dsp::evalCurveUnits(i.curve, std::clamp(t.position(*b), 0.0, 1.0)) : 0.0;
  }
  Part partAt(Vec2 l, const PanelTarget& t, float pxPerUnit) const {
    if (l.x < 0.0f || l.y < 0.0f || l.x > desc_.w || l.y > desc_.h) return Part::None;
    const float xa = xOf(units(t, kAboveAt)), xb = xOf(units(t, kBelowAt));
    const float reach = std::max(3.5f, 6.0f / std::max(pxPerUnit, 0.1f)), da = std::fabs(l.x - xa), db = std::fabs(l.x - xb);
    if (std::min(da, db) <= reach) {
      if (da == db) return l.x >= xa ? Part::AboveEdge : Part::BelowEdge;  // (one on the other: each from its own side)
      return da < db ? Part::AboveEdge : Part::BelowEdge;
    }
    const bool inAbove = l.x > xa, inBelow = l.x < xb;
    if (inAbove && inBelow) return l.y < desc_.h * 0.5f ? Part::AboveBlock : Part::BelowBlock;  // (they overlap)
    return inAbove ? Part::AboveBlock : inBelow ? Part::BelowBlock : Part::None;
  }
  void dragTo(const FacePointer& e, PanelTarget& t) {
    const size_t slot = slotOf(drag_);
    const doc::Binding* b = binding(slot);
    if (b == nullptr) return;
    if (way_.turned(e.device, e.mods)) start_ = units(t, slot);
    const double k = way_.rate() / std::max(e.pxPerUnit, 0.01f);
    const bool edge = drag_ == Part::AboveEdge || drag_ == Part::BelowEdge;
    const double v = edge ? std::clamp(start_ + way_.x() * k * -kLoDb / (desc_.w - 2.0), kLoDb, 0.0) : start_ - way_.y() * k / kUnitsPerSlope;
    const BoundInfo& i = t.info(*b);
    t.setPosition(*b, std::clamp(dsp::curvePosition(i.curve, dsp::curveOutput(i.curve, v), t.position(*b)), 0.0, 1.0));
  }
  // The newest frame of the band's meter; true: something moved by a quarter of a unit.
  bool readLevel(PanelTarget& t) {
    if (!window_.poll(t, binding())) return false;
    const std::span<const float> l = window_.channel(0), c = window_.channel(1);
    if (l.empty() || c.empty()) return false;
    const float x0 = xOf(levelDb()), y0 = xOf(levelDb() + change_);
    level_ = std::isfinite(l.back()) ? std::max(l.back(), 0.0f) : 0.0f;
    change_ = std::isfinite(c.back()) ? c.back() : 0.0f;
    return std::fabs(xOf(levelDb()) - x0) > 0.25f || std::fabs(xOf(levelDb() + change_) - y0) > 0.25f;
  }

  SignalWindow window_;
  PaintProbe probe_;
  float level_ = 0.0f, change_ = 0.0f;
  Part hover_ = Part::None, drag_ = Part::None;
  ui::FineDrag way_;
  double start_ = 0.0;
};

class BandRemove final : public Element {
public:
  using Element::Element;
  bool interactive() const noexcept override { return true; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const bool can = bands(*env.target) > 2, hot = can && (env.hovered || env.focused);
    const Rgba c = ui::mulAlpha(env.theme->face.ink, !can ? 0.2f : hot ? 1.0f : 0.55f);
    const float x = desc_.w * 0.5f, y = desc_.h * 0.5f, r = 3.0f;
    p.line({x - r, y - r}, {x + r, y + r}, 1.1f, c);
    p.line({x - r, y + r}, {x + r, y - r}, 1.1f, c);
  }
  uint64_t liveKey(const PanelTarget& t) const override { return bands(t) > 2 ? 2 : 1; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    remove(t);
    return true;
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!e.down || (e.mods & ui::mod::kChordMask) != 0 || (e.key != ui::key::kReturn && e.key != ui::key::kSpace)) return false;
    remove(t);
    return true;
  }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    title = "Remove Band";
    body = bands(t) > 2 ? "Takes this band away; the band beside it takes over its range. The lowest one gone is Ableton's Low split "
                          "switched off, the highest one its High split."
                        : "The module has at least two bands.";
  }

private:
  void remove(PanelTarget& t) const {
    const doc::Binding* b = binding();
    if (b == nullptr || bands(t) <= 2) return;
    const auto band = static_cast<uint32_t>(std::lround(num("band", 0.0)));
    (void)t.run([g = b->device, band](const doc::Project& p, doc::IdSource& ids) { return doc::ops::removeMultibandBand(p, ids, g, band); });
  }
  uint32_t bands(const PanelTarget& t) const {
    const doc::Project* p = t.project();
    const doc::Binding* b = binding();
    if (p == nullptr || b == nullptr) return 0;
    if (p == seen_ && t.revision() == seenRev_) return bands_;
    seen_ = p;
    seenRev_ = t.revision();
    const doc::Device* d = doc::findDevice(*p, b->device).device;
    const doc::DeviceValue* n = d != nullptr ? d->setting(doc::kMultibandBandsSetting) : nullptr;
    return bands_ = n != nullptr ? static_cast<uint32_t>(std::lround(n->value)) : 0;
  }
  mutable const doc::Project* seen_ = nullptr;
  mutable uint64_t seenRev_ = 0;
  mutable uint32_t bands_ = 0;
};

template <class T>
std::unique_ptr<Element> make(const doc::PanelElement& d) {
  return std::make_unique<T>(d);
}

}  // namespace

void registerLevelStripElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                            float, float, ElementFactory)) {
  reg("levelstrip", "Level Strip", kStripStyle, kStripSlots, 212, 30, &make<LevelStrip>);
  reg("bandremove", "Remove Band", kRemoveStyle, kRemoveSlots, 14, 14, &make<BandRemove>);
}

namespace test {

bool showLevelStrip(Element& e, float level, float changeDb) {
  auto* s = dynamic_cast<LevelStrip*>(&e);
  if (s == nullptr) return false;
  s->show(level, changeDb);
  return true;
}
std::optional<float> levelStripX(const Element& e, double db) {
  const auto* s = dynamic_cast<const LevelStrip*>(&e);
  return s != nullptr ? std::optional<float>(s->xOf(db)) : std::nullopt;
}
std::optional<float> levelStripLevel(const Element& e) {
  const auto* s = dynamic_cast<const LevelStrip*>(&e);
  return s != nullptr ? std::optional<float>(s->xOf(s->levelDb())) : std::nullopt;
}

}  // namespace test

}  // namespace pq::views::panel
