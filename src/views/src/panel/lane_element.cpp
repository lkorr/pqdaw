// FD.2 (docs/plans/FD.md "FD.2"; pq/document/modules.h "lane cables"): the N CHIP ("lanecount") of the lane modules'
// faces (Lanes, Merge, Unpack, Pack, Matrix, Spread, Reverb) — BR22.E: a stepper, − | N | +, for any N the module can have
// (doc::laneShapeValid: 1 … 16 lanes, 1 … 8 stereo ones; − / + is faint at an end).
//
//   binding  slot 0: a Setting binding on a lane module's kLaneCountSetting. The count is read from the document (the
//            setting is no patch param: the target does not resolve it), once per document and target revision, so a
//            paint looks nothing up.
//   click    − / + runs doc::ops::setLaneCount with N ∓ 1 through PanelTarget::run — one undo step, the module's inside
//            rebuilt for that N (the scene rebuilds inside it: this element is gone by then, so the click touches only the
//            target and the group id). A click on N lists every count. The arrow keys step.
//   value    selection() is N, so other elements can show by it (Visibility).
// FD.4: "stagecount" is a chip of cells for the Matrix's Stages (1 | 2 | 3 | 4, a Setting binding on its
// kMatrixStagesSetting; a click runs doc::ops::setMatrixStages).
// FD.6: "reverbpreset" is the same chip with three named cells, Room | Hall | Plate (a Setting binding on the Reverb's
// kReverbPresetSetting, 1 … 3; a click runs doc::ops::setReverb).
// SL.1: "lanestereo" is the same chip with two named cells, Stereo | Mono (a Setting binding on a lane module's
// kLaneStereoSetting: 1 Stereo, absent Mono; a click runs doc::ops::setLaneStereo — the whole lane cable, one undo
// step). The N chip counts LANES either way.
// MB.1: "bandcount" is the same chip for the Multiband Split's bands (2 | 3 | 4 | 5, a Setting binding on its
// kMultibandBandsSetting; a click runs doc::ops::setMultibandBands).
// UI thread only.

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "elements_internal.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/lanes.h"
#include "pq/document/model.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::string_view kSlots[] = {"lanes"};
constexpr uint32_t kStageCounts[] = {1, 2, 3, 4};
constexpr size_t kCells = std::size(kStageCounts);
static_assert(kStageCounts[kCells - 1] == doc::kMaxMatrixStages);
constexpr uint32_t kBandCounts[] = {2, 3, 4, 5};  // MB.1
static_assert(std::size(kBandCounts) == kCells && kBandCounts[kCells - 1] == doc::kMultibandMaxBands);
constexpr float kChipPx = 7.5f;
// FD.6: the Reverb's presets (the setting holds doc::ReverbPreset: 1 … 3).
constexpr uint32_t kPresetCells = 3;

// SL.1: the kind cells (the setting holds 1 for stereo lanes; none: mono).
constexpr uint32_t kKindCells = 2;

enum class Chip : uint8_t { Stages, ReverbPreset, Stereo, Bands };

// What the bound setting holds and whether its module has stereo lanes, read from the document once per document and
// target revision.
class BoundCount {
public:
  uint32_t of(const PanelTarget& t, const doc::Binding* b) const {
    const doc::Project* p = t.project();
    if (p == nullptr) return 0;
    const uint64_t rev = t.revision();
    if (p == of_ && rev == rev_) return count_;
    of_ = p;
    rev_ = rev;
    count_ = 0;
    stereo_ = false;
    if (b != nullptr)
      if (const doc::Device* d = doc::findDevice(*p, b->device).device) {
        stereo_ = doc::laneStereoOf(*d);
        if (const doc::DeviceValue* v = d->setting(b->name); v != nullptr && v->value >= 1.0 && v->value <= doc::kMaxLaneCount)
          count_ = static_cast<uint32_t>(v->value);
      }
    return count_;
  }
  bool stereo(const PanelTarget& t, const doc::Binding* b) const { return (void)of(t, b), stereo_; }

private:
  mutable const doc::Project* of_ = nullptr;
  mutable uint64_t rev_ = 0;
  mutable uint32_t count_ = 0;
  mutable bool stereo_ = false;
};

// BR22.E: the N chip (the top).
class LaneStepper final : public Element {
public:
  using Element::Element;

  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return ui::lerp(th.face.body, th.face.track, 0.6f); }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    for (int32_t k = 0; k < 3; ++k) p.roundedRect(part(k), 3.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const uint32_t n = env.target != nullptr ? count_.of(*env.target, binding()) : 0u;
    for (int32_t k = 0; k < 3; ++k) {
      const Rect c = part(k);
      const Vec2 at{(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f};
      const bool can = env.target == nullptr || k == 1 || valid(*env.target, k == 0 ? n - 1 : n + 1);
      if (can && env.hovered && k == hover_) p.roundedRect(c, 3.0f, ui::mulAlpha(th.face.hover, 0.35f));
      if (k == 1) {
        p.text(at, n != 0 ? std::to_string(n) : std::string("-"), kChipPx + 1.0f, th.face.value);
        continue;
      }
      const Rgba ink = can ? th.face.ink : ui::mulAlpha(th.face.ink, 0.28f);
      constexpr float kArm = 2.6f;
      p.line({at.x - kArm, at.y}, {at.x + kArm, at.y}, 1.1f, ink);
      if (k == 2) p.line({at.x, at.y - kArm}, {at.x, at.y + kArm}, 1.1f, ink);
    }
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& t) const override {
    const uint64_t n = count_.of(t, binding());
    return (n << 8) | (count_.stereo(t, binding()) ? 0x10000u : 0u) | static_cast<uint64_t>(static_cast<uint8_t>(hover_ + 1));
  }

  bool interactive() const noexcept override { return true; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind == FacePointer::Kind::Move) {
      const int32_t h = partAt(e.local);
      const bool changed = h != hover_;
      hover_ = h;
      return changed;
    }
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    const int32_t k = partAt(e.local);
    if (k < 0) return false;
    const uint32_t n = count_.of(t, binding());
    if (k == 1) list(e, t, n);
    else set(k == 0 ? n - 1 : n + 1, t);
    return true;
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!e.down || (e.mods & ui::mod::kChordMask) != 0 || binding() == nullptr) return false;
    const uint32_t n = count_.of(t, binding());
    if (e.key == ui::key::kRight || e.key == ui::key::kUp) return set(n + 1, t), true;
    if (e.key == ui::key::kLeft || e.key == ui::key::kDown) return set(n - 1, t), true;
    return false;
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Pointer; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    const bool stereo = count_.stereo(t, binding());
    title = "Lanes: " + std::to_string(count_.of(t, binding())) + (stereo ? " stereo" : "");
    body = std::string(stereo ? "How many stereo lanes the cable has (1 to 8: a left / right pair each, 16 channels at most)."
                              : "How many lanes the cable has (1 to 16, in total).") +
           " Click - or + to step, the number to choose; the modules on a lane cable run once per lane.";
  }
  std::optional<double> selection(const PanelTarget& t) const override {
    const uint32_t n = count_.of(t, binding());
    return n != 0 ? std::optional<double>(static_cast<double>(n)) : std::nullopt;
  }

private:
  bool valid(const PanelTarget& t, uint32_t n) const { return doc::laneShapeValid(n, count_.stereo(t, binding())); }
  void set(uint32_t n, PanelTarget& t) {
    const doc::Binding* b = binding();
    if (b == nullptr || !valid(t, n) || n == count_.of(t, b)) return;
    (void)t.run([group = b->device, n](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setLaneCount(p, ids, group, n); });
  }
  void list(const FacePointer& e, PanelTarget& t, uint32_t now) {
    ui::Widget* host = t.menuHost();
    const doc::Binding* b = binding();
    if (host == nullptr || b == nullptr) return;
    std::vector<ui::MenuItem> menu;
    PanelTarget* target = &t;
    for (uint32_t n = 1; valid(t, n); ++n) {
      menu.push_back(ui::MenuItem::item(std::to_string(n) + (n == 1 ? " lane" : " lanes"), [target, group = b->device, n, same = n == now] {
        if (same) return;
        (void)target->run([group, n](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setLaneCount(p, ids, group, n); });
      }));
      menu.back().checked = n == now;
    }
    (void)ui::openContextMenu(*host, e.device, std::move(menu));
  }
  // − | N | +: the two ends as wide as they are high (at most a third), N between them.
  Rect part(int32_t k) const noexcept {
    const float gap = 2.0f, side = std::min(desc_.h + 4.0f, (desc_.w - 2.0f * gap) / 3.0f);
    const float x0 = k == 0 ? 0.0f : k == 1 ? side + gap : desc_.w - side;
    const float x1 = k == 0 ? side : k == 1 ? desc_.w - side - gap : desc_.w;
    return {x0, 0.5f, x1, desc_.h - 0.5f};
  }
  int32_t partAt(Vec2 l) const noexcept {
    for (int32_t k = 0; k < 3; ++k)
      if (const Rect c = part(k); l.x >= c.x0 && l.x <= c.x1 && l.y >= c.y0 && l.y <= c.y1) return k;
    return -1;
  }
  BoundCount count_;
  int32_t hover_ = -1;
};

class LaneCount final : public Element {
public:
  LaneCount(const doc::PanelElement& d, Chip chip)
      : Element(d),
        preset_(chip == Chip::ReverbPreset),
        kind_(chip == Chip::Stereo),
        bands_(chip == Chip::Bands),
        cells_(preset_ ? kPresetCells : kind_ ? kKindCells : kCells) {}

  uint32_t staticLayerCount() const noexcept override { return 1; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t) const noexcept override { return ui::lerp(th.face.body, th.face.track, 0.6f); }
  void paintStatic(ui::FacePainter& p, uint32_t) const override {
    for (size_t k = 0; k < cells_; ++k) p.roundedRect(cell(k), 3.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    const uint32_t n = env.target != nullptr ? lanesOf(*env.target) : 0u;
    for (size_t k = 0; k < cells_; ++k) {
      const Rect c = cell(k);
      const bool on = count(k) == n;
      if (on) p.roundedRect(c, 3.0f, th.face.value);
      else if (env.hovered && static_cast<int32_t>(k) == hoverCell_) p.roundedRect(c, 3.0f, ui::mulAlpha(th.face.hover, 0.35f));
      p.text({(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f}, cellText(k), kChipPx,
             on ? th.face.body : th.face.ink);
    }
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& t) const override {
    return (static_cast<uint64_t>(lanesOf(t)) << 8) | static_cast<uint64_t>(static_cast<uint8_t>(hoverCell_ + 1));
  }

  bool interactive() const noexcept override { return true; }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind == FacePointer::Kind::Move) {
      const int32_t h = cellAt(e.local);
      const bool changed = h != hoverCell_;
      hoverCell_ = h;
      return changed;
    }
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    const int32_t k = cellAt(e.local);
    if (k < 0) return false;
    choose(static_cast<size_t>(k), t);
    return true;
  }
  // SW.U4: the arrows choose the next / previous cell (Right / Down: next), as a click on it.
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!e.down || (e.mods & ui::mod::kChordMask) != 0 || binding() == nullptr) return false;
    const int dir = e.key == ui::key::kRight || e.key == ui::key::kDown ? 1 : e.key == ui::key::kLeft || e.key == ui::key::kUp ? -1 : 0;
    if (dir == 0) return false;
    const uint32_t n = lanesOf(t);
    int at = -1;
    for (size_t k = 0; k < cells_; ++k)
      if (count(k) == n) at = static_cast<int>(k);
    if (const int k = at + dir; k >= 0 && k < static_cast<int>(cells_)) choose(static_cast<size_t>(k), t);
    return true;
  }
  void choose(size_t k, PanelTarget& t) {
    const doc::Binding* b = binding();
    if (b == nullptr) return;
    const uint32_t n = count(k);
    if (n == lanesOf(t)) return;
    const doc::DeviceId group = b->device;
    if (kind_) {
      (void)t.run([group, n](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setLaneStereo(p, ids, group, n != 0); });
    } else if (preset_) {
      (void)t.run([group, n](const doc::Project& p, doc::IdSource& ids) {
        doc::ops::ReverbChange c;
        c.preset = static_cast<doc::ReverbPreset>(n);
        return doc::ops::setReverb(p, ids, group, c);
      });
    } else if (bands_) (void)t.run([group, n](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setMultibandBands(p, ids, group, n); });
    else (void)t.run([group, n](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setMatrixStages(p, ids, group, n); });
  }
  ui::Cursor cursor() const noexcept override { return ui::Cursor::Pointer; }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    if (kind_) {
      title = lanesOf(t) != 0 ? "Lanes: Stereo" : "Lanes: Mono";
      body = "Stereo: every lane is a left / right pair, and left never mixes into right (twice the channels, about twice "
             "the CPU). Mono: every lane is one channel; Lanes sends left to the even lanes and right to the odd ones. "
             "Click to change: every module on this lane cable follows.";
      return;
    }
    if (preset_) {
      const uint32_t n = lanesOf(t);
      title = "Preset: " + (n >= 1 && n <= kPresetCells ? cellText(n - 1) : std::string("-"));
      body = "Three reverbs behind the same knobs: another patch inside (sizes, diffusion, damping, modulation). Click to "
             "change; the knobs take the preset's values, Mix stays. Open the group to see and edit the modules.";
      return;
    }
    if (bands_) {
      title = "Bands: " + std::to_string(lanesOf(t));
      body = "How many bands the Multiband Split makes (2 to 5), each an output of its own. Click to change: more bands "
             "split the widest band in two; fewer remove the top band. Every other band keeps its cables and settings.";
      return;
    }
    title = "Stages: " + std::to_string(lanesOf(t));
    body = "How many times the lanes are mixed (1 to 4), with short per-lane delays (Smear) between the mixes. Click to change; "
           "open the Matrix to patch between the stages.";
  }
  std::optional<double> selection(const PanelTarget& t) const override {
    const uint32_t n = lanesOf(t);
    return n != 0 || kind_ ? std::optional<double>(static_cast<double>(n)) : std::nullopt;
  }

private:
  uint32_t count(size_t k) const noexcept {
    if (kind_) return k == 0 ? 1u : 0u;  // Stereo | Mono
    return preset_ ? static_cast<uint32_t>(k) + 1u : bands_ ? kBandCounts[k] : kStageCounts[k];
  }
  std::string cellText(size_t k) const {
    if (kind_) return k == 0 ? "Stereo" : "Mono";
    if (preset_) return std::string(doc::reverbPreset(static_cast<doc::ReverbPreset>(k + 1)).name);
    return std::to_string(count(k));
  }
  Rect cell(size_t k) const noexcept {
    const float gap = 2.0f, w = (desc_.w - gap * static_cast<float>(cells_ - 1)) / static_cast<float>(cells_);
    const float x0 = static_cast<float>(k) * (w + gap);
    return {x0, 0.5f, x0 + w, desc_.h - 0.5f};
  }
  int32_t cellAt(Vec2 l) const noexcept {
    for (size_t k = 0; k < cells_; ++k) {
      const Rect c = cell(k);
      if (l.x >= c.x0 && l.x <= c.x1 && l.y >= c.y0 && l.y <= c.y1) return static_cast<int32_t>(k);
    }
    return -1;
  }
  uint32_t lanesOf(const PanelTarget& t) const { return count_.of(t, binding()); }  // what the bound setting holds
  BoundCount count_;
  int32_t hoverCell_ = -1;
  bool preset_ = false;  // FD.6: the Reverb's preset chip
  bool kind_ = false;    // SL.1: the Stereo | Mono cells (lanesOf: 1 stereo, 0 mono)
  bool bands_ = false;   // MB.1: the Multiband Split's band count
  size_t cells_ = kCells;
};

constexpr std::string_view kStageSlots[] = {"stages"};

constexpr std::string_view kPresetSlots[] = {"preset"};
constexpr std::string_view kKindSlots[] = {"stereo"};
constexpr std::string_view kBandSlots[] = {"bands"};

std::unique_ptr<Element> makeLaneCount(const doc::PanelElement& d) { return std::make_unique<LaneStepper>(d); }
std::unique_ptr<Element> makeStageCount(const doc::PanelElement& d) { return std::make_unique<LaneCount>(d, Chip::Stages); }
std::unique_ptr<Element> makeReverbPreset(const doc::PanelElement& d) { return std::make_unique<LaneCount>(d, Chip::ReverbPreset); }
std::unique_ptr<Element> makeLaneStereo(const doc::PanelElement& d) { return std::make_unique<LaneCount>(d, Chip::Stereo); }
std::unique_ptr<Element> makeBandCount(const doc::PanelElement& d) { return std::make_unique<LaneCount>(d, Chip::Bands); }

}  // namespace

void registerLaneElement(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                     float, float, ElementFactory)) {
  reg("lanecount", "Lane Count", {}, kSlots, 100, 14, &makeLaneCount);
  reg("stagecount", "Stage Count", {}, kStageSlots, 48, 14, &makeStageCount);  // FD.4
  reg("reverbpreset", "Reverb Preset", {}, kPresetSlots, 138, 14, &makeReverbPreset);  // FD.6
  reg("lanestereo", "Stereo Lanes", {}, kKindSlots, 60, 14, &makeLaneStereo);  // SL.1
  reg("bandcount", "Band Count", {}, kBandSlots, 76, 14, &makeBandCount);  // MB.1
}

}  // namespace pq::views::panel
