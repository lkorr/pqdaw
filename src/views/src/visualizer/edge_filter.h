#pragma once

// VS.35: a High-pass and a Low-pass, dragged in from the bottom and the top edge of the flat spectrogram, whatever tool is in hand
// (PrintPane::setEdges: it is asked before that tool). They are bands of the EQ that is painted on; what is made of them, and that there
// is one of each, is EqLines' (pull / pullTo / letGo / slope).
//
//   an edge (kZone)   the picture's, not the pane's. Pointed at: a bar along it and its name, with what is there already: also a filter whose
//                     cutoff lies outside the picture. Drag: the cutoff is under the pointer; back at the edge (kBack) the filter is
//                     gone, and let go there nothing was made. A click brings one in to EqLines::kPulledHz, or selects the one there is.
//   its line          (±EqLines::kGrab) drag: the cutoff (Shift: a tenth of the way), out at its edge it is gone; a click selects it.
//                     With EQ Line in hand the nearest line is taken, as before; it goes before the edge, too.
//   over either       the wheel: its slope; the right button, or Delete once it is selected: it goes. A left press elsewhere lets go of it.
//   Esc               while dragging: as if it had never been touched
// Where nothing can be drawn there is no handle, and the status line says why (setRefusal).
//
// Drawn: a filter's line and what it takes away, shaded to the edge, while it is pointed at, dragged or selected; with `middles` the line
// alone always (with EQ Line in hand EqLines draws them). UI thread.

#include <optional>
#include <string>

#include "eq_lines.h"
#include "plot_tool.h"
#include "pq/views/view_context.h"

namespace pq::views::visualizer {

class EdgeFilter final : public PlotTool {
public:
  static constexpr float kZone = 8.0f;  // logical px
  static constexpr float kBack = 4.0f;  // … from its edge: it is gone (less than kZone: what goes and comes does not flicker)

  // `lines` outlives this.
  EdgeFilter(ViewContext& ctx, EqLines& lines) : ctx_(ctx), lines_(lines) {
    lines_.onRedraw = [this] {
      if (damage) damage({});
    };
  }
  ~EdgeFilter() override { lines_.onRedraw = nullptr; }
  // Why nothing can be drawn ("": it can).
  void setRefusal(std::string why);

  bool pointer(const ui::PointerEvent& e, const PlotMap& map) override;
  void leave() override { point({}, {}, nullptr); }
  bool cancel() override;
  bool placing() const override { return press_.has_value(); }
  bool key(const ui::KeyEvent& e) override;
  void paint(ui::PaintContext& ctx, const PlotMap& map) override;
  ui::Cursor cursorAt(ui::Vec2 p, const PlotMap& map) const override;
  // The edge that is pointed at, or whose filter is not in the picture (yet).
  std::optional<EqLines::End> shownAt() const noexcept { return edge_; }

private:
  using End = EqLines::End;
  bool ready() const noexcept { return refusal_.empty() && lines_.target().track.valid(); }
  std::optional<End> edgeAt(ui::Vec2 p, const PlotMap& map) const noexcept;  // within kZone
  const doc::PaintBand* under(ui::Vec2 p, const PlotMap& map, std::optional<End>& edge) const noexcept;
  // The pointer is at `edge`, or on `band`'s line; neither: nowhere here. `map`: where, for what has to be drawn again.
  void point(std::optional<End> edge, doc::DeviceId band, const PlotMap* map, ui::Vec2 at = {});
  bool hover(ui::Vec2 p, const PlotMap& map);
  void drag(const ui::PointerEvent& e, const PlotMap& map);

  ViewContext& ctx_;
  EqLines& lines_;
  std::string refusal_;
  struct Press {
    End end = End::Low;
    ui::Vec2 at;           // the press
    float lastY = 0.0f;
    float y = 0.0f;        // where the line is
    bool resting = true;   // it has not left the press yet (EqLines::kSlip)
    bool out = false;      // it was over kZone once, or begun on the line
  };
  std::optional<Press> press_;
  std::optional<End> edge_, said_;
  float x_ = 0.0f;
};

}  // namespace pq::views::visualizer
