#pragma once

// GM.2 (docs/plans/DR.md "GM.2"): the groove header's controls, shared by the piano roll's Groove lane header, the
// arrangement's groove strip header and the circuit's groove block (GL.2) — one widget, three hosts. It edits a
// doc::Groove (pq/document/groove.h: generator + offsets) — one LAYER of a track's groove section, the track's edited
// one (GL.4: ViewContext::grooveLayer) — through its host, which owns the gesture (one undo step per drag:
// groove_layer.h LayerGesture) and stores through the one write path, doc::ops::setGrooveLayer:
//   ÷ Divisions   the period in n equal steps — and the grid of the track there (doc::grooveSetDivisions: on
//                 the MOS nearest half and half, the hardness kept, the hand offsets gone)
//   Amount        how much of the groove plays
//   MOS           "—" (plain division) then one entry per FAMILY {a, b}, a + b = n (GC.1: doc::grooveMosList; aLbs and
//                 bLas are one family, the hardness's left half plays the mirror), each shown as it sounds
//                 (doc::grooveMosPairShown: "5L 3s" while the hardness is left of centre); a pick is
//                 doc::grooveSetMosPair (its own family: nothing; a plain division starts at 2:1)
//   Hardness      HardnessSlider: centre = equal steps, right = harder (L grows), left = the mirrored family; shows
//                 L:s ("2:1"); the ends are labelled with the equal division it collapses to (nS on the left, nL on
//                 the right); snaps to 1:1, 3:2, 2:1, 3:1, 4:1 and their mirrors within kHardnessSnapPx, Shift: free
//   Mode          which mode of the MOS the cycle plays (GL.2: GrooveMos::rotation, shown M1 = the brightest … the
//                 darkest, in generator order; doc::grooveSetRotation)
//   Reset         clears the hand offsets (the nodes back where the controls put them)
//   Swing         ± 100 %, the arpeggiator's Groove number (groove_editor.h withSwingPercent), shown as a number
//
// Three looks (Controls::Style): Column (the roll's 76-px column), Wide (the arrangement strip's header: five 16-px
// rows) and Panel (GC.1, the circuit's groove circle panel, kPanelHeight tall):
//
//     ┌Even─┐┌1L 7s┐┌2L 6s┐┌3L 5s┐┌4L 4s┐      MosPicker: a tile per family (Even first), the selected one in the
//     │▮▮▮▮▮││▮▯▯▯▯││▮▯▯▮▯││▮▯▮▯▯││▮▯▮▯▮│      accent; one row of tall tiles with the rhythm drawn under the name,
//     └─────┘└─────┘└─────┘└─────┘└─────┘      or two rows of names (> 5 tiles); past 10, a "More" tile's menu
//     Mode 3 / 8                  LssLssLs     ModeSlider: a notch per mode, the thumb snaps (drag = one gesture)
//     ├──┼──●──┼──┼──┼──┼──┤
//     Steps     [ − ]   ÷ 8   [ + ]            the divisions as a stepper (DivisionBox: drag sideways, wheel,
//     Hardness  [5 ·····|··2:1····· 3]          double-click types)
//     Swing     [────────●────────]  0%
//     Amount    [100%]         [Reset Nodes]
// Private to pq_views. UI thread only; nothing here runs per frame (refresh() on a document / gesture change).

#include <array>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/groove.h"
#include "pq/document/model.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views::groove {

// What a groove header edits through (RollState's Groove lane, the arrangement's GrooveStrip, the circuit's
// TrackGroove): a thin adapter over the host's gesture and doc::ops::setGrooveLayer.
class ControlsHost {
public:
  virtual ~ControlsHost() = default;
  virtual bool grooveEditable() const = 0;           // there is a groove (stored or a draft) to edit
  virtual doc::Groove grooveShown() const = 0;       // what is shown now (a gesture's proposal while one runs)
  // A gesture: begin, preview (stores at most once per frame), end (commit: ONE undo step; cancel: nothing).
  virtual void grooveBegin(std::string label) = 0;
  virtual bool grooveGestureOpen() const = 0;
  virtual doc::Groove grooveBase() const = 0;        // the groove the running gesture started from
  virtual void groovePreview(const doc::Groove& g) = 0;
  virtual void grooveEnd(bool commit) = 0;
  // One plain edit (one undo step).
  virtual void grooveApply(const doc::Groove& g, std::string_view label) = 0;
  virtual void grooveStatus(std::string text) = 0;
  virtual void grooveControlsDone() {}               // after a click-type edit (the roll: focus back to the notes)
  // GL.7: right-click Hardness / Swing / Mode → "Show Automation": the edited layer's lane of `k` (ParamRef::groove)
  // under the host's track, as any knob's (ViewContext::showAutomation). False: this host offers none.
  virtual bool grooveCanAutomate() const { return false; }
  virtual void grooveShowAutomation(doc::ParamKind /*k*/) {}
  // MM.1 / MM.2: MIDI mapping — the context (MIDI Map mode, the mappings) and the edited layer's param of `k`
  // (ParamRef::groove). With both, the right-click menu carries MIDI Learn (knob_curve_menu.h appendMidiLearnItems) and
  // MIDI Map mode tints Hardness, Swing and Mode, labels the mapped ones and a click picks one. Null / nullopt: none.
  virtual ViewContext* grooveContext() const { return nullptr; }
  virtual std::optional<doc::ParamRef> grooveParam(doc::ParamKind /*k*/) const { return std::nullopt; }
};

inline constexpr float kHardnessSnapPx = 4.0f;  // logical px (less on a narrow slider: HardnessSlider::pick)
// The hardness snap targets: L:s = 1:1, 3:2, 2:1, 3:1, 4:1 and their mirrors, as h = (L − s) / (L + s), ascending.
std::span<const double> hardnessSnaps() noexcept;

// The hardness control: a horizontal bipolar slider over h ∈ [−1, 1], absolute (the thumb goes where the pointer is).
class HardnessSlider : public ui::ValueControl {
public:
  explicit HardnessSlider(std::string name);
  // The MOS whose hardness this is (the end labels; nL == 0: none — drawn "—", inert).
  void setMos(doc::GrooveMos m);
  doc::GrooveMos mos() const noexcept { return mos_; }
  // Device x of a hardness on the slider's travel, and back (tests; the snap).
  float xOf(double h) const noexcept;
  double hardnessAt(float x) const noexcept;
  const std::string& ratioText() const noexcept { return valueText(); }  // "2:1"

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override;

private:
  void track(float& x0, float& w) const noexcept;
  double pick(float x, ui::Mods mods) const noexcept;
  doc::GrooveMos mos_;
  bool down_ = false;
};

// GC.1: the groove panel's MOS families as a grid of tiles: "Even" (the plain division) then one per family {a, b}
// (doc::grooveMosList), labelled as it sounds (doc::grooveMosPairShown). Up to kSlots tiles: ≤ kPerRow in one row of
// tall tiles (the family's rhythm drawn under its name: its brightest mode at the current L:s, 2:1 without one), more
// in two rows of names; past kSlots the last tile is "More" (the selected family's name when it is one of the rest),
// whose menu lists the rest. A click on a tile = onPick (one edit); the items are rebuilt only when the division count
// or the mirrored side changes.
class MosPicker : public ui::Control {
public:
  static constexpr int32_t kPerRow = 5;
  static constexpr int32_t kSlots = 2 * kPerRow;
  explicit MosPicker(std::string name);
  void setGroove(const doc::Groove& g);
  // A tile picked: the family (stored a ≤ b), or {} for Even.
  std::function<void(doc::GrooveMos pair)> onPick;

  // --- what is shown (tests) ---
  size_t slotCount() const noexcept;
  ui::IRect slotRect(size_t slot) const noexcept;  // device px (last layout)
  const std::string& slotLabel(size_t slot) const noexcept;
  int32_t selectedSlot() const noexcept;           // the selected item's tile (the "More" tile for one of the rest)
  bool overflow() const noexcept { return items_.size() > static_cast<size_t>(kSlots); }

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onHoverChanged(bool hovered) override;
  ui::Cursor cursorAt(ui::Vec2 pos) const override;

private:
  struct Item {
    doc::GrooveMos pair;          // stored a ≤ b; {} = Even
    std::string label;            // as it sounds
    std::vector<uint8_t> steps;   // the brightest mode's word as it sounds: 1 = L, 0 = s (Even: all 1)
  };
  int32_t slotAt(ui::Vec2 p) const noexcept;
  void pickSlot(int32_t slot, ui::Vec2 at);
  std::vector<Item> items_;
  std::string more_;           // the "More" tile's label
  int32_t divisions_ = -1;
  bool mirrored_ = false;
  int32_t selected_ = 0;       // the selected item
  float hardness_ = 0.0f;
  int32_t hover_ = -1, press_ = -1;
};

// GC.1: the mode as a horizontal notched slider: one notch per mode of the MOS (0 = the brightest … count − 1),
// absolute (a press jumps to the nearest notch, a drag follows it, snapping), the wheel steps; "Mode 3 / 8" and the
// mode's word above the track. Inert (drawn "no MOS") with fewer than two modes. A ValueControl: a drag is one
// gesture, Esc / capture loss cancel it.
class ModeSlider : public ui::ValueControl {
public:
  explicit ModeSlider(std::string name);
  void setModes(int32_t count, std::string word);
  int32_t count() const noexcept { return count_; }
  const std::string& word() const noexcept { return word_; }
  float xOfMode(int32_t mode) const noexcept;  // device x of a notch (tests)
  int32_t modeAt(float x) const noexcept;
  float trackY() const noexcept;               // device y of the track's centre

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override;

private:
  void track(float& x0, float& w) const noexcept;
  int32_t count_ = 0;
  std::string word_;
  bool down_ = false;
};

// GC.1: the panel's division count: "÷ 8" set large, drag sideways (right = more), wheel, double-click or Ctrl+click
// to type; the [−] [+] beside it are Buttons of the Controls.
class DivisionBox : public ui::DragBox {
public:
  DivisionBox(std::string name, ui::ValueSpec spec);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::Cursor cursorAt(ui::Vec2 pos) const override;
};

class Controls : public ui::Widget {
public:
  // Column: the roll's 76-px column (the "swing-label" reads the number while there is swing). Wide: the arrangement's
  // header (the swing number in its own label "swing-value"). Panel (GC.1): the groove circle panel — the MOS tiles,
  // the mode slider, the divisions stepper, captioned rows; no MOS dropdown, no mode box.
  enum class Style : uint8_t { Column, Wide, Panel };
  static constexpr float kPanelHeight = 48 + 34 + 26 + 3 * 18 + 5 * 6;  // the Panel style's rows and gaps (logical px)
  Controls(ControlsHost& host, Style style);
  void refresh();
  // GL.7: a right-click over Hardness, Swing or Mode (bubbled up from the control) opens "Show Automation".
  // MM.2: in MIDI Map mode a left press on one of them picks it (ViewContext::setMidiMapTarget) instead of moving it.
  bool onPointer(const ui::PointerEvent& e) override;
  void paintOver(ui::PaintContext& ctx) override;  // MM.2: the MIDI Map marks
  // MM.2: the mappable controls (Hardness, Swing, Mode) and their params (tests; the marks).
  struct Mappable {
    ui::Widget* widget = nullptr;
    doc::ParamKind kind{};
  };
  std::vector<Mappable> mappables() const;

private:
  void syncMidiMap();  // MM.2: the mode on / off (the controls pass presses to this while it is on)
  std::optional<doc::ParamRef> mappableParam(doc::ParamKind k) const;  // the host's, when it can be mapped now
  void showSwing(double percent);
  void stepDivisions(int32_t delta);
  ControlsHost& host_;
  Style style_;
  ui::DragBox* divisions_ = nullptr;
  ui::Button* divDown_ = nullptr;  // Panel
  ui::Button* divUp_ = nullptr;    // Panel
  ui::DragBox* amount_ = nullptr;
  ui::Dropdown* mos_ = nullptr;     // Column / Wide
  MosPicker* picker_ = nullptr;     // Panel
  HardnessSlider* hardness_ = nullptr;
  ui::DragBox* rotation_ = nullptr; // Column / Wide
  ModeSlider* mode_ = nullptr;      // Panel
  ui::Button* reset_ = nullptr;
  ui::Fader* swing_ = nullptr;
  ui::Label* swingLabel_ = nullptr;
  ui::Label* swingValue_ = nullptr;  // Wide / Panel
  int32_t mosFor_ = -1;              // the division count the MOS list was built for
  bool mosMirrored_ = false;         // ... and its side (doc::grooveMosMirrored)
  ViewContext::Subscription mapSub_;  // MM.2: view_change::kMidiMap
  bool mapSubscribed_ = false;
  bool mapMode_ = false;
};

}  // namespace pq::views::groove
