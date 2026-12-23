#pragma once

// VS.3: the card with which the user sets how the Visualizer's stereo image follows the sound and how bright it is
// (ViewPrefs::visualizerResponse). Opened by the pane's "Response" button and by a right click on it; it stands beside the
// window, where it covers nothing of the picture that shows what it does (VisualizerWindow::openResponse).
//
//   ┌ Response                 × ┐
//   │ [ Fast ] [Normal] [ Slow ] │   the three times at once
//   │ Attack              60 ms  │
//   │ Release            400 ms  │   the Stereo Image module's options: names, ranges, numbers (meta/stereo_response.h)
//   │ Width smoothing    400 ms  │
//   │ Fade floor         −82 dB  │
//   │ Full opacity       −18 dB  │
//   │ Contrast             60 %  │   (the Visualizer's alone: StereoPane::curve)
//   │ [       Hold position     ]│
//   └────────────────────────────┘
// Every change is told at once, a drag's too. It stays while the user works in the song and in the pictures (nothing outside
// it is dismissed or kept from the pointer: options()) and moves by its free ground. Closed by its mark, the button, Esc in
// it or in the window, and with the window. UI thread.

#include <array>
#include <functional>
#include <optional>

#include "pq/ui/overlay.h"
#include "pq/views/view_context.h"

namespace pq::views::visualizer {

class ResponseCard final : public ui::Popover {
public:
  static constexpr float kW = 188.0f, kH = 210.0f;  // logical px
  struct Preset {
    const char* name;
    float attackMs, releaseMs, widthMs;
  };
  static constexpr std::array<Preset, 3> kPresets{{{"Fast", 5.0f, 120.0f, 120.0f}, {"Normal", 60.0f, 400.0f, 400.0f}, {"Slow", 200.0f, 1500.0f, 1500.0f}}};

  explicit ResponseCard(const VisualizerResponse& r);
  std::function<void(const VisualizerResponse&)> onChange;  // by the user
  const VisualizerResponse& response() const noexcept { return now_; }
  // To open it with, its top left corner at `at` (device px).
  static ui::OverlayOptions options(const ui::IRect& at);

  bool onPointer(const ui::PointerEvent& e) override;

private:
  void tell(bool boxes);  // `boxes`: they are to show it too (not while one of them is what changes it)
  VisualizerResponse now_;
  std::array<ui::Toggle*, 3> preset_{};
  std::array<ui::DragBox*, 6> box_{};
  ui::Toggle* hold_ = nullptr;
  std::optional<ui::Vec2> grip_;  // while it is moved: the pointer from its corner
};

// In the ranges of the options.
VisualizerResponse clamped(const VisualizerResponse& r) noexcept;

}  // namespace pq::views::visualizer
