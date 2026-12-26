#pragma once

// IS.5: the bar along the top of the circuit in a layout that shows the whole song (ProjectPatchView, levels.cpp): "Zoom out",
// and the way from the whole song to where the view is (Master > Synths > Keys: a button each, in its track's colour, the last one
// filled). The arrow behind a step lists what is in it: so one gets to the track beside this one, or further in. It knows nothing
// of the canvas: a state goes in, presses come out. The owner answers a press with a new state (or with none).
//
// At its other end (IS.16): "Order", in which order the tracks lie (ViewPrefs::islandOrder), "Shuffle", and the LayoutSwitch. In a folder of songs
// the two are the folder's: how its songs lie.
//
// What does not fit: the first steps go behind a "…" (its menu has them), then the last name is cut; the whole path is in the info texts.
// Mouse only, as the window's other bars: a press leaves the keys where they are, Tab does not stop here; the canvas has the key for
// Zoom out (Esc, with nothing selected).
//
// CPU: a state equal to the one shown does nothing; there is no timer. UI thread only.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/ui/color.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views::project_patch {

// Which way the circuit is laid out (kCircuitLayoutChoices, ViewPrefs::circuitLayout): a button each, the current one lit. In the
// circuit window's title bar; in place, at the end of the PathBar.
class LayoutSwitch final : public ui::Widget {
public:
  static constexpr float kWidth = 60.0f * static_cast<float>(kCircuitLayoutChoices.size()), kHeight = 18.0f;  // logical px

  explicit LayoutSwitch(ViewContext& ctx, std::string name = "layout-switch");
  void paint(ui::PaintContext& ctx) override;

protected:
  void arrange(ui::LayoutPass& pass) override;

private:
  void light();
  ViewContext& ctx_;
  std::vector<ui::Toggle*> choices_;
  ViewContext::Subscription sub_;
};

class PathBar final : public ui::Widget {
public:
  static constexpr float kHeight = 28.0f;  // logical px

  struct Step {
    std::string name;
    std::string kind;     // what it is, for its info text: "Group track", "Instrument" (may be empty)
    ui::Rgba colour = 0;  // alpha 0: none of its own (the master)
    bool holds = false;   // something is in it: it has an arrow
    bool operator==(const Step&) const = default;
  };
  struct State {
    std::vector<Step> path;  // from the whole song to where the view is
    bool canZoomOut = false;
    std::optional<std::string> songsBy;  // the view is in a folder of songs: how they are arranged ("": where the user has them)
    bool operator==(const State&) const = default;
  };

  explicit PathBar(ViewContext& ctx, std::string name = "path-bar");

  void set(State s);
  const State& state() const noexcept { return state_; }
  void showSwitch(bool on);  // the LayoutSwitch at its end (never while Classic is shelved: pq/views/shelved.h)

  std::function<void()> onZoomOut;
  std::function<void(size_t step)> onGo;  // a step of the path, the last one too (the view shows all of it again)
  std::function<std::vector<ui::MenuItem>(size_t step)> inside;  // the menu of what is in a step
  std::function<void()> onShuffle;  // of what the view is in
  std::function<std::vector<ui::MenuItem>()> songOrders;  // the menu of Order in a folder of songs

  // The steps behind the "…" (the first ones; 0: all are to be seen).
  size_t hidden() const noexcept { return hidden_; }

  ui::InfoText info() const override;
  void paint(ui::PaintContext& ctx) override;

protected:
  void arrange(ui::LayoutPass& pass) override;

private:
  class PathButton;
  int32_t textWidth(const std::string& s) const;
  std::string pathTo(size_t end) const;
  void openHidden();
  void openOrder();
  void showOrder();
  void openInside(size_t step);
  void openMenu(PathButton& under, std::vector<ui::MenuItem> items);

  ViewContext& ctx_;
  State state_;
  PathButton* zoomOut_ = nullptr;
  PathButton* more_ = nullptr;
  LayoutSwitch* switch_ = nullptr;
  PathButton *order_ = nullptr, *shuffle_ = nullptr;
  std::vector<PathButton*> steps_, arrows_;  // as many as the longest path so far; kept, so that a press may change the path
  size_t hidden_ = 0;
  std::string orderShown_;
  bool orderOfSongs_ = false;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);  // what an open menu asks
  ViewContext::Subscription sub_;
};

}  // namespace pq::views::project_patch
