#pragma once

// GU2.1 (docs/plans/GU2.md): the GROOVE WINDOW — a floating window (ui::FloatingWindow) over the arrangement that shapes
// the groove of a selection (GrooveStrip, groove_strip.h: the state and every edit).
//
//   ┌ Groove   Drums, Bass · bars 2 – 5 ─────────────── × ┐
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

class GrooveWindow final : public ui::FloatingWindow {
public:
  static constexpr float kW = 640.0f, kH = 474.0f, kMinW = 560.0f, kMinH = 440.0f, kEnvelopeH = 86.0f;

  GrooveWindow(GrooveStrip& strip, std::shared_ptr<GrooveStrip*> owner);
  ~GrooveWindow() override;
  void refresh();
  GrooveCurve& curve() const noexcept { return *curve_; }
  groove::GrooveCircle& circle() const noexcept { return *circle_; }
  GrooveEnvelope& envelope() const noexcept { return *envelope_; }
  bool varying() const noexcept { return varying_; }
  void setVarying(bool on);  // the envelope's row (the window grows by it)

  bool onKey(const ui::KeyEvent& e) override;
  ui::InfoText info() const override;

protected:
  void arrangeBody(ui::LayoutPass& pass, const ui::IRect& body) override;

private:
  void onMode(int32_t mode, groove::GrooveCircle::Gesture g);
  GrooveStrip& s_;
  std::shared_ptr<GrooveStrip*> owner_;
  std::unique_ptr<groove::ControlsHost> host_;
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
