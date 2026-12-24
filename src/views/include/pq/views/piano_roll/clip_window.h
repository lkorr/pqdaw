#pragma once

// PR.1 (docs/plans/UX.md D1–D3): the floating clip editor.
//
// Preferences → Display → Windows → Clip Editor: Docked (Live's layout, the default: the clip view in the detail view)
// or Floating (ViewPrefs::floatingClipEditor). Floating, a MIDI clip opened anywhere (a click on it in the arrangement,
// in a project-patch lane, a double-click, Shift+Tab / the status bar's Clip selector) shows in a ClipWindow — a
// ui::FloatingWindow over the app that stays open while the user works elsewhere — and the detail view shows the device
// chain instead (an audio clip keeps the docked audio editor).
//
// The editor in the window is the SAME widget as the docked one: the shell's ClipView itself moves into the window
// (and back into the detail view's clip slot when the window closes), so every gesture, key (Ctrl+Q, Ctrl+D, arrows,
// Esc deselects), the transport keys and the focus work as docked. One window follows the clips the user opens
// (another clip retargets it); its pin (title bar) keeps it on its clip, and the next clip then opens a second window
// with a ClipView of its own. The pianoroll actions act on the clip view last pressed in (ViewContext::activeClipView).
// × or Esc (with the focus on the window, not in the roll, where Esc deselects) closes a window, and the following one
// stays closed (ZW.6: ViewPrefs::clipWindowOpen; Ctrl+Alt+E does both ways, a double-click opens it); a window whose clip
// is deleted closes. Pinned windows open offset from the following one.
// ZW.4: the following window and the sample window are ONE place on the screen (placeEditor, audio_clip/sample_window.h):
// by the clip until the user drags it somewhere, then there (ViewPrefs::clipWindow*); opening one closes the other.
//
// PR.2, ZW.4: each window is joined to its clip's box where it is drawn (the arrangement's lane, or the clip's
// project-patch lane while the patch view is shown) by the sample window's lens (audio_clip/sample_window.h SampleLens):
// the frame around the clip, a line from its corners to the window's, the faces between tinted in the clip's colour. It
// grows when the window opens and glides to the next clip. A clip scrolled out of view: a tether with an arrow
// (pq/views/shell/tethers.h) says where it is.
//
// CPU: nothing runs while idle; the windows react to clip opens, document changes (one lookup per open window) and
// presses (one hit test).
// UI thread only.

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pq/document/model.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;
class ClipView;
class ClipWindows;

class ClipWindow : public ui::FloatingWindow {
public:
  static constexpr float kMinW = 420.0f, kMinH = 220.0f;  // logical px: the least size (the first: kEditorWidth / kEditorHeight)

  // Takes `view` as its content (the docked one when `docked`).
  ClipWindow(std::string name, ClipWindows& owner, std::unique_ptr<ClipView> view, bool docked);
  ClipView& view() const noexcept { return *view_; }
  // The clip it shows (the view's target).
  doc::ClipRef clip() const;
  bool pinned() const noexcept;
  void setPinned(bool on);
  ui::Toggle& pinButton() const noexcept { return *pin_; }
  // Whether it holds the shell's (docked) clip view, else one of its own.
  bool holdsDocked() const noexcept { return docked_; }

  void setColour(ui::Rgba c);  // the clip's: the window's edge, as the lens
  ui::Rgba colour() const noexcept { return colour_; }

  bool onKey(const ui::KeyEvent& e) override;
  ui::InfoText info() const override;
  void paintOver(ui::PaintContext& ctx) override;

protected:
  void arrangeBody(ui::LayoutPass& pass, const ui::IRect& body) override;

private:
  friend class ClipWindows;
  ClipWindows& owner_;
  ClipView* view_ = nullptr;
  ui::Toggle* pin_ = nullptr;
  bool docked_ = false;
  ui::Rgba colour_{};
  Geometry placedAt_{};      // as placed or left by the user
  ui::IRect cameFrom_{};     // ZW.4: the clip the sample window it took the place of was joined to
};

class ClipWindows : private ui::TreeObserver {
public:
  // `docked`: the shell's clip view (in the ClipDetail slot).
  ClipWindows(Shell& shell, ClipView& docked);
  ~ClipWindows() override;
  ClipWindows(const ClipWindows&) = delete;
  ClipWindows& operator=(const ClipWindows&) = delete;

  // Shows `clip` in a window: the one already showing it, else the unpinned one (retargeted), else a new one. With
  // `focus` its notes get the keys. Null in Docked mode or for a clip that is not a note clip.
  ClipWindow* show(const doc::ClipRef& clip, bool focus);
  // The open windows, oldest first.
  std::vector<ClipWindow*> windows() const;
  ClipWindow* unpinned() const;
  void close(ClipWindow& w);
  void closeAll();
  void dismiss(ClipWindow& w);  // ZW.6: closed by the user: the following window stays closed (ViewPrefs::clipWindowOpen)
  ClipView& docked() const noexcept { return docked_; }
  // PR.2: runs after a window opened, retargeted or closed (the tethers follow); a token that dies with this object.
  std::function<void()> onChanged;
  // ZW.4: a clip as the arrangement draws it, inside the lanes' viewport (device px; empty: out of view).
  struct Box {
    ui::IRect box{}, viewport{};
  };
  std::function<Box(const doc::ClipRef&)> clipBox;
  static ui::IRect takeCameFrom(ClipWindow& w) { return std::exchange(w.cameFrom_, {}); }
  std::weak_ptr<bool> life() const noexcept { return alive_; }

private:
  friend class ClipWindow;
  void onPointerDown(ui::Vec2 pos) override;
  void onClosed(ClipWindow* w);
  void putAway();  // the following window, while it is kept closed
  void onDocument();
  void onView(uint32_t bits);
  void retitle(ClipWindow& w) const;
  void pinChanged(ClipWindow& w);
  void geometryChanged(const ui::FloatingWindow& w);
  ui::FloatingWindow::Geometry geometryFor(const doc::ClipRef& clip, std::optional<ui::IRect> current) const;
  ui::FloatingWindow::Geometry firstGeometry() const;
  float pressX_ = 0.0f;  // the last press (device px)

  ui::UiTree& tree_;  // (not the Shell: the widgets outlive it)
  ui::OverlayLayer& overlay_;
  ViewContext& ctx_;
  ClipView& docked_;
  ui::Widget& slot_;  // the detail view's clip slot (the docked view's home)
  std::vector<ClipWindow*> open_;
  ViewContext::Subscription docSub_, viewSub_;
  bool clipShown_ = false;  // the detail view was shown in Clip mode (kLayout: a switch to it opens the window)
  bool floating_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

// The shell's floating clip editors (installClipView creates them; null before).
ClipWindows* clipWindows(const Shell& shell);

}  // namespace pq::views
