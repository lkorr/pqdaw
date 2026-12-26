#pragma once

// CW.1 (docs/plans/UX.md D1, D2, D4): the floating circuit window.
//
// Preferences → Display → Windows → Circuit: In place (the default: the project patch view takes the track area, the
// arrangement morphing into it) or Floating (ViewPrefs::circuitMode). Floating, the circuit view's usual toggles
// (view.togglePatch, the control bar's button, "Open in Circuit View", Ctrl+Alt+C) open it in a CircuitWindow — a
// ui::FloatingWindow beside the arrangement, which stays shown — holding the SAME ProjectPatchView (moved out of its slot
// and back when the window closes), so everything in it works as in place. × or Esc (with the focus on the window
// itself, not in the canvas) closes it, as the toggle does.
//
// Selection is shared both ways while it floats: a track selected in the arrangement frames its band in the window
// (ProjectPatchView::focusBand); a block selected in the window selects its track in the arrangement and scrolls its row
// into view. The window is tethered (pq/views/shell/tethers.h) to the selected track's lane in the arrangement.
// The window's place and size are app settings (ViewPrefs::circuitWindow*).
//
// CPU: nothing runs while idle; the window reacts to the toggle, selection changes and the tether layer's updates.
// UI thread only.

#include <memory>

#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;
class ArrangementView;
namespace project_patch {
class ProjectPatchView;
}

class CircuitWindow : public ui::FloatingWindow {
public:
  // Logical px: the first opening (less when the panels are smaller), and the least size.
  static constexpr float kWidth = 1000.0f, kHeight = 600.0f, kMinW = 420.0f, kMinH = 260.0f;
  explicit CircuitWindow(project_patch::ProjectPatchView& view);
  project_patch::ProjectPatchView& view() const noexcept { return view_; }
  bool onKey(const ui::KeyEvent& e) override;
  ui::InfoText info() const override;

protected:
  void arrangeBody(ui::LayoutPass& pass, const ui::IRect& body) override;

private:
  project_patch::ProjectPatchView& view_;
  ui::Widget* layouts_ = nullptr;  // IS.5: Classic | Islands, in the title bar; null while Classic is shelved
};

class CircuitWindows {
public:
  CircuitWindows(Shell& shell, project_patch::ProjectPatchView& view);
  ~CircuitWindows();
  CircuitWindows(const CircuitWindows&) = delete;
  CircuitWindows& operator=(const CircuitWindows&) = delete;

  // The open window (null: closed, or the circuit is in place).
  CircuitWindow* window() const noexcept { return window_; }
  project_patch::ProjectPatchView& view() const noexcept { return view_; }

private:
  void place(bool on);
  void onClosed();
  void onView(uint32_t bits);
  void selectionChanged();
  ui::FloatingWindow::Geometry firstGeometry() const;
  ArrangementView* arrangement() const;

  ui::UiTree& tree_;
  ui::OverlayLayer& overlay_;
  ViewContext& ctx_;
  project_patch::ProjectPatchView& view_;
  ui::Widget& trackArea_;
  CircuitWindow* window_ = nullptr;
  ViewContext::Subscription viewSub_;
  bool floating_ = false;
  bool syncing_ = false;  // a selection being passed on (not echoed back)
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

// The shell's floating circuit (installProjectPatch creates it with installCircuitWindows; null before).
CircuitWindows* circuitWindows(const Shell& shell);
void installCircuitWindows(Shell& shell, project_patch::ProjectPatchView& view);

}  // namespace pq::views
