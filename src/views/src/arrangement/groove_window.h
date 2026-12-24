#pragma once

// GU2.1 (docs/plans/GU2.md): the GROOVE WINDOW — a floating window (ui::FloatingWindow) over the arrangement that shapes
// the groove of a selection (GrooveStrip, groove_strip.h: the state and every edit).
//
//   ┌ Groove   Drums, Bass · bars 2 – 5 ─────────────── × ┐
//   │ Moves 12 of 15 notes, by up to 89 ms    [Warp Them] │   BR25.C: what it moves, or why nothing does and the click for it
//   │ ┌ GrooveCurve ───────────────────────────────────┐ │   one bar of the pattern (one cycle when that is longer),
//   │ │  straight time a faint diagonal, nodes drag     │ │   fitted to the width whatever the arrangement's zoom
//   │ └────────────────────────────────────────────────┘ │
//   │  [Beat][Bar][2 Bars][4 Bars]                       │   how long the pattern is = which layer is edited
//   │   ╭ GrooveCircle ╮   groove::Controls (Panel)       │
//   │   ╰──────────────╯                                  │
//   │ (Swing    ) ┌ GrooveEnvelope: the value over the   │   only while "Vary Over Time" is on
//   │ (Hardness ) │ highlighted bars; click adds a point │
//   │ (Mode     ) └──────────────────────────────────────┘
//   │  [Vary Over Time][Move Automation]  [Remove][Done]  │
//   └─────────────────────────────────────────────────────┘
// GU3 (docs/plans/GU3.md): a selection that plays several DIFFERENT grooves gets a row per groove at the top (GrooveRow),
// then the "All" row; the rest edits the focused one:
//   │ ▌Tracks 1, 2, 5    ◔  Swing 48%  ├────●──┤  48%  │   its fader and circle work in place; a click opens the rest of
//   the window (the curve, the big circle, the controls) under the list, on that groove, another click closes it again:
//   with several grooves the window opens as the list alone, so the tracks stay in view
//   │ ▌Tracks 3, 4, 6    ◔  3L 5s      ├───●───┤   0%  │   up to kShownRows of them show, the rest scroll
//   │  All  Swing ├───●───┤ +0   [Make All the Same]     │   every groove's swing by the same amount
// The arrangement stays usable beside it, and the window follows its selection. UI thread only; frames only while the
// transport plays (the circle's hand).

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "../common/groove_circle.h"
#include "../common/groove_controls.h"
#include "groove_strip.h"
#include "pq/ui/overlay.h"
#include "pq/views/view_context.h"

namespace pq::views::arrangement {

// The pattern's curve: x = when a written position plays, y = where in the cycle it is written.
class GrooveCurve : public ui::Control {
public:
  explicit GrooveCurve(GrooveStrip& strip);
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override;
  void onHoverChanged(bool hovered) override;
  void onFrame(double now) override;  // flushes the gesture's pending preview
  ui::Cursor cursorAt(ui::Vec2 p) const override;
  bool dragging() const noexcept { return ed_.dragging(); }
  bool cancelDrag();
  // Device position of a node in the cycle starting `cycle` ticks into the pattern (tests, scenes); {}: none.
  ui::Vec2 nodePos(Ticks cycle, int node) const;

private:
  void sync() const;
  GrooveStrip& s_;
  mutable groove::GrooveEditor ed_;
  mutable groove::GrooveEditor composed_;  // what plays, where the other layer warps too
};

// One groove parameter over the highlighted range (GL.7's automation lanes, written in every target groove): a click adds
// a point (on the beats; Shift: free), a drag moves one, a double or right click removes it. The document changes at the
// release: one undo step.
class GrooveEnvelope : public ui::Control {
public:
  explicit GrooveEnvelope(GrooveStrip& strip);
  void setKind(doc::ParamKind k);
  doc::ParamKind kind() const noexcept { return kind_; }
  void refresh();
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override;
  void onHoverChanged(bool hovered) override;
  ui::Cursor cursorAt(ui::Vec2 p) const override;
  bool cancelDrag();
  std::span<const doc::Breakpoint> points() const noexcept { return pts_; }
  ui::Vec2 posOf(double tick, double value) const;  // device px

private:
  double lo() const;  // the value at the lane's foot / top
  double hi() const;
  double valueAt(float y, bool free) const;
  Ticks tickAt(float x, bool free) const;
  int hit(ui::Vec2 p) const;  // the point under p (−1: none)
  std::string valueText(double v) const;
  void commit();
  GrooveStrip& s_;
  doc::ParamKind kind_ = doc::ParamKind::GrooveSwing;
  std::vector<doc::Breakpoint> pts_;  // the range's points as shown (a drag's proposal while one runs)
  double base_ = 0.0;                 // the value with no points
  int drag_ = -1, hover_ = -1;
};

// One of the selection's grooves: where it plays, its circle, its name, its swing.
class GrooveRow : public ui::Control {
public:
  GrooveRow(GrooveStrip& strip, size_t index);
  void refresh(bool open);  // open: the window shows its controls
  std::function<void(size_t)> onPick;
  groove::GrooveCircle& circle() const noexcept { return *circle_; }
  ui::Fader& swing() const noexcept { return *swing_; }
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void arrange(ui::LayoutPass& pass) override;
  ui::Cursor cursorAt(ui::Vec2) const override { return ui::Cursor::Pointer; }

private:
  GrooveStrip& s_;
  size_t i_;
  groove::GrooveCircle* circle_ = nullptr;
  ui::Fader* swing_ = nullptr;
  std::string tracks_, bars_, name_, value_;
  bool on_ = false, open_ = false;
  ui::Rgba colour_{};
};

class GrooveWindow final : public ui::FloatingWindow {
public:
  static constexpr float kW = 640.0f, kH = 502.0f, kMinW = 560.0f, kMinH = 468.0f, kEnvelopeH = 86.0f;
  static constexpr float kReachH = 28.0f;       // BR25.C: the line that says what moves (with the gap under it)
  static constexpr size_t kShownRows = 4;       // more grooves scroll
  static constexpr float kAllH = 24.0f, kRowGap = 2.0f;

  GrooveWindow(GrooveStrip& strip, std::shared_ptr<GrooveStrip*> owner);
  ~GrooveWindow() override;
  void refresh();
  void refreshReach();  // GrooveStrip::reach() shown (BR25.C)
  GrooveCurve& curve() const noexcept { return *curve_; }
  groove::GrooveCircle& circle() const noexcept { return *circle_; }
  GrooveEnvelope& envelope() const noexcept { return *envelope_; }
  bool varying() const noexcept { return varying_; }
  // The rows (GU3): none while the selection plays one groove.
  size_t rowCount() const noexcept { return shownRows_; }
  GrooveRow& row(size_t i) const noexcept { return *rows_[i]; }
  // The focused groove's controls: always with one groove; with several, once a row was clicked.
  bool detail() const noexcept { return shownRows_ == 0 || detail_; }
  void setDetail(bool on);
  void place();        // the size its content needs, at the place the user left it (else low over the lanes), on screen
  void userPlaced();   // a drag or a resize ended
  void setVarying(bool on);  // the envelope's row (the window grows by it)

  bool onKey(const ui::KeyEvent& e) override;
  ui::InfoText info() const override;

protected:
  void arrangeBody(ui::LayoutPass& pass, const ui::IRect& body) override;

private:
  void onMode(int32_t mode, groove::GrooveCircle::Gesture g);
  void refreshRows();
  float listHeight() const noexcept;  // logical px of the rows and the All row (0: one groove)
  float rowHeight() const noexcept;   // lower with more rows
  size_t visibleRows() const noexcept;
  GrooveStrip& s_;
  std::shared_ptr<GrooveStrip*> owner_;
  std::unique_ptr<groove::ControlsHost> host_;
  ui::ScrollView* scroll_ = nullptr;
  ui::Scrollbar* bar_ = nullptr;
  ui::Widget* list_ = nullptr;
  std::vector<GrooveRow*> rows_;  // grown, never removed (one may be handling the press that regroups them)
  size_t shownRows_ = 0;
  bool detail_ = false;
  size_t shownFocus_ = 0;  // the picked row last brought into view
  float detailH_ = kH;  // its height without the rows and the envelope (a resize changes it)
  ui::Widget* reach_ = nullptr;
  ui::Label* reachText_ = nullptr;
  ui::Button* reachAct_ = nullptr;
  ui::Label* hint_ = nullptr;
  ui::Widget* all_ = nullptr;
  ui::Fader* allSwing_ = nullptr;
  ui::Label* allValue_ = nullptr;
  GrooveCurve* curve_ = nullptr;
  ui::Widget* spans_ = nullptr;
  ui::Toggle* span_[groove::kPeriodCount] = {};
  groove::GrooveCircle* circle_ = nullptr;
  groove::Controls* controls_ = nullptr;
  GrooveEnvelope* envelope_ = nullptr;
  ui::Widget* kinds_ = nullptr;
  ui::Toggle* kind_[3] = {};
  bool varying_ = false;
  Ticks shownFor_ = -1;  // the section refresh() last showed
  ui::Widget* footer_ = nullptr;
  ui::Toggle* vary_ = nullptr;
  ui::Toggle* automation_ = nullptr;
  ui::Button* remove_ = nullptr;
  ViewContext::Subscription viewSub_;
};

// Opens it over `view` (null: no overlay layer), at its last place; `owner` is told when it closes.
GrooveWindow* openGrooveWindow(ArrangementView& view, GrooveStrip& strip, const std::shared_ptr<GrooveStrip*>& owner);
void closeGrooveWindow(GrooveWindow& w);

}  // namespace pq::views::arrangement
