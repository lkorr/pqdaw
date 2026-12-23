#pragma once

// VS.2: the Visualizer's spectrogram: every shown source's print on the song's time (PrintPicture), under the arrangement's
// own ruler (numbers, loop brace, locators, start marker, playhead), beside a frequency axis.
//
//   ┌──────┬ ruler ────────────────────────┐
//   │  10k ├───────────────────────────────┤   time: its own zoom and scroll, with the arrangement's gestures (Ctrl+wheel
//   │   1k │ the picture                   │   about the pointer, Shift+wheel, the ruler's drag, middle drag, = - Z X);
//   │  100 │                               │   frequency: wheel, Ctrl+Alt+wheel, the axis' drag (as the piano roll's rows)
//   └──────┴───────────────────────────────┘
// It pages after the playhead as the arrangement does (ViewContext::follow). A click moves the start marker, never what
// plays. Brighter: louder; colour: whose; faded: printed before its track's last edit; hatched: never printed.
//
// UI thread. Frames: none while nothing moves; while playing one per pixel the playhead moves, of the columns that changed.
// Not on the screen (on_screen.h) it follows nothing, and asks four times a second, while playing, whether it is back.

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "../arrangement/internal.h"
#include "pq/ui/controls.h"
#include "pq/views/view_context.h"
#include "pq/views/visualizer_port.h"
#include "freq_axis.h"
#include "on_screen.h"
#include "print_picture.h"

namespace pq::views::visualizer {

class PrintPane final : public ui::Widget {
public:
  static constexpr float kAxisW = kFreqAxisW, kMinH = 120.0f;  // logical px
  static constexpr double kMinRows = 24.0;                // the least of the frequency axis in view: 0.6 octaves
  static constexpr double kFullLook = 0.25;               // seconds between looks at everything in view while playing
  static constexpr double kAway = 0.25;                   // seconds between asking whether it is on the screen again

  PrintPane(ViewContext& ctx, VisualizerPort& port);
  ~PrintPane() override;

  std::function<void()> onAway;  // while playing: it left the screen, or is back

  void setSources(std::span<const PrintPicture::Source> sources);
  // Everything in view is looked at again at the next frame: something was printed while nothing plays
  // (VisualizerPort::changed).
  void printsChanged();

  // ---- time (the arrangement's axis, own values) ----
  double originTick() const noexcept { return origin_; }
  double pxPerTick() const noexcept { return pxPerTick_; }  // logical
  double devicePxPerTick() const noexcept;
  void setTimeView(double origin, double pxPerTick);  // clamped
  void zoomAt(float deviceX, double factor);
  void scrollByPx(double devicePx);
  void fitSong();  // Z
  bool zoomBack();  // X
  float xOfTick(double tick) const noexcept;
  double tickAtX(float deviceX) const noexcept;
  Ticks snapped(double tick, ui::Mods mods) const;
  // ---- frequency, in PrintStore rows ----
  double row0() const noexcept { return row0_; }
  double row1() const noexcept { return row1_; }
  void setRows(double row0, double row1);  // clamped
  void zoomRowsAt(float deviceY, double factor);
  void scrollRowsByPx(double devicePx);
  float yOfRow(double row) const noexcept;
  double rowAtY(float deviceY) const noexcept;

  // The picture's rect (device px).
  ui::IRect plotRect() const noexcept;
  ui::IRect axisRect() const noexcept;
  std::optional<Ticks> playhead() const noexcept { return playhead_; }
  const PrintPicture& picture() const noexcept { return picture_; }
  bool cancelDrag();

  void arrange(ui::LayoutPass& pass) override;
  bool onKey(const ui::KeyEvent& e) override;
  void onFrame(double now) override;
  void onTimer(uint32_t id) override;
  bool panBegin(ui::Vec2 pos) override;
  void panBy(ui::Vec2 delta) override;
  void panEnd() override { panOn_ = false; }

private:
  class Plot;
  class Axis;
  friend class Plot;
  friend class Axis;
  PrintPicture::Span span() const noexcept;
  void paintPlot(ui::PaintContext& ctx);
  // Composes what changed (PrintPicture::sync) and damages just that.
  void follow(PrintPicture::Look look, double from = 0.0, double to = 0.0);

  void damageTicks(double from, double to);
  void damageLine(Ticks t);
  void refreshTransport();
  void readPlayhead();
  void schedulePlayhead();
  bool gestureInView() const noexcept;
  void markTimeDirty();

  ViewContext& ctx_;
  VisualizerPort& port_;
  arrangement::Ruler* ruler_ = nullptr;
  Plot* plot_ = nullptr;
  Axis* axis_ = nullptr;
  PrintPicture picture_;
  double origin_ = 0.0, pxPerTick_ = arrangement_metrics::kDefaultPxPerTick;
  double openSpan_ = 0.0;  // the ticks to show once the first layout gives a width (0: done)
  double row0_ = 0.0, row1_ = kRows;
  struct Saved {
    double origin, pxPerTick;
  };
  std::vector<Saved> zoomStack_;
  // Playing (as ArrangementView's: BR.E).
  std::optional<Ticks> playhead_;
  std::optional<Ticks> marker_;  // the start marker as drawn
  bool followStart_ = false, followHeld_ = false, paging_ = false;
  uint32_t playTimer_ = 0;
  double wait_ = 0.0, sinceFull_ = 0.0;
  bool pending_ = false;  // a look at everything is due
  bool away_ = false;     // it was not on the screen when it last looked
  bool panOn_ = false;
  ui::Vec2 panWay_{};
  double panOrigin_ = 0.0, panRow0_ = 0.0, panSetOrigin_ = 0.0, panSetRow0_ = 0.0;
  ViewContext::Subscription viewSub_, docSub_;
};

}  // namespace pq::views::visualizer
