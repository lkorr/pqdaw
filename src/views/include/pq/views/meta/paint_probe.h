#pragma once

// AQ.9: whether a display that reads a tap or an analysis feed (a thread at work) is still looked at, so that it can let
// go. The hosts say when a panel or a face leaves the screen (Face::setShown: let go at once) and, before every poll, what
// of it is on screen (Face::setShownPart). This finds what no host says — a folded section, a panel too small to draw its
// elements, a display scrolled out of a panel that is not: neither painted nor said to be on screen for half a second, it
// asks for ONE repaint; unanswered, it is hidden.

#include <cstdint>

namespace pq::views {

class PaintProbe {
public:
  enum class Seen : uint8_t { Shown, Ask, Hidden };  // go on; repaint me once (the poll answers true); let go
  // Painted at `now`, or the host said that it is on screen.
  void seen(double now) noexcept {
    seen_ = now;
    asked_ = 0.0;
  }
  Seen poll(double now) noexcept {
    if (now - seen_ <= kLately) return Seen::Shown;
    if (asked_ == 0.0) {
      asked_ = now;
      return Seen::Ask;
    }
    if (seen_ >= asked_ || now - asked_ <= kAnswer) return Seen::Shown;
    asked_ = 0.0;
    return Seen::Hidden;
  }
  bool lately(double now) const noexcept { return now - seen_ <= kLately; }

private:
  static constexpr double kLately = 0.5, kAnswer = 0.05;
  double seen_ = -1e9, asked_ = 0.0;
};

}  // namespace pq::views
