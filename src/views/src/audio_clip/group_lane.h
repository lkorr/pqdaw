#pragma once

// ZW.7 (report 2026-12-24_09-44-15): the sample window's clips side by side are a piece of their track, larger: the lane behind
// them is an editing surface of the arrangement (src/arrangement/edit_surface.h), as the circuit view's lanes are. The
// arrangement's own Editor runs on it: what a click selects, moving, trimming and copying clips, a time selection, the edit
// menu, the snapping, the undo steps. Here is only where the lane is, and what reaches the editor from it.
//
// CPU: nothing runs but on input and on a change of what is shown; the grid is painted in the painted columns only.
// UI thread only.

#include <functional>
#include <optional>
#include <string_view>

#include "../arrangement/edit_surface.h"
#include "../common/hit_lines.h"
#include "pq/core/time_warp.h"
#include "pq/document/model.h"
#include "pq/ui/actions.h"
#include "pq/views/view_context.h"

namespace pq::views::audio_clip {

class GroupLane final : public arrangement::EditSurface {
public:
  // Where the lane is now: the names' strip on top, the clips' bodies under it.
  struct Place {
    doc::TrackId track{};  // invalid: not shown
    ui::IRect rect{};      // device px, window coordinates
    int32_t titleH = 0;    // of it
    double t0 = 0.0;       // the song tick at rect.x
    double k = 1.0;        // device px per tick
  };
  // `reveal`: a key put the marker at that tick.
  GroupLane(ViewContext& ctx, ui::Widget& in, std::function<Place()> place, std::function<void(Ticks)> reveal)
      : ctx_(ctx), in_(in), place_(std::move(place)), reveal_(std::move(reveal)) {}

  // The arrangement, the lane registered with it (null: none in this window).
  ArrangementView* ready() const;

  // --- input ---
  bool pointer(const ui::PointerEvent& e);
  void hover(ui::Vec2 p);
  void clearHover();
  void modsChanged(ui::Mods m);
  ui::Cursor cursor(ui::Vec2 p) const;
  bool dragging() const;  // a gesture that began here runs
  bool abort();           // Esc, the pointer lost (false: none ran)
  // The arrangement's action a chord has there, when it is one that acts on a lane (empty: none), and running it here.
  std::string_view action(const ui::KeyEvent& e) const;
  bool invoke(std::string_view action, bool repeat);
  bool run(const std::function<void(ui::ActionIndex)>& how, std::string_view action);  // ... in the caller's way (false: not now)

  // --- what is shown ---
  bool selected(doc::ClipId id) const;
  // The clip end (-1, +1) or name (0) a press at the pointer would take (none while the pointer is in the arrangement).
  ArrangementView::ClipHover hovered() const;
  // A clip drag that runs here (`dt`, copy …: another value, another result; nullopt: none), and what the release would leave.
  struct Step {
    bool runs = false;
    Ticks dt = 0;
    int kind = 0;
    bool copy = false;
    bool operator==(const Step&) const noexcept = default;
  };
  Step step() const;
  struct Result {
    doc::Snapshot doc;
    std::vector<doc::ClipRef> clips;  // the ones dragged, as they are there
  };
  std::optional<Result> result() const;
  // The time a drag selects here (nullopt: it does not, or none yet).
  std::optional<TickRange> range() const;
  // Where the song plays the track's ticks (its groove), as the arrangement draws its clips.
  TimeWarp groove() const;
  // The arrangement's grid over `over`; `clip`: over the dark of a clip with these hits, the lines alone and light.
  void paintGrid(ui::PaintContext& ctx, const ui::IRect& over, const HitLines* clip) const;

  // --- EditSurface ---
  ui::Widget& widget() const override { return in_; }
  bool active() const override;
  std::span<const ArrangementRow> rows() const override;
  int32_t rowAt(float deviceY) const override;
  int32_t clampRow(float) const override { return rows().empty() ? -1 : 0; }
  ui::IRect rowLaneRect(int32_t row) const override;
  ui::IRect viewport() const override { return place_().rect; }
  arrangement::TimeAxis axis(int32_t row) const override;
  double gridPxPerTick() const override;
  int32_t clipTitleHeight(int32_t) const override { return place_().titleH; }
  bool magnifies() const override { return true; }
  void revealTick(Ticks t) override { reveal_(t); }
  void damageAll() override { in_.markDirty(); }

private:
  ViewContext& ctx_;
  ui::Widget& in_;
  std::function<Place()> place_;
  std::function<void(Ticks)> reveal_;
  mutable ArrangementView* arr_ = nullptr;  // while set()
  mutable doc::Snapshot doc_;               // row_ points into it
  mutable ArrangementRow row_;
  bool hovers_ = false;  // the arrangement's hover is one put there from here
};

}  // namespace pq::views::audio_clip
