#pragma once

// GL.5 (docs/plans/BR14.md "GL.5", D2 "grooves work like tunings"): the GROOVE CHIP — like the tuning chip ("Tuning A ·
// 12"): a colour dot and the name of the groove its track uses ("Master", "Groove A"; "Off" for none; "(off)" after a
// disabled groove's name). A click opens grooveMenuItems for the chip's TRACKS: the chip's own track, or — when that
// track is one of `selection()`'s (several selected tracks, a selected group) — all of them, assigned in ONE undo step
// (the fast path of ticket 08-46-09). Used by the arrangement's track headers (the mixer strip's side column), the
// circuit's groove block and the groove strip. UI thread only.

#include <functional>
#include <string>
#include <vector>

#include "pq/document/model.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views::groove {

// The chip's menu for `tracks` (the first is the one the chip shows):
//   Inherit (<what it resolves to>) · every named groove (its dot; the Master first) · Off
//   New Groove (empty, assigned to them) · Duplicate (an independent copy of the first track's groove, assigned)
//   <groove> On (the first track's groove switched on / off; checked while on) · Delete <groove> (not the Master)
// Each choice is one undo step for all of `tracks`; the reason of a refusal goes to the status line.
std::vector<ui::MenuItem> grooveMenuItems(ViewContext& ctx, std::vector<doc::TrackId> tracks);
// The chip's text for track `t` in `p` ("Master", "Groove A", "Off").
std::string grooveChipText(const doc::Project& p, doc::TrackId t);

class GrooveChip : public ui::Control {
public:
  GrooveChip(std::string name, ViewContext& ctx);
  void setTrack(doc::TrackId t);
  doc::TrackId track() const noexcept { return track_; }
  // The selected tracks (empty / unset: the chip's track alone; see the top).
  std::function<std::vector<doc::TrackId>()> selection;
  // The tracks a choice assigns (see the top).
  std::vector<doc::TrackId> targets() const;
  const std::string& text() const;
  void openMenu(ui::Vec2 at);

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::Cursor cursorAt(ui::Vec2 pos) const override { return track_.valid() ? ui::Cursor::Pointer : Control::cursorAt(pos); }

private:
  void refresh() const;
  ViewContext& ctx_;
  doc::TrackId track_;
  ViewContext::Subscription docSub_;
  mutable const doc::Project* seen_ = nullptr;  // the snapshot the text was made from
  mutable std::string text_;
  mutable ui::Rgba swatch_ = 0;
  mutable bool live_ = true;  // the groove plays (enabled, not Off)
};

}  // namespace pq::views::groove
