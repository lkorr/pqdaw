#pragma once

// PR.2 (docs/plans/UX.md D4): tethers — faint dotted cables from a floating editor window to what it shows in the
// background (a clip window to its clip's box in the arrangement or in its project-patch lane; CW.1: the circuit window
// to the track lanes it shows).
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
// paths' bounds. Paint draws the dots of the paths inside the damage clip.
// UI thread only.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "pq/ui/draw_list.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;

struct TetherPath {
  ui::Vec2 a{0.0f, 0.0f};    // on the window's border
  ui::Vec2 b{0.0f, 0.0f};    // on the target (or the visible area's border when it is off screen)
  bool arrow = false;        // the target is off screen: an arrow at b
  ui::Vec2 dir{0.0f, 0.0f};  // the arrow's direction (unit; towards the target)
  bool operator==(const TetherPath& o) const noexcept {
    return a.x == o.a.x && a.y == o.a.y && b.x == o.b.x && b.y == o.b.y && arrow == o.arrow && dir.x == o.dir.x && dir.y == o.dir.y;
  }
};

// The tether from `window` to `target` drawn inside `visible` (device px; an empty `visible`: the target as is).
// A target partly under the window: the tether goes to its biggest part beside the window. nullopt: none (empty rects,
// the target wholly under the window, the two touching).
std::optional<TetherPath> tetherPath(const ui::Rect& window, const ui::Rect& target, const ui::Rect& visible);

class TetherLayer : public ui::Widget, private ui::TreeObserver {
public:
  // Logical px.
  static constexpr float kDotStep = 6.0f, kDotRadius = 1.25f, kArrow = 7.0f;
  static constexpr float kAlpha = 0.3f;  // the dots' opacity on the theme's notes-cable colour

  struct Spec {
    ui::Rect window{}, target{}, visible{};
  };
  using Source = std::function<void(std::vector<Spec>&)>;

  explicit TetherLayer(ViewContext& ctx);
  ~TetherLayer() override;
  void addSource(Source s);
  // Recomputes the paths; damages the bounds of those that changed.
  void update();
  std::span<const TetherPath> paths() const noexcept { return paths_; }
  uint64_t changes() const noexcept { return changes_; }  // updates that changed a path (tests)

  void paint(ui::PaintContext& ctx) override;

private:
  void onLayout() override { update(); }
  void observe();
  void damage(const TetherPath& p);
  ViewContext& ctx_;
  std::vector<Source> sources_;
  std::vector<Spec> specs_;
  std::vector<TetherPath> paths_, next_;
  ViewContext::Subscription docSub_, viewSub_;
  ui::UiTree* observing_ = nullptr;
  uint64_t changes_ = 0;
};

// The shell's tether layer (created in its cable layer on the first call).
TetherLayer& tetherLayer(Shell& shell);

}  // namespace pq::views
