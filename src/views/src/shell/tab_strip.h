#pragma once

// The open projects, right of the menu titles in the menu bar's row (TB.6; docs/plans/TB.md): one tab each, a dot on an
// unsaved one, a close cross, "+" for a new project. Too many for the row: the tabs shrink, then a part of them is shown
// (the shown project's always; the wheel moves it) and an arrow at the end lists all. A project or an Ableton set dropped
// on the strip opens in a tab of its own.
//
// Every open project has its own widget tree and so its own strip: all of them read ProjectTabs, which the app owns.

#include <memory>
#include <string>
#include <vector>

#include "pq/ui/drag.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/project_tabs.h"
#include "pq/views/view_context.h"

namespace pq::views::shell {

class TabStrip : public ui::Widget, private ProjectTabs::Listener {
public:
  explicit TabStrip(ViewContext& ctx);  // ctx.projectTabs() is set, and outlives the strip
  ~TabStrip() override;
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onHoverChanged(bool hovered) override;
  void onCaptureLost() override;
  ui::Cursor cursorAt(ui::Vec2 pos) const override;
  std::string_view tooltip() const override { return tip_; }
  ui::InfoText info() const override;
  ui::DropFeedback dragOver(const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods) override;
  ui::DropEffect drop(const ui::DragPayload& p, ui::Vec2 pos, ui::Mods mods) override;

  // Device px, from the last layout; empty when it is not in view.
  ui::IRect tabRect(size_t i) const;
  ui::IRect closeRect(size_t i) const;
  ui::IRect plusRect() const;
  ui::IRect moreRect() const;  // the arrow that lists all (empty: all fit)

private:
  enum class Part : uint8_t { None, Tab, Close, Plus, More };
  struct Hit {
    Part part = Part::None;
    uint32_t id = 0;  // the tab's
    bool operator==(const Hit&) const = default;
  };
  struct Places {  // where everything is, kept until the tabs, the rect or the scale change
    ui::IRect in{};
    float scale = 0.0f;
    std::vector<ui::IRect> tabs;
    ui::IRect plus{}, more{};
  };
  void projectTabsChanged() override;
  const Places& places() const;
  Hit hitAt(ui::Vec2 p) const;
  void setHover(Hit h);
  void openList();

  ViewContext& ctx_;
  ProjectTabs& port_;
  std::vector<ProjectTabs::Tab> tabs_;
  mutable Places places_;
  mutable size_t first_ = 0;  // the first one in view
  bool showShown_ = true;     // ... follows the shown project (until the wheel moves it)
  Hit hover_, pressed_;
  std::string tip_;
};

}  // namespace pq::views::shell
