#pragma once

// AF.5: the icon at the right end of a track's title (track header, mixer strip): its render, made in the background
// (TrackRenders) or by freezing it by hand (ViewContext::freezeStatus). In the ink of the title's text; a frozen track's on
// the icy badge.
//   Waiting   three dots
//   Filling   a ring that fills clockwise with the render's real progress
//   Turning   the same ring, a quarter of it going round: a loop's render ends when two laps agree, nobody knows when
//   Ready     a faint, thin snowflake: rendered, plays live now
//   Playing   a bold snowflake: the render is what is heard
//   Failed    an exclamation mark (frozen by hand: the badge in the error colour); the tooltip has the reason
//
// CPU: nothing is drawn unless the picture changes (16 steps of the ring, or 10 turns a second), then this widget's
// rectangle alone. Its clock is started by paint and stops when nothing is under way or the icon is not on screen.
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "pq/ui/widget.h"
#include "pq/views/track_renders.h"

namespace pq::views {

class ViewContext;

class RenderMark final : public ui::Widget, private TrackRenders::Listener {
public:
  enum class Glyph : uint8_t { None, Waiting, Filling, Turning, Ready, Playing, Failed };
  static constexpr double kTurnSeconds = 0.1, kFillSeconds = 0.2, kWaitSeconds = 0.5;
  static constexpr uint32_t kTurnSteps = 12, kFillSteps = 16;

  explicit RenderMark(ViewContext& ctx);
  ~RenderMark() override;

  // The track, whether it is frozen by hand, and the colour of the title under the icon.
  void show(doc::TrackId track, bool frozen, ui::Rgba fill);
  // There is something to see: the track's name ends before it. `onTaken`: that changed.
  bool taken() const noexcept { return look_.glyph != Glyph::None; }
  std::function<void()> onTaken;
  static constexpr double kFaintContrast = 3.2;  // of Ready on the title
  static ui::Rgba faintInk(ui::Rgba ink, ui::Rgba under) noexcept;
  // Its place in a title bar, the same in every state; `right`: logical px kept free after it. Empty: no room.
  static ui::IRect placeIn(const ui::IRect& title, ui::UiScale s, float right) noexcept;

  Glyph glyph() const noexcept { return look_.glyph; }
  uint32_t step() const noexcept { return look_.step; }  // of kFillSteps

  void paint(ui::PaintContext& ctx) override;
  void onTimer(uint32_t id) override;
  std::string_view tooltip() const override { return tip_; }

private:
  struct Look {
    Glyph glyph = Glyph::None;
    uint8_t step = 0;
    bool frozen = false;
    friend bool operator==(const Look&, const Look&) = default;
  };
  void rendersChanged() override { read(); }
  void read();
  double period() const noexcept;  // 0: nothing is under way
  ViewContext& ctx_;
  std::shared_ptr<TrackRenders> renders_;
  doc::TrackId track_;
  bool frozen_ = false;
  ui::Rgba fill_ = 0;
  Look look_;
  std::string tip_;
  uint32_t turn_ = 0;
  uint32_t timer_ = 0;
};

// Over a title, under everything in it: why a heavy track is never flattened (TrackRender::State::Never), as a tooltip. It
// draws nothing, and the pointer goes on to the header or strip.
class RenderReason final : public ui::Widget, private TrackRenders::Listener {
public:
  explicit RenderReason(ViewContext& ctx);
  ~RenderReason() override;
  void show(doc::TrackId track, bool frozen);
  std::string_view tooltip() const override { return tip_; }

private:
  void rendersChanged() override { read(); }
  void read();
  std::shared_ptr<TrackRenders> renders_;
  doc::TrackId track_;
  bool frozen_ = false;
  std::string tip_;
};

}  // namespace pq::views
