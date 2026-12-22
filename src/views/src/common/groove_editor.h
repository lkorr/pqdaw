#pragma once

// GR.7 (docs/plans/GR.md "GR.7"): the groove editor every view shares — the piano roll's Groove lane, the
// arrangement's groove strip (GR.8). Private to pq_views, like drag.h and pitch_path.h. Not a widget: an owner gives it
// the groove, a time axis and a rect, forwards its pointer events and commits the groove it proposes through an op
// (one undo step: the owner wraps a drag in a store gesture).
//
// What it draws, per CYCLE (one period of the groove, cycles anchored at `CycleRange::origin`, only whole cycles inside
// each range — the warp is identity in a cycle a range cuts, pq/core/time_warp.h):
//   x = played time (the axis), y = phase in the cycle, 0 at the bottom … 1 at the top;
//   faint horizontal division lines at each node's phase src_k / period (GR.11: where each division is written), a
//   faint identity diagonal (straight time), the warped polyline through the nodes (node k at x = cycle + dst_k,
//   y = src_k / period: the written position src_k plays at dst_k), the node dots, a drop line from each node up to
//   the rect's top (towards the note area), the cycle edges. With amount < 1 the line the clip really plays (nodes
//   blended toward straight, as pq::WarpPool::addCycle compiles them) is drawn too, fainter.
//
// Editing. A node drag moves the node's `dst` in time only (GM.1: as a hand offset from where the groove's generator
// puts it, doc::grooveSetNode), clamped between its neighbours (≥ 1 tick each side, the pinned ends 0 and period
// included); within kSnapPx of a simple fraction of the period (simpleFractions(): the simplest
// in reach) it snaps there, Shift drags free. Dragging a node in any cycle edits the pattern (every cycle). The drag reports the groove it
// proposes; nothing is stored here.
//
// Display helpers: warpFwdReal / warpInvReal evaluate a TimeWarp at fractional ticks (the views' x mapping): on each
// linear piece the exact real-valued line through the integer map's nodes (TimeWarp::segmentAtY), so a written grid
// line w is drawn at its played tick and a pointer there maps back to w. UI thread only.

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "drag.h"
#include "pq/core/time.h"
#include "pq/core/time_warp.h"
#include "pq/document/groove.h"
#include "pq/ui/color.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/input.h"
#include "pq/ui/widget.h"

namespace pq::ui {
struct Theme;
}

namespace pq::views::groove {

// ---- fractional warp lookups (display) ------------------------------------------------------------------------------
// fwd at a fractional tick: the linear piece holding floor(x), evaluated at x. Identity warps cost one branch.
double warpFwdReal(const TimeWarp& w, double x, WarpCursor& c) noexcept;
// inv at a fractional tick: the linear piece holding floor(y) (segmentAtY), solved for x.
double warpInvReal(const TimeWarp& w, double y, WarpCursor& c) noexcept;

// ---- the editor -----------------------------------------------------------------------------------------------------
// Played tick ↔ device x, affine (the roll's played axis, the arrangement's song axis).
struct Axis {
  double x0 = 0.0;         // device x of tick t0
  double t0 = 0.0;
  double pxPerTick = 0.0;  // device px
  float xOf(double t) const noexcept { return static_cast<float>(x0 + (t - t0) * pxPerTick); }
  double tickAt(float x) const noexcept { return pxPerTick > 0.0 ? t0 + (static_cast<double>(x) - x0) / pxPerTick : t0; }
};

// Whole cycles of the groove's period inside [begin, end), anchored at origin + k · period.
struct CycleRange {
  Ticks begin = 0, end = 0, origin = 0;
};

// Snap targets of a node drag: these fractions of the period (reduced; simplest first: the first within reach wins),
// and the reach in logical px.
inline constexpr float kSnapPx = 4.0f;
std::span<const double> simpleFractions() noexcept;

// The groove headers' swing number (the roll's Groove lane, the arrangement's groove strip): the arp's Groove percent
// (pq/document/groove.h: 100 % = the off-beat half a step late), ± kSwingPercentMax on the faders.
inline constexpr double kSwingPercentMax = 100.0;
inline double swingPercentOf(const doc::Groove& g) noexcept { return doc::grooveSwingPercent(static_cast<double>(g.swing)); }
inline doc::Groove withSwingPercent(const doc::Groove& g, double percent) {
  return doc::grooveSwing(g, doc::grooveSwingOfPercent(std::clamp(percent, -kSwingPercentMax, kSwingPercentMax)));
}

class GrooveEditor {
public:
  // The pattern shown (normalised here; GM.1: its nodes derived once per change, doc::grooveNodes). While a drag runs
  // the drag's proposal is shown instead.
  void setGroove(const doc::Groove& g);
  // GR.14: the same for a groove that is already normalised (a stored section's): no normalise, no allocation once the
  // editor has held a groove of that size (the arrangement's row overlay paints many sections with one editor).
  void setNormalized(const doc::Groove& g) {
    groove_ = g;
    doc::grooveNodes(groove_, nodes_);
  }
  // GL.1: a map that is not one groove (a section's composed layers, doc::grooveComposed): its period and nodes, shown
  // as they are (display only: amount 1, no drag). No allocation once the editor has held that many nodes.
  void setComposed(Ticks period, std::span<const WarpNode> nodes) {
    groove_ = doc::Groove{};
    groove_.period = period;
    nodes_.resize(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i) nodes_[i] = {nodes[i].src, nodes[i].dst};
  }
  const doc::Groove& groove() const noexcept { return drag_ ? proposal_ : groove_; }
  // The shown groove's derived nodes (index = the node numbers below), and node i's phase src / period (0 off range).
  std::span<const doc::GrooveNode> nodes() const noexcept { return drag_ ? proposalNodes_ : nodes_; }
  double nodePhase(int node) const noexcept;
  void setAxis(const Axis& a) noexcept { axis_ = a; }
  const Axis& axis() const noexcept { return axis_; }
  void setRanges(std::span<const CycleRange> r) { ranges_.assign(r.begin(), r.end()); }
  std::span<const CycleRange> ranges() const noexcept { return ranges_; }
  void setScale(float uiScale) noexcept { scale_ = uiScale; }

  // Device x / y of a node (index into nodes(); −1 = the cycle start, nodes().size() = its end) in the cycle at
  // `cycleStart`, inside `rect`.
  float nodeX(Ticks cycleStart, int node) const noexcept;
  float phaseY(double phase, const ui::IRect& rect) const noexcept;  // phase 0 … 1 → y (bottom → top)

  // The lane look (see the top) inside `rect`, culled to `vis`. `accent`: the line, nodes and drops.
  // GR.14: Look::Overlay is the arrangement's row overlay (over clips, like an automation envelope): per cycle only the
  // faint identity diagonal, short cycle ticks, the warped polyline and the node dots — no division lines, no drops.
  // GL.4: Look::Curve is the overlay without the node dots (a composed warp: its knots are not editable).
  enum class Look : uint8_t { Lane, Overlay, Curve };
  void paint(ui::DrawList& dl, const ui::Theme& th, ui::Rgba accent, const ui::IRect& rect, const ui::IRect& vis,
             Look look = Look::Lane) const;
  // Vertical inset of phase 0 / 1 from the rect's edges (logical px; the lane's 6, the row overlay's 3).
  void setPad(float logicalPx) noexcept { pad_ = logicalPx; }
  // The nodes' drop lines continued over another area (the note area above the lane), faint.
  void paintDropLines(ui::DrawList& dl, ui::Rgba accent, const ui::IRect& rect, const ui::IRect& vis) const;

  // The node nearest `p` within reach (kHitPx logical px), in the cycle it was found in.
  struct Hit {
    int node = -1;  // index into nodes(); −1: none
    Ticks cycleStart = 0;
    bool valid() const noexcept { return node >= 0; }
  };
  static constexpr float kHitPx = 6.0f;
  Hit hitTest(ui::Vec2 p, const ui::IRect& rect) const;

  // A drag: begin on a press (false: no node there, nothing starts), update per move (returns the proposal when it
  // differs from the last one reported), end (returns the final proposal) or cancel.
  bool beginDrag(const ui::PointerEvent& e, const ui::IRect& rect);
  std::optional<doc::Groove> updateDrag(ui::Vec2 p, ui::Mods mods);
  // The same drag for a view that shows the nodes elsewhere (BR22.L: the rhythm circle's markers): it finds the node and
  // where the pointer is itself, as `at` ticks into the cycle on a scale of `pxPerTick` (the snap's reach).
  bool beginDragAt(const ui::PointerEvent& e, Hit h, double at);
  std::optional<doc::Groove> updateDragAt(ui::Vec2 p, double at, double pxPerTick, ui::Mods mods);
  doc::Groove endDrag();
  void cancelDrag() noexcept;
  bool dragging() const noexcept { return drag_; }
  const Hit& dragged() const noexcept { return grab_; }
  // The dragged node's dst as a fraction of the period, and whether it sits on a snap target (status line).
  double draggedFraction() const noexcept;
  bool draggedSnapped() const noexcept { return snapped_; }

  // The hovered node (painted ringed); returns whether it changed.
  bool setHover(Hit h) noexcept;
  const Hit& hover() const noexcept { return hover_; }

private:
  // Calls f(cycleStart) for each whole cycle in the ranges whose x span meets [xa, xb].
  template <class F>
  void forCycles(float xa, float xb, F&& f) const;
  doc::GrooveNode nodeAt(int i) const noexcept;  // of nodes(); i = −1 / nodes().size(): the pinned ends

  doc::Groove groove_;
  doc::Groove proposal_;
  doc::Groove reported_;
  std::vector<doc::GrooveNode> nodes_;          // groove_'s
  std::vector<doc::GrooveNode> proposalNodes_;  // proposal_'s
  Axis axis_;
  std::vector<CycleRange> ranges_;
  float scale_ = 1.0f;
  float pad_ = 6.0f;
  mutable std::vector<Ticks> eff_;      // paint scratch (kept: no allocation per paint)
  mutable std::vector<ui::Vec2> pts_;
  drag::Tracker tracker_;
  bool drag_ = false;
  bool snapped_ = false;
  Hit grab_;
  Hit hover_;
  double grabOffset_ = 0.0;  // ticks: the node's dst minus the pointer's at the press
};

}  // namespace pq::views::groove
