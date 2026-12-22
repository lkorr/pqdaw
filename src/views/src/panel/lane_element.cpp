// FD.2 (docs/plans/FD.md "FD.2"; pq/document/modules.h "lane cables"): the N CHIP ("lanecount") of the lane modules'
// faces (Lanes, Merge, Unpack, Pack) — four cells 2 | 4 | 8 | 16, the module's lane count lit.
//
//   binding  slot 0: a Setting binding on a lane module's kLaneCountSetting. The count is read from the document (the
//            setting is no patch param: the target does not resolve it), once per document and target revision, so a
//            paint looks nothing up.
//   click    a cell runs doc::ops::setLaneCount through PanelTarget::run — one undo step, the module's inside rebuilt
//            for that N (the scene rebuilds inside it: this element is gone by then, so the click touches only the
//            target and the group id). The lit cell does nothing.
//   value    selection() is N, so other elements can show by it (Visibility).
// FD.4: "stagecount" is the same chip for the Matrix's Stages (1 | 2 | 3 | 4, a Setting binding on its
// kMatrixStagesSetting; a click runs doc::ops::setMatrixStages).
// FD.6: "reverbpreset" is the same chip with three named cells, Room | Hall | Plate (a Setting binding on the Reverb's
// kReverbPresetSetting, 1 … 3; a click runs doc::ops::setReverb). On a Reverb the N chip runs setLaneCount as elsewhere.
// SL.1: "lanestereo" is the same chip with two named cells, Stereo | Mono (a Setting binding on a lane module's
// kLaneStereoSetting: 1 Stereo, absent Mono; a click runs doc::ops::setLaneStereo — the whole lane cable, one undo
// step). The N chip counts LANES either way.
// SL.2: on a cable of stereo lanes (the bound module's kLaneStereoSetting) the N chip offers 2 | 4 | 8 only: its 16
// cell stays where it is (the cells do not move under the pointer when the kind changes), faint, and does nothing —
// 16 stereo lanes would be 32 channels (doc::laneShapeValid; the op refuses it too).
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
constexpr size_t kCells = std::size(doc::kLaneCounts);
constexpr uint32_t kStageCounts[] = {1, 2, 3, 4};
static_assert(std::size(kStageCounts) == kCells && kStageCounts[kCells - 1] == doc::kMaxMatrixStages);
constexpr uint32_t kBandCounts[] = {2, 3, 4, 5};  // MB.1
static_assert(std::size(kBandCounts) == kCells && kBandCounts[kCells - 1] == doc::kMultibandMaxBands);
constexpr float kChipPx = 7.5f;
// FD.6: the Reverb's presets (the setting holds doc::ReverbPreset: 1 … 3).
constexpr uint32_t kPresetCells = 3;

// SL.1: the kind cells (the setting holds 1 for stereo lanes; none: mono).
constexpr uint32_t kKindCells = 2;

enum class Chip : uint8_t { Lanes, Stages, ReverbPreset, Stereo, Bands };

class LaneCount final : public Element {
public:
  LaneCount(const doc::PanelElement& d, Chip chip)
      : Element(d),
        stages_(chip == Chip::Stages),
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
      const bool offered = env.target == nullptr || this->offered(*env.target, k);  // SL.2
      if (on) p.roundedRect(c, 3.0f, th.face.value);
      else if (offered && env.hovered && static_cast<int32_t>(k) == hoverCell_) p.roundedRect(c, 3.0f, ui::mulAlpha(th.face.hover, 0.35f));
      p.text({(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f}, cellText(k), kChipPx,
             on ? th.face.body : offered ? th.face.ink : ui::mulAlpha(th.face.ink, 0.28f));
    }
  }
  bool ghosted(const PanelTarget& /*t*/) const override { return false; }
  void paintGhost(ui::FacePainter&, const ElementEnv&) override {}
  uint64_t liveKey(const PanelTarget& t) const override {
    const uint64_t n = lanesOf(t);  // (first: it fills stereo_)
    return (n << 8) | (stereo_ ? 0x10000u : 0u) | static_cast<uint64_t>(static_cast<uint8_t>(hoverCell_ + 1));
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
  // SW.U4: the arrows choose the next / previous offered cell (Right / Down: next), as a click on it.
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!e.down || (e.mods & ui::mod::kChordMask) != 0 || binding() == nullptr) return false;
    const int dir = e.key == ui::key::kRight || e.key == ui::key::kDown ? 1 : e.key == ui::key::kLeft || e.key == ui::key::kUp ? -1 : 0;
    if (dir == 0) return false;
    const uint32_t n = lanesOf(t);
    int at = -1;
    for (size_t k = 0; k < cells_; ++k)
      if (count(k) == n) at = static_cast<int>(k);
    for (int k = at + dir; k >= 0 && k < static_cast<int>(cells_); k += dir)
      if (offered(t, static_cast<size_t>(k))) {
        choose(static_cast<size_t>(k), t);
        break;
      }
    return true;
  }
  void choose(size_t k, PanelTarget& t) {
    const doc::Binding* b = binding();
    if (b == nullptr) return;
    const uint32_t n = count(k);
    if (n == lanesOf(t) || !offered(t, k)) return;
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
    else if (stages_) (void)t.run([group, n](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setMatrixStages(p, ids, group, n); });
    else (void)t.run([group, n](const doc::Project& p, doc::IdSource& ids) { return doc::ops::setLaneCount(p, ids, group, n); });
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
    if (stages_) {
      title = "Stages: " + std::to_string(lanesOf(t));
      body = "How many times the lanes are mixed (1 to 4), with short per-lane delays (Smear) between the mixes. Click to change; "
             "open the Matrix to patch between the stages.";
      return;
    }
    title = "Lanes: " + std::to_string(lanesOf(t)) + (stereo_ ? " stereo" : "");
    body = stereo_ ? "How many stereo lanes the cable has (2, 4 or 8: a left / right pair each, 16 channels at most). Click to "
                     "change; the modules on a lane cable run once per lane."
                   : "How many lanes the cable has (2, 4, 8 or 16, in total). Click to change; the modules on a lane cable run "
                     "once per lane.";
  }
  std::optional<double> selection(const PanelTarget& t) const override {
    const uint32_t n = lanesOf(t);
    return n != 0 || kind_ ? std::optional<double>(static_cast<double>(n)) : std::nullopt;
  }

private:
  uint32_t count(size_t k) const noexcept {
    if (kind_) return k == 0 ? 1u : 0u;  // Stereo | Mono
    return preset_ ? static_cast<uint32_t>(k) + 1u : stages_ ? kStageCounts[k] : bands_ ? kBandCounts[k] : doc::kLaneCounts[k];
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
  // SL.2: whether cell k can be chosen — the N chip's counts on the bound module's kind of lanes (the others: all).
  bool offered(const PanelTarget& t, size_t k) const {
    if (stages_ || preset_ || kind_ || bands_) return true;
    (void)lanesOf(t);
    return doc::laneShapeValid(count(k), stereo_);
  }
  // The lane count the bound setting holds (cached per document and target revision). SL.2: with stereo_, whether the
  // bound module has stereo lanes.
  uint32_t lanesOf(const PanelTarget& t) const {
    const doc::Project* p = t.project();
    if (p == nullptr) return 0;
    const uint64_t rev = t.revision();
    if (p == of_ && rev == rev_) return lanes_;
    of_ = p;
    rev_ = rev;
    lanes_ = 0;
    stereo_ = false;
    if (const doc::Binding* b = binding())
      if (const doc::Device* d = doc::findDevice(*p, b->device).device) {
        stereo_ = doc::laneStereoOf(*d);
        if (const doc::DeviceValue* v = d->setting(b->name); v != nullptr && v->value >= 1.0 && v->value <= doc::kMaxLaneCount)
          lanes_ = static_cast<uint32_t>(v->value);
      }
    return lanes_;
  }
  mutable const doc::Project* of_ = nullptr;
  mutable uint64_t rev_ = 0;
  mutable uint32_t lanes_ = 0;
  mutable bool stereo_ = false;  // SL.2: the bound module has stereo lanes (with lanes_)
  int32_t hoverCell_ = -1;
  bool stages_ = false;  // FD.4: the Matrix's Stages chip
  bool preset_ = false;  // FD.6: the Reverb's preset chip
  bool kind_ = false;    // SL.1: the Stereo | Mono cells (lanesOf: 1 stereo, 0 mono)
  bool bands_ = false;   // MB.1: the Multiband Split's band count
  size_t cells_ = kCells;
};

constexpr std::string_view kStageSlots[] = {"stages"};

constexpr std::string_view kPresetSlots[] = {"preset"};
constexpr std::string_view kKindSlots[] = {"stereo"};
constexpr std::string_view kBandSlots[] = {"bands"};

std::unique_ptr<Element> makeLaneCount(const doc::PanelElement& d) { return std::make_unique<LaneCount>(d, Chip::Lanes); }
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
