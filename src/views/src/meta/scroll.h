#pragma once

// VS.0: where a scrolling analyser face (Spectrogram, Waterfall, Stereo Spectrogram) draws its stream: a
// dsp::ScrollServo stepped on the face's clock, the steps taken as whole refreshes of the display (dsp::FrameClock) where
// the host knows it (FaceHost → its widget's tree: UiTree::refreshPeriod). Positions are samples of the feed's stream;
// what lies ahead of pos() has been analysed but is not shown yet.

#include "pq/dsp/scroll_servo.h"
#include "pq/ui/widget.h"
#include "pq/views/meta/meta_face.h"

namespace pq::views {

class ScrollPosition {
public:
  void attach(FaceHost* host) noexcept { host_ = host; }
  void reset() noexcept { servo_.reset(); }  // another stream: the next step starts at its position
  bool valid() const noexcept { return servo_.valid(); }
  double pos() const noexcept { return servo_.pos(); }

  // `now`: the face's clock (s); `newest`: the newest position measured (samples); `rate`: samples a second. True: it moved,
  // or will without anything new to read (it is not at `newest` yet: waiting for its margin, or running out after a stop).
  bool step(double now, double newest, double rate) noexcept {
    const double period = refreshPeriod(), raw = last_ >= 0.0 ? std::max(0.0, now - last_) : 0.0;
    // Twice within a refresh (a poll, then the host's own frame): one step.
    if (servo_.valid() && last_ >= 0.0 && raw < 0.5 * period) return servo_.pos() != newest;
    last_ = now;
    const bool had = servo_.valid();
    const double before = servo_.pos();
    return servo_.step(newest, clock_.step(raw, period), rate) != before || !had || servo_.pos() != newest;
  }

private:
  double refreshPeriod() const noexcept {
    const ui::Widget* w = host_ != nullptr ? host_->hostWidget() : nullptr;
    return w != nullptr && w->tree() != nullptr ? w->tree()->refreshPeriod() : 0.0;
  }
  dsp::ScrollServo servo_;
  dsp::FrameClock clock_;
  FaceHost* host_ = nullptr;
  double last_ = -1.0;
};

}  // namespace pq::views
