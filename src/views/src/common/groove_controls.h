#pragma once

// GM.2 (docs/plans/DR.md "GM.2"): the groove header's controls, shared by the piano roll's Groove lane header, the
// arrangement's groove strip header and the circuit's groove block (GL.2) — one widget, three hosts. It edits a
// doc::Groove (pq/document/groove.h: generator + offsets) — one LAYER of a track's groove section, the track's edited
// one (GL.4: ViewContext::grooveLayer) — through its host, which owns the gesture (one undo step per drag:
// groove_layer.h LayerGesture) and stores through the one write path, doc::ops::setGrooveLayer:
//   ÷ Divisions   the period in n equal steps — and the grid of the track there (doc::grooveSetDivisions: the MOS and
//                 the hand offsets go)
//   Amount        how much of the groove plays
//   MOS           "—" (plain division) then every aLbs with a + b = n, shown "3L 5s" (doc::grooveMosList /
//                 grooveSetMos; a pick on a plain division starts at 2:1)
//   Hardness      HardnessSlider: centre = equal steps, right = harder (L grows), left = the mirrored family; shows
//                 L:s ("2:1"); the ends are labelled with the equal division it collapses to (nS on the left, nL on
//                 the right); snaps to 1:1, 3:2, 2:1, 3:1, 4:1 and their mirrors within kHardnessSnapPx, Shift: free
//   Mode          which mode of the MOS the cycle plays (GL.2: GrooveMos::rotation, shown M1 = the brightest … the
//                 darkest, in generator order; doc::grooveSetRotation)
//   Reset         clears the hand offsets (the nodes back where the controls put them)
//   Swing         ± 100 %, the arpeggiator's Groove number (groove_editor.h withSwingPercent), shown as a number
// Private to pq_views. UI thread only; nothing here runs per frame (refresh() on a document / gesture change).

#include <array>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/groove.h"
#include "pq/document/model.h"
#include "pq/ui/controls.h"
#include "pq/ui/widget.h"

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

class Controls : public ui::Widget {
public:
  // `wide`: the arrangement's header (the swing number in its own label "swing-value"); else the roll's 76-px column
  // (the "swing-label" reads the number while there is swing).
  Controls(ControlsHost& host, bool wide);
  void refresh();
  // GL.7: a right-click over Hardness, Swing or Mode (bubbled up from the control) opens "Show Automation".
  bool onPointer(const ui::PointerEvent& e) override;

private:
  void showSwing(double percent);
  ControlsHost& host_;
  bool wide_;
  ui::DragBox* divisions_ = nullptr;
  ui::DragBox* amount_ = nullptr;
  ui::Dropdown* mos_ = nullptr;
  HardnessSlider* hardness_ = nullptr;
  ui::DragBox* rotation_ = nullptr;
  ui::Button* reset_ = nullptr;
  ui::Fader* swing_ = nullptr;
  ui::Label* swingLabel_ = nullptr;
  ui::Label* swingValue_ = nullptr;  // wide only
  int32_t mosFor_ = -1;              // the division count the MOS list was built for
};

}  // namespace pq::views::groove
