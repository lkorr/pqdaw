#pragma once

// VS.34: what is shown, along the window's bottom: its sources by name and colour (Legend), each with its controls of the
// mixer under the name; at the left the group they are in, at the right the master, both always in sight, the rest scrolls
// (Shift+wheel, the wheel over the names, the bar under it).
//
//   │ Drums ││ Kick ▸ │ Snare  │ Hats   │ …              ││ Master │
//   │ ┃▌ -3 ││ ┃▌ -2  │ ┃▌ -6  │ ┃▌ -9  │                ││ ┃▌ -1  │
//
// The controls are MixerStrips (StripLayout::Bar) of the mixer's own MixerController: the same commands, undo steps,
// automation and MIDI marks, and its one batched read of the meters, for these while the window is on the screen. Working
// one selects nothing and does not change what is shown; a name does. The edge over it (BarEdge) makes the strips higher,
// with longer faders and meters. In a low window they take one line, and without
// (setMixing, or where there is no mixer) the names stand alone, in as many lines as they need.
// What the effects add (kAddedTrack) is a name without a strip: under it is an S alone, where the others have theirs (VS.52).
// It is the last one; where not all have room and the rest scrolls, the first, so that its S is in sight in a small window
// too. At one line it is no wider than its name and the S.
// A strip goes a frame after its source: what takes it away can be what its own button did, or the hand still on its fader.
// UI thread.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "pq/views/mixer/mixer.h"
#include "pq/views/view_context.h"
#include "legend.h"

namespace pq::views::mixer {
class LiveToggle;
}

namespace pq::views::visualizer {

class SourceBar final : public ui::Widget {
public:
  explicit SourceBar(ViewContext& ctx);
  ~SourceBar() override;

  Legend& names() const noexcept { return *names_; }
  Legend& group() const noexcept { return *groupName_; }
  Legend& master() const noexcept { return *masterName_; }
  void setMixing(bool on);  // the user's switch
  bool hasMixer();          // the shell has one (ViewContext::mixer)
  bool mixing() { return wanted_ && hasMixer(); }  // the names have their strips
  // `group`: what they are all in (nothing: the top level).
  void set(std::vector<Legend::Item> items, const std::optional<Legend::Item>& group, doc::TrackId only);
  MixerStrip* strip(doc::TrackId t) const noexcept;  // also the group's and the master's; null: none
  // VS.52: Added is heard alone; `shows`: and seen (for its info). onAdded: its S was pressed.
  void setAdded(bool heard, bool shows);
  std::function<void(bool)> onAdded;
  mixer::LiveToggle& addedSolo() const noexcept { return *added_; }  // visible: Added is there, and the mixer
  void setWatched(bool on);                          // the window is on the screen: the meters are read
  std::function<void()> onWorked;                    // a value was turned with the pointer and let go

  // How high a strip is, logical px: as asked for, in its range (the least of it: as it comes); as the last layout had room for it; and the
  // most it had room for.
  void setHigh(float h);
  float high() const noexcept { return high_; }
  float seen() const noexcept { return std::min(high_, most_); }
  float most() const noexcept { return most_; }
  bool sizes() { return mixing() && !line_; }  // it can be made higher or lower
  // The height it takes, device px, where `room` is left for it and the pictures, which are to have `pictures` of that.
  int32_t heightFor(int32_t width, int32_t room, int32_t pictures, float scale);
  ui::ScrollView& scroller() const noexcept { return *scroll_; }

  void arrange(ui::LayoutPass& pass) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onFrame(double now) override;

private:
  class Row;
  void sync();     // the strips there are to be
  void bindAll();
  void onDocument(const doc::StoreEvent& e);
  const doc::Track* find(doc::TrackId t) const;
  int32_t sideWidth(float scale) const noexcept;   // the group's strip, the master's
  struct Cells {
    int32_t strip, added, all;  // device px: a strip; Added; all of them, side by side
  };
  Cells cells(int32_t room, float scale) const noexcept;
  int32_t roomFor(int32_t width, float scale) const noexcept;  // between those two
  ViewContext& ctx_;
  std::shared_ptr<MixerController> ctl_;
  bool wanted_ = true, watched_ = false, line_ = false, reveal_ = false;
  float high_, most_;
  int32_t channel_ = 0;  // device px, of the last heightFor()
  ui::ScrollView* scroll_ = nullptr;
  Row* row_ = nullptr;
  ui::Scrollbar* bar_ = nullptr;
  Legend *names_ = nullptr, *groupName_ = nullptr, *masterName_ = nullptr;
  std::vector<MixerStrip*> strips_;  // one for each name; null: it has no track
  MixerStrip *group_ = nullptr, *master_ = nullptr;
  std::vector<MixerStrip*> all_;     // of them, and those two
  std::vector<MixerStrip*> gone_;    // until the next frame
  mixer::LiveToggle* added_ = nullptr;
  doc::TrackId only_;
  ViewContext::Subscription docSub_, viewSub_;
};

// The edge between the pictures and the mixer: dragged, the mixer is higher or lower; Esc: as it was; a double click: as it comes. It is
// lit under the pointer, as the browser's is. (A Splitter gives one of two panes a size; here the bar knows its own, which goes by the
// window's width and height as well.)
class BarEdge final : public ui::Control {
public:
  static constexpr float kH = 8.0f;  // logical px to take hold of, half of them on either side
  explicit BarEdge(SourceBar& bar);
  std::function<void()> onSizing;  // a new height is there
  std::function<void()> onSized;   // … and the hand is off it
  void paint(ui::PaintContext& ctx) override;
  ui::Cursor cursorAt(ui::Vec2) const override { return ui::Cursor::ResizeNS; }
  bool onPointer(const ui::PointerEvent& e) override;
  bool onKey(const ui::KeyEvent& e) override;  // (of the window, which has the keys: Esc in a drag)
  void onCaptureLost() override { cancel(); }

private:
  void size(float h);
  bool cancel();
  SourceBar& bar_;
  struct Drag {
    float y, high, was;  // was: as it was asked for before
  };
  std::optional<Drag> drag_;
};

}  // namespace pq::views::visualizer
