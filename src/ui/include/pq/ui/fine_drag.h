#pragma once
// Shift during a value drag: fine, a tenth of the way. Pressed or let go in the middle of one it counts from there: only
// what the pointer moves with Shift down is scaled. (Scaling the whole way from the press made the value jump by nine
// tenths of it.) The one place where a relative drag from a press learns this; a drag that adds up its moves one by one
// (ValueControl) has no such start and needs neither.

#include <algorithm>
#include <limits>

#include "pq/ui/input.h"

namespace pq::ui {

// The pointer's way since the start. The start is the press, and the last place before Shift changed: when turned() says
// so, the caller takes the value reached as the one it counts from.
class FineDrag {
public:
  void press(Vec2 at) noexcept { from_ = last_ = at, fine_ = false; }
  // First in every move, before the way is read (once more with the same event: nothing). true: a new start.
  [[nodiscard]] bool turned(Vec2 at, Mods m) noexcept {
    const bool fine = (m & mod::kShift) != 0, turn = fine != fine_;
    if (turn) from_ = last_, fine_ = fine;
    last_ = at;
    return turn;
  }
  bool fine() const noexcept { return fine_; }
  double rate() const noexcept { return fine_ ? 0.1 : 1.0; }
  Vec2 from() const noexcept { return from_; }
  double x() const noexcept { return static_cast<double>(last_.x) - static_cast<double>(from_.x); }  // the way, unscaled
  double y() const noexcept { return static_cast<double>(last_.y) - static_cast<double>(from_.y); }

private:
  Vec2 from_{}, last_{};
  bool fine_ = false;
};

// One value under such a drag: `perX`, `perY` of it a px, held within lo … hi.
class FineValue {
public:
  void press(Vec2 at, double value) noexcept { drag_.press(at), start_ = value_ = value; }
  double move(Vec2 at, Mods m, double perX, double perY, double lo = -std::numeric_limits<double>::infinity(),
              double hi = std::numeric_limits<double>::infinity()) noexcept {
    if (drag_.turned(at, m)) start_ = value_;
    return value_ = std::clamp(start_ + (drag_.x() * perX + drag_.y() * perY) * drag_.rate(), lo, hi);
  }

private:
  FineDrag drag_;
  double start_ = 0.0, value_ = 0.0;
};

}  // namespace pq::ui
