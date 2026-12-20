#pragma once

// PR.2 (docs/plans/UX.md D4): tethers — loose cables from a floating editor window to what it shows in the background
// (a clip window to its clip's box in the arrangement or in its project-patch lane; CW.1: the circuit window to the
// track lanes it shows).
//
// One TetherLayer in the shell's cable layer (ShellSlot::Cables: over the panels, under the overlay, so the windows
// cover the tethers' ends at their edges; it never takes the pointer). Sources (addSource) list what to tether: the
// window's rect, the target's rect as drawn, and the visible area the target is drawn in. Each tether runs from the
// window's border point nearest the target to the target's nearest point; a target scrolled out of its visible area
// ends at that area's border in its direction with a small arrow; a target wholly under the window gets none.
//
// CPU: nothing runs while idle. update() recomputes the paths (a few rect lookups per window) on a layout pass (a window
// moved or resized, a view scrolled vertically), a time-window change (horizontal scroll / zoom), a canvas move, a
// document change or a window opened / retargeted / closed; only when a path changed does it damage the old and new
// cables' bounds.
//
// TT.1 (user 12-20): each tether is a hanging cable, the circuit view's own: its shape and motion are a CableSim rope
// (pq/views/circuit/cables.h: the catenary rest shape at a fixed slack, kSlack, so its sag is proportional to the span;
// the swing when an end moves) in logical px, painted by the circuit's cable painter (pq/views/circuit/cable_paint.h: the theme's cable
// style, shadow, plugs), thinner and translucent so it reads as a tether, not a signal. A plug on each end (the
// window's mostly under the window); an off-screen target: the cable runs to the visible area's border and ends in an
// arrow there. A moved end swings the rope: frames run only while some tether is awake (each sleeps within
// kCableMaxAwakeSeconds of its last move), each damaging only the moving cables' bounds. Idle: no frames.
// UI thread only.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "pq/ui/draw_list.h"
#include "pq/ui/widget.h"
#include "pq/views/circuit/cables.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;

struct TetherPath {
  ui::Vec2 a{0.0f, 0.0f};    // on the window's border
  ui::Vec2 b{0.0f, 0.0f};    // on the target (or the visible area's border when it is off screen)
  bool arrow = false;        // the target is off screen: an arrow at b
  ui::Vec2 dir{0.0f, 0.0f};  // the arrow's direction (unit; towards the target)
  uint64_t key = 0;          // the tether's identity (TetherLayer::Spec::key): a kept rope keeps its motion
  bool operator==(const TetherPath& o) const noexcept {
    return key == o.key && a.x == o.a.x && a.y == o.a.y && b.x == o.b.x && b.y == o.b.y && arrow == o.arrow && dir.x == o.dir.x &&
           dir.y == o.dir.y;
  }
};

// The tether from `window` to `target` drawn inside `visible` (device px; an empty `visible`: the target as is).
// A target partly under the window: the tether goes to its biggest part beside the window. nullopt: none (empty rects,
// the target wholly under the window, the two touching).
std::optional<TetherPath> tetherPath(const ui::Rect& window, const ui::Rect& target, const ui::Rect& visible);

class TetherLayer : public ui::Widget, private ui::TreeObserver {
public:
  // Logical px.
  static constexpr float kTube = 3.0f, kArrow = 7.0f;  // the cable's width (a circuit cable's is 4.5 at zoom 1)
  static constexpr float kAlpha = 0.6f;                 // its opacity on the theme's notes-cable colour
  // Its rest length / chord at every span: the sag stays ≈ 11 % of the span (sag ≈ D·√(3(slack − 1)/8)); a circuit
  // cable instead tightens past kCableTightChord, which leaves a long tether nearly straight.
  static constexpr float kSlack = 1.035f;

  struct Spec {
    ui::Rect window{}, target{}, visible{};
    uint64_t key = 0;  // a stable identity (the window and what it tethers to); 0: its index in the list
  };
  using Source = std::function<void(std::vector<Spec>&)>;

  explicit TetherLayer(ViewContext& ctx);
  ~TetherLayer() override;
  void addSource(Source s);
  // Recomputes the paths; damages the bounds of those that changed.
  void update();
  std::span<const TetherPath> paths() const noexcept { return paths_; }
  uint64_t changes() const noexcept { return changes_; }  // updates that changed a path (tests)
  // TT.1: tether i's rope now (logical px), whether any tether is swinging.
  std::span<const graph::Point2> cablePoints(uint32_t i) const noexcept { return sim_.points(i); }
  bool moving() const noexcept { return sim_.awake(); }
  // Off (tests): a moved end lands on the rest shape at once (no swing, no frames).
  void setAnimated(bool on) { sim_.setAnimated(on); }

  void paint(ui::PaintContext& ctx) override;
  void onFrame(double now) override;

private:
  void onLayout() override { update(); }
  void observe();
  void damageBox(const circuit::CableSim::Box& b);
  ViewContext& ctx_;
  std::vector<Source> sources_;
  std::vector<Spec> specs_;
  std::vector<TetherPath> paths_, next_;
  circuit::CableSim sim_;  // cable i is paths_[i]'s rope
  std::vector<circuit::CableSim::Spec> simSpecs_;
  std::vector<circuit::CableSim::Box> oldBoxes_;
  std::vector<ui::Vec2> dev_, line_, nrm_;  // paint scratch
  std::vector<uint32_t> awake_;
  float scale_ = 0.0f;  // device px per logical px the ropes were placed at
  double simLast_ = -1.0;
  ViewContext::Subscription docSub_, viewSub_;
  ui::UiTree* observing_ = nullptr;
  uint64_t changes_ = 0;
};

// The shell's tether layer (created in its cable layer on the first call).
TetherLayer& tetherLayer(Shell& shell);

}  // namespace pq::views
