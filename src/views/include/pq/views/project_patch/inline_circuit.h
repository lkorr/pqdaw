#pragma once

// CI.1 (ticket 2026-12-21_17-45-35): the circuit built into the normal views. With ViewPrefs::circuitMode DeviceStrip or
// TrackRow the circuit key (view.togglePatch, Ctrl+W) and "Open in Circuit View" open only the clicked device's own
// circuit — an embedded ProjectPatchView scoped to its group — where the device is, everything around it as it was:
//
//   DeviceStrip  in its frame in the Device view, right of its panel (DeviceChainView::setCircuitOpen); the Device view
//                grows for it.
//   TrackRow     under its track's row in the arrangement (ArrangementView::setRowPanel), across the lanes; several
//                devices of one track share the row side by side; its bottom edge drags its height. A return's or the
//                master's device (pinned rows, no room under them) opens in its frame instead (SV.1: in place, in the
//                project's circuit, while the Device view is shelved).
//
// SV.1: the Device view is SHELVED (pq/views/shelved.h), so DeviceStrip is not offered and counts as Floating
// (ViewContext::circuitMode).
//
// The device is the one whose circuit has the keyboard, else the last one selected in the Device view (while there is one),
// else the track's instrument, else its first group. The key again on an open one closes it; several can be open. An open circuit closes
// with its device, and all of them when the mode changes.
//
// CPU: nothing runs while idle; the views follow the document and the context as any embedded one. UI thread only.

#include <functional>
#include <memory>
#include <vector>

#include "pq/document/model.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;
class ArrangementView;
class DeviceChainView;
namespace project_patch {
class ProjectPatchView;
}

// The circuits open under one track's row.
class RowCircuits : public ui::Widget {
public:
  static constexpr float kHeight = 320.0f, kMinH = 140.0f, kMaxH = 1000.0f;  // logical px
  static constexpr float kTitleH = 20.0f, kHandleH = 6.0f;
  RowCircuits(ViewContext& ctx, ArrangementView& arr, doc::TrackId track);

  doc::TrackId track() const noexcept { return track_; }
  project_patch::ProjectPatchView& add(doc::DeviceId device);
  std::unique_ptr<ui::Widget> take(doc::DeviceId device);  // its cell (null: not here)
  project_patch::ProjectPatchView* viewOf(doc::DeviceId device) const noexcept;
  std::vector<doc::DeviceId> devices() const;
  void refresh();  // names, the track's colour
  std::function<void(doc::DeviceId)> onClose;  // a cell's x

  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override { dragging_ = false; }
  ui::Cursor cursorAt(ui::Vec2 p) const override;

private:
  class Cell;
  bool onHandle(ui::Vec2 p) const noexcept;
  ViewContext& ctx_;
  ArrangementView& arr_;
  doc::TrackId track_;
  std::vector<Cell*> cells_;
  bool dragging_ = false;
  float pressY_ = 0.0f, h0_ = 0.0f;
};

class InlineCircuits {
public:
  InlineCircuits(Shell& shell, project_patch::ProjectPatchView& main);
  ~InlineCircuits();
  InlineCircuits(const InlineCircuits&) = delete;
  InlineCircuits& operator=(const InlineCircuits&) = delete;

  bool active() const noexcept;  // the mode is one of the two
  void toggle();
  // Opens `device` (its outermost group; invalid: the one toggle() would take on `track`) and focuses its circuit.
  bool open(doc::TrackId track, doc::DeviceId device);
  bool close(doc::DeviceId device);
  void closeAll();
  bool isOpen(doc::DeviceId device) const noexcept;
  project_patch::ProjectPatchView* viewOf(doc::DeviceId device) const noexcept;
  // The device the key acts on now (invalid: none).
  doc::DeviceId target() const;
  void dropRetired() { retired_.clear(); }  // the host's frame after a close

private:
  bool openIn(doc::DeviceId device);
  void onStore();
  RowCircuits* rowOf(doc::TrackId track) const noexcept;
  int32_t rowIndex(doc::TrackId track) const;  // its row in the arrangement (−1: none, or not the mode for it)
  ArrangementView* arrangement() const;
  DeviceChainView* chain() const;
  void retire(std::unique_ptr<ui::Widget> w);

  Shell& shell_;
  ViewContext& ctx_;
  project_patch::ProjectPatchView& main_;
  CircuitMode mode_;
  std::vector<RowCircuits*> rows_;
  std::vector<std::unique_ptr<ui::Widget>> retired_;  // closed from inside their own handlers: destroyed a frame later
  ViewContext::Subscription storeSub_, viewSub_;
};

// The shell's (null before installProjectPatch).
InlineCircuits* inlineCircuits(const Shell& shell);
void installInlineCircuits(Shell& shell, project_patch::ProjectPatchView& main);

}  // namespace pq::views
