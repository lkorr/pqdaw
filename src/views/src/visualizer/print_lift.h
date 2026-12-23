#pragma once

// VS.12: what a chain adds is 20 dB and more below the song. Among the tracks that is where it belongs; alone on the screen it
// is too dark to read. So a print that is shown alone is turned up, all of it by one gain:
//   how much   the loudest kLoud of its cells in view come to kAimDb, where a track's are (−34 … −40 dB). In whole dB, none under
//              kLeastDb. Never more than kMostDb: what the measurement leaves over of an EQ (some 35 dB down) is to stay darker than
//              a reverb, it is not to look like one
//   in view    and as much of the song before it: while playing the view pages, and a new page is empty
//   nothing    an EQ or a compressor leaves a few cells for a moment (ChainFit::settle()): turned up by kMostDb they light under
//              31 % of the sounding picture and hold no row. A reverb or a drive lights 49 % and more, an added tone little, but
//              it stays. So where no stretch (one of kStretches) is lit by kThere, nor any row all through it, the picture says
//              "Nothing added" instead of being black. While playing it says another one only after kLooks looks that agree: what a
//              fast compressor leaves comes and goes with the page, and every change is a step of up to kMostDb
//   when       at once when it is shown. After that it follows only what is kStillDb away, kPerSecond: a picture that breathes with
//              the music would tell of the gain, not of the sound
// It is a gain of the picture (PrintPicture::setAll), so a step only lights the columns again, and heights go with it. The picture
// says it (text()), and the dB beside the pointer are without it.
//
// UI thread. A look reads at most 2 · kColumns columns of each (0.1 ms), four a second while playing: 0.04 % of a core.

#include <cstdint>
#include <optional>
#include <string>

#include "pq/dsp/print_store.h"
#include "row_gain.h"

namespace pq::views::visualizer {

class PrintLift {
public:
  static constexpr double kLoud = 0.01;
  static constexpr float kAimDb = -32.0f, kLeastDb = 3.0f, kMostDb = 24.0f, kStillDb = 3.0f;  // tilted, as brightness is
  static constexpr double kPerSecond = 6.0;                                                  // dB
  static constexpr double kEnoughBeats = 0.5;                                                // of sound, while playing: from less it is not told
  static constexpr int64_t kColumns = 192, kStretches = 24;
  static constexpr int kLooks = 8;  // two seconds
  static constexpr float kThere = 0.4f, kGone = 0.3f;  // (kGone: from when on what was there is not any more)
  enum class State : uint8_t { Unknown, Nothing, There };

  // The one shown alone (its number in the store) and all that it is a part of; null: nothing is turned up.
  void show(std::optional<uint32_t> source, uint32_t whole = 0) noexcept;
  bool on() const noexcept { return source_.has_value(); }
  // What is there of it over the ticks [t0, t1): of the finest columns, so that zooming changes nothing. True: db() or state() is
  // another one now.
  bool look(dsp::PrintStore& store, double t0, double t1, bool playing);
  // It is on its way: `dt` seconds on. True: db() is another one now.
  bool move(double dt) noexcept;
  bool moving() const noexcept { return aim_ != db_; }
  int db() const noexcept { return db_; }
  State state() const noexcept { return state_; }
  RowGainPtr gain() const;  // null: 0 dB
  std::string text() const;  // "Added, shown +22 dB", "Nothing added"; empty: 0 dB

private:
  std::optional<uint32_t> source_;
  uint32_t whole_ = 0;
  State state_ = State::Unknown;
  int others_ = 0;  // looks in a row that said the other state
  int db_ = 0, aim_ = 0;
  double way_ = 0.0;  // of the next step, dB
  mutable RowGainPtr gain_;  // of gainDb_
  mutable int gainDb_ = 0;
};

}  // namespace pq::views::visualizer
