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
// one selects nothing and does not change what is shown; a name does. In a low window they take one line, and without
// (setMixing, or where there is no mixer) the names stand alone, in as many lines as they need.
// A strip goes a frame after its source: what takes it away can be what its own button did, or the hand still on its fader.
// UI thread.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "pq/views/mixer/mixer.h"
#include "pq/views/view_context.h"
#include "legend.h"

namespace pq::views::visualizer {

class SourceBar final : public ui::Widget {
public:
  explicit SourceBar(ViewContext& ctx);
  ~SourceBar() override;

  Legend& names() const noexcept { return *names_; }
  Legend& group() const noexcept { return *groupName_; }
  Legend& master() const noexcept { return *masterName_; }
  void setMixing(bool on);  // the user's switch
  bool hasMixer();          // the shell has one (it is looked for in the tree, once)
  bool mixing() { return wanted_ && hasMixer(); }  // the names have their strips
  // `group`: what they are all in (nothing: the top level).
  void set(std::vector<Legend::Item> items, const std::optional<Legend::Item>& group, doc::TrackId only);
  MixerStrip* strip(doc::TrackId t) const noexcept;  // also the group's and the master's; null: none
  void setWatched(bool on);                          // the window is on the screen: the meters are read
  std::function<void()> onWorked;                    // a value was turned with the pointer and let go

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
  int32_t stripWidth(int32_t room, float scale) const noexcept;
  int32_t roomFor(int32_t width, float scale) const noexcept;  // between those two
  ViewContext& ctx_;
  std::shared_ptr<MixerController> ctl_;
  bool wanted_ = true, watched_ = false, line_ = false, reveal_ = false;
  ui::ScrollView* scroll_ = nullptr;
  Row* row_ = nullptr;
  ui::Scrollbar* bar_ = nullptr;
  Legend *names_ = nullptr, *groupName_ = nullptr, *masterName_ = nullptr;
  std::vector<MixerStrip*> strips_;  // one for each name; null: it has no track
  MixerStrip *group_ = nullptr, *master_ = nullptr;
  std::vector<MixerStrip*> all_;     // of them, and those two
  std::vector<MixerStrip*> gone_;    // until the next frame
  doc::TrackId only_;
  ViewContext::Subscription docSub_, viewSub_;
};

}  // namespace pq::views::visualizer
