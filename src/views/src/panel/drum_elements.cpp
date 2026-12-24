// DR.1 (docs/plans/DR.md "DR.1"; pq/document/drum_kit.h, modules.h "the Drum Sampler"): the Drum Sampler face's own
// element kinds.
//
//   drumpads   the PAD GRID: the kit's pads four to a row, pad 1 bottom left. Each pad shows its name (the chain's: the
//              dropped file's), its role and its key; a loaded pad is filled, the selected one outlined.
//                binding  slot 0: a Data binding on the Drum Sampler's group (the kit: doc::drumKitOf)
//                click    selects the pad and auditions it (PanelTarget::auditionKey: one note of the pad's key on the
//                         kit's track; the higher on the pad the louder, 50 … 127) — no document change, no undo step
//                drop     an audio file dragged over a pad lights it; dropped, it is the pad's sample
//                         (Element::sampleTargetAt names the pad's Sampler; the host's drop does the edit)
//                value    the selected pad's index is the element's VIEW VALUE "pick" (PanelTarget::viewValue: kept by
//                         the panel's target, not saved) and its selection(): the panel's per-pad elements show by it
//                         (Visibility), the embedded Sampler face follows it (doc::kEmbedPickField)
//   drumrole   the selected pad's ROLE: a pill showing it; a click opens the radial menu of the roles (SM.17's rule: a
//              choice of five or more). A pick is ops::setDrumRole (one undo step: Hat / Open Hat take the hat choke
//              group with them).
//                binding  slot 0: the same Data binding; style "pick": the grid's element id
// UI thread only. The kit is derived once per document revision (PanelTarget::revision), not per paint.

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "elements_internal.h"
#include "pq/document/drum_kit.h"
#include "pq/document/modules_instruments.h"
#include "pq/ui/radial_menu.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"kit"};
constexpr float kNamePx = 6.5f, kTagPx = 5.5f;
constexpr float kAuditionMs = 4000.0f;  // (a one-shot plays to its end; the note itself ends with the press)
constexpr const char* kNoteNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

std::string keyName(int32_t key) {  // 36 → "C1" (middle C = C3, as the Sampler's slices: C1 up)
  if (key < 0 || key > 127) return {};
  return std::string(kNoteNames[key % 12]) + std::to_string(key / 12 - 2);
}

// The kit a Data binding names, derived once per document revision.
class KitCache {
public:
  const doc::DrumKit& get(const PanelTarget& t, const doc::Binding* b) const {
    const uint64_t rev = t.revision();
    if (!valid_ || rev != rev_) {
      valid_ = true;
      rev_ = rev;
      kit_ = {};
      const doc::Project* p = t.project();
      if (p != nullptr && b != nullptr && b->device.valid())
        if (std::optional<doc::DrumKit> k = doc::drumKitOf(*p, b->device)) kit_ = std::move(*k);
    }
    return kit_;
  }

private:
  mutable bool valid_ = false;
  mutable uint64_t rev_ = 0;
  mutable doc::DrumKit kit_;
};

// `s` cut to `w` units at `px` with an ellipsis.
std::string fitted(ui::FacePainter& p, std::string s, float px, float w) {
  if (p.textWidth(s, px) <= w) return s;
  while (!s.empty()) {
    do s.pop_back();  // (whole UTF-8 characters)
    while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0u) == 0x80u);
    if (p.textWidth(s + "\xE2\x80\xA6", px) <= w) return s + "\xE2\x80\xA6";
  }
  return s;
}

class DrumPads final : public Element {
public:
  using Element::Element;

  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return ui::lerp(th.face.body, th.face.track, 0.55f); }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    for (uint32_t k = 0; k < cells(); ++k) p.roundedRect(padRect(k), 3.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    const doc::DrumKit& kit = kit_.get(t, binding());
    const int32_t sel = picked(t);
    for (uint32_t k = 0; k < cells(); ++k) {
      const Rect r = padRect(k);
      const doc::DrumPad* pad = k < kit.pads.size() ? &kit.pads[k] : nullptr;
      if (pad == nullptr) continue;
      const bool loaded = pad->sample != 0;
      const bool lit = static_cast<int32_t>(k) == pressed_ || static_cast<int32_t>(k) == drop_;
      if (lit) p.roundedRect(r, 3.0f, th.face.value);
      else if (loaded) p.roundedRect(r, 3.0f, ui::lerp(th.face.track, th.face.value, pad->active ? 0.2f : 0.07f));
      if (static_cast<int32_t>(k) == sel) outlineRect(p, r, 3.0f, 1.5f, th.circuit.selected);
      else if (env.hovered && static_cast<int32_t>(k) == hover_) outlineRect(p, r, 3.0f, 1.0f, th.face.hover);
      if (env.ghost) continue;
      const Rgba ink = lit ? th.face.body : th.face.ink;
      const float cx = (r.x0 + r.x1) * 0.5f, w = r.x1 - r.x0 - 6.0f;
      p.text({cx, r.y0 + (r.y1 - r.y0) * 0.36f}, fitted(p, pad->name, kNamePx, w), kNamePx,
             loaded ? (lit ? ink : th.face.handle) : ui::mulAlpha(ink, 0.55f));
      // The foot: the key at the right, the role in what is left of the line.
      const std::string key = keyName(pad->key);
      if (pad->role != doc::DrumRole::None)
        p.textAligned({r.x0 + 3.0f, r.y1 - 5.5f}, fitted(p, std::string(doc::drumRoleName(pad->role)), kTagPx, w - p.textWidth(key, kTagPx) - 2.0f),
                      kTagPx, lit ? ink : th.face.value, 0.0f);
      // (on a loaded pad's lighter ground a dimmed ink is gone)
      p.textAligned({r.x1 - 3.0f, r.y1 - 5.5f}, key, kTagPx, lit ? ink : loaded ? th.face.textDim : ui::mulAlpha(ink, 0.6f), 1.0f);
    }
  }
  // (The grid shows no modulated value.)
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  bool modulatedRects(std::vector<Rect>& /*out*/) override { return true; }
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return kAnyChange; }

  bool interactive() const noexcept override { return true; }
  bool hit(Vec2 l) const noexcept override { return padAt(l) >= 0; }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Pointer; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    const doc::DrumKit& kit = kit_.get(t, binding());
    if (e.kind == K::Move || e.kind == K::Leave) {
      const int32_t h = e.kind == K::Leave ? -1 : padAt(e.local);
      const bool changed = h != hover_;
      hover_ = h;
      return changed;
    }
    if (e.kind == K::Down) {
      if (e.button != ui::PointerButton::Left) return false;
      const int32_t k = padAt(e.local);
      if (k < 0 || static_cast<size_t>(k) >= kit.pads.size()) return false;
      t.setViewValue(id(), doc::kEmbedPickField, static_cast<double>(k));
      pressed_ = k;
      const doc::DrumPad& pad = kit.pads[static_cast<size_t>(k)];
      if (pad.sample != 0 && binding() != nullptr) {
        const Rect r = padRect(static_cast<uint32_t>(k));
        const float up = std::clamp((r.y1 - e.local.y) / (r.y1 - r.y0), 0.0f, 1.0f);
        (void)t.auditionKey(binding()->device, pad.key, 50.0f + 77.0f * up, kAuditionMs);
      }
      return true;
    }
    if (e.kind == K::Up && pressed_ >= 0) {
      pressed_ = -1;
      t.releaseAuditions();
      return true;
    }
    return false;
  }
  bool dragging() const noexcept override { return pressed_ >= 0; }
  void cancelDrag(PanelTarget& t) override {
    if (pressed_ < 0) return;
    pressed_ = -1;
    t.releaseAuditions();
  }
  std::optional<double> selection(const PanelTarget& t) const override { return static_cast<double>(picked(t)); }
  const doc::Binding* controlAt(Vec2 /*local*/) const override { return nullptr; }
  void visitControls(const ControlVisitor& /*fn*/) const override {}

  doc::DeviceId sampleTargetAt(Vec2 local, const PanelTarget& t) const override {
    const doc::DrumKit& kit = kit_.get(t, binding());
    const int32_t k = padAt(local);
    return k >= 0 && static_cast<size_t>(k) < kit.pads.size() ? kit.pads[static_cast<size_t>(k)].sampler : doc::DeviceId{};
  }
  bool setSampleHover(std::optional<Vec2> local, const PanelTarget& /*t*/) override {
    const int32_t k = local ? padAt(*local) : -1;
    const bool changed = k != drop_;
    drop_ = k;
    return changed;
  }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    const doc::DrumKit& kit = kit_.get(t, binding());
    title = "Pads";
    if (hover_ >= 0 && static_cast<size_t>(hover_) < kit.pads.size()) {
      const doc::DrumPad& pad = kit.pads[static_cast<size_t>(hover_)];
      title = (pad.name.empty() ? std::string("Pad") : pad.name) + " \xC2\xB7 " + keyName(pad.key);
      if (pad.role != doc::DrumRole::None) title += " \xC2\xB7 " + std::string(doc::drumRoleName(pad.role));
    }
    body = "Click a pad to select it and hear it (higher on the pad is louder). Drop an audio file on a pad to load it: "
           "the pad takes the file's name and, when the name says one (kick, snare, hat, open, tom …), that role. Notes of "
           "the pad's key play it; the Drum Sequencer plays pads by role.";
  }

  // Pad k's rect (element-local): four to a row, pad 0 bottom left.
  Rect padRect(uint32_t k) const noexcept {
    const float gap = doc::kDrumPadGap;
    const float w = (desc_.w - 3.0f * gap) / 4.0f, h = (desc_.h - 3.0f * gap) / 4.0f;
    const uint32_t col = k % 4, row = 3 - (k / 4) % 4;
    const float x = static_cast<float>(col) * (w + gap), y = static_cast<float>(row) * (h + gap);
    return {x, y, x + w, y + h};
  }

private:
  static constexpr uint32_t cells() noexcept { return doc::kDrumPads; }
  int32_t padAt(Vec2 l) const noexcept {
    for (uint32_t k = 0; k < cells(); ++k) {
      const Rect r = padRect(k);
      if (l.x >= r.x0 && l.x < r.x1 && l.y >= r.y0 && l.y < r.y1) return static_cast<int32_t>(k);
    }
    return -1;
  }
  int32_t picked(const PanelTarget& t) const {
    return static_cast<int32_t>(std::clamp<long>(std::lround(t.viewValue(id(), doc::kEmbedPickField, 0.0)), 0, cells() - 1));
  }
  KitCache kit_;
  int32_t hover_ = -1, pressed_ = -1, drop_ = -1;
};

class DrumRoleMenu final : public Element {
public:
  using Element::Element;
  static constexpr StyleSpec kStyle[] = {
      {doc::kEmbedPickField, StyleSpec::Type::Number, 0.0},  // the pad grid's element id
  };
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? ui::lerp(th.face.body, th.face.track, 0.5f) : th.face.frame;
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rect r = box();
    const float rad = (r.y1 - r.y0) * 0.5f;
    if (layer == 0) {
      p.roundedRect(r, rad, ui::rgba(255, 255, 255));
      return;
    }
    outlineRect(p, r, rad, 1.0f, ui::rgba(255, 255, 255));
    p.ring({r.x1 - rad - 0.5f, (r.y0 + r.y1) * 0.5f}, 2.2f, 1.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const Rect r = box();
    const float rad = (r.y1 - r.y0) * 0.5f;
    if (*open_) outlineRect(p, r, rad, 1.5f, th.circuit.selected);
    else if (env.hovered) outlineRect(p, r, rad, 1.25f, th.face.hover);
    if (env.ghost) return;
    const doc::DrumPad* pad = current(*env.target);
    const std::string shown = pad == nullptr ? std::string("\xE2\x80\x94")
                                             : pad->role == doc::DrumRole::None ? std::string("No Role") : std::string(doc::drumRoleName(pad->role));
    p.text({(r.x0 + r.x1) * 0.5f - 2.5f, (r.y0 + r.y1) * 0.5f}, shown, 7.5f,
           pad != nullptr && pad->role != doc::DrumRole::None ? th.face.value : th.face.ink);
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  bool modulatedRects(std::vector<Rect>& /*out*/) override { return true; }
  uint64_t liveKey(const PanelTarget& /*t*/) const override { return kAnyChange; }
  bool interactive() const noexcept override { return true; }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Pointer; }
  const doc::Binding* controlAt(Vec2 /*local*/) const override { return nullptr; }
  void visitControls(const ControlVisitor& /*fn*/) const override {}
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    const doc::DrumPad* pad = current(t);
    ui::Widget* host = t.menuHost();
    if (pad == nullptr || host == nullptr) return true;
    std::vector<ui::RadialItem> ring;
    for (uint32_t k = 0; k < doc::kDrumRoleCount; ++k) {
      const std::string name(doc::drumRoleName(static_cast<doc::DrumRole>(k)));
      ring.push_back(ui::RadialItem::leaf(name, name));
    }
    const Rect r = box();
    const auto dev = [&](float x, float y) {
      return Vec2{e.device.x + (x - e.local.x) * e.pxPerUnit, e.device.y + (y - e.local.y) * e.pxPerUnit};
    };
    const Vec2 a = dev(r.x0, r.y0), z = dev(r.x1, r.y1);
    const ui::IRect anchor{static_cast<int32_t>(std::lround(a.x)), static_cast<int32_t>(std::lround(a.y)),
                           static_cast<int32_t>(std::lround(z.x - a.x)), static_cast<int32_t>(std::lround(z.y - a.y))};
    ui::RadialMenuOptions o;
    o.current = std::string(doc::drumRoleName(pad->role));
    // (The pick touches only the target: it may rebuild the panel, and this element with it.)
    PanelTarget* target = &t;
    const doc::DeviceId chain = pad->chain;
    o.onPick = [target, chain](std::string_view key) {
      for (uint32_t k = 0; k < doc::kDrumRoleCount; ++k)
        if (doc::drumRoleName(static_cast<doc::DrumRole>(k)) == key) {
          const auto role = static_cast<doc::DrumRole>(k);
          (void)target->run([chain, role](const doc::Project& p, doc::IdSource&) { return doc::ops::setDrumRole(p, chain, role); });
          return;
        }
    };
    o.onClosed = [open = open_] { *open = false; };
    *open_ = ui::openRadialMenu(*host, anchor, std::move(ring), std::move(o)) != nullptr;
    return true;
  }
  void describe(const PanelTarget& /*t*/, std::string& title, std::string& body) const override {
    title = "Role";
    body = "What the selected pad is to the Drum Sequencer: it plays Kick, Snare, Hat … by role, on whichever pads carry "
           "them. A tag: the sound does not change, except that Hat and Open Hat join one choke group (the closed hat cuts "
           "the open one). Click to choose (type to search).";
  }

private:
  Rect box() const noexcept { return {0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f}; }
  const doc::DrumPad* current(const PanelTarget& t) const {
    const doc::DrumKit& kit = kit_.get(t, binding());
    const auto src = static_cast<uint32_t>(num(doc::kEmbedPickField, 0.0));
    const auto k = static_cast<size_t>(std::clamp<long>(std::lround(t.viewValue(src, doc::kEmbedPickField, 0.0)), 0, doc::kDrumPads - 1));
    return k < kit.pads.size() ? &kit.pads[k] : nullptr;
  }
  KitCache kit_;
  std::shared_ptr<bool> open_ = std::make_shared<bool>(false);
};

// DS.4: the kit's PITCH FROM NOTES switch (drum_kit.h): a button, lit while the kit's pads follow the notes' pitch;
// a click switches every pad's group (doc::ops::setDrumPitchFromNotes, one undo step).
class DrumPitchSwitch final : public Element {
public:
  using Element::Element;
  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return ui::lerp(th.face.body, th.face.track, 0.5f); }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    const Rect r = box();
    p.roundedRect(r, (r.y1 - r.y0) * 0.5f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const Rect r = box();
    const float rad = (r.y1 - r.y0) * 0.5f;
    const bool on = this->on(*env.target);
    if (on) p.roundedRect(r, rad, ui::mulAlpha(th.face.on, 0.8f));
    outlineRect(p, r, rad, env.hovered ? 1.25f : 1.0f, env.hovered ? th.face.hover : th.face.frame);
    if (env.ghost) return;
    p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}, "Pitch from notes", 7.0f, on ? th.face.body : th.face.ink);
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& t) const override { return on(t) ? 0x5049544348ull : 0x5049544330ull; }
  bool interactive() const noexcept override { return true; }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Pointer; }
  const doc::Binding* controlAt(Vec2 /*local*/) const override { return nullptr; }
  void visitControls(const ControlVisitor& /*fn*/) const override {}
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    const doc::Binding* b = binding();
    if (b == nullptr || !b->device.valid()) return true;
    const doc::DeviceId group = b->device;
    const bool next = !on(t);
    (void)t.run([group, next](const doc::Project& p, doc::IdSource&) { return doc::ops::setDrumPitchFromNotes(p, group, next); });
    return true;
  }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    title = "Pitch from notes";
    body = std::string(on(t) ? "On" : "Off") +
           ": the pads play at the notes' pitch, relative to each pad's key (a note an octave above the pad's key plays it "
           "an octave up) — what the Drum Sequencer's Pitch, Variation, Fill and Bend need. Off, each pad plays at its "
           "recorded pitch whatever the note (a clip in another tuning does not detune the kit). Click to switch.";
  }

private:
  Rect box() const noexcept { return {0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f}; }
  bool on(const PanelTarget& t) const { return kit_.get(t, binding()).pitchFromNotes(); }
  KitCache kit_;
};

std::unique_ptr<Element> makePads(const doc::PanelElement& d) { return std::make_unique<DrumPads>(d); }
std::unique_ptr<Element> makePitch(const doc::PanelElement& d) { return std::make_unique<DrumPitchSwitch>(d); }
std::unique_ptr<Element> makeRole(const doc::PanelElement& d) { return std::make_unique<DrumRoleMenu>(d); }

}  // namespace

void registerDrumElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                      float, float, ElementFactory)) {
  reg(doc::kDrumPadsKind, "Drum Pads", {}, kSlots, 184, 132, &makePads);
  reg(doc::kDrumRoleKind, "Drum Pad Role", DrumRoleMenu::kStyle, kSlots, 92, 16, &makeRole);
  reg(doc::kDrumPitchKind, "Drum Pitch From Notes", {}, kSlots, 184, 14, &makePitch);  // DS.4
}

}  // namespace pq::views::panel
