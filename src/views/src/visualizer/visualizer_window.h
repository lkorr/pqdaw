#pragma once

// VS.2: the Visualizer window (pq/views/visualizer.h).
//
//   ┌ Visualizer ───────────────────────────────────────── × ┐
//   │ ◂ Drums   ■ Kick  ■ Snare  ■ Hats ▸  …                 │   Legend: every shown source by name and colour
//   │ ┌ StereoPane: every source between left and right ────┐ │
//   │ ├ splitter ───────────────────────────────────────────┤ │
//   │ │ PrintPane: the spectrogram on the song's time       │ │   either view can be hidden, not both
//   └─────────────────────────────────────────────────────────┘
// Over both views: HighlightReadout (VS.3), who sounds in what is drawn around in one of them.
// Which sources: source_set.h; their colours: source_colours.h. It looks at the sources (VisualizerPort::look) while one
// of its views is on the screen (on_screen.h).
// UI thread.

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/views/view_context.h"
#include "pq/views/visualizer_port.h"
#include "highlight_readout.h"
#include "print_pane.h"
#include "source_colours.h"
#include "source_set.h"
#include "stereo_pane.h"

namespace pq::views::visualizer {

// The names: a click shows one alone (again: all), a double-click or its arrow opens a group, hovering lights one.
class Legend final : public ui::Control {
public:
  static constexpr float kRowH = 22.0f;  // logical px
  static constexpr int kMaxLines = 3;    // more names than fit are cut shorter
  struct Item {
    doc::TrackId track;
    std::string name;
    Oklch colour;
    bool group = false, sounds = true;
    friend bool operator==(const Item&, const Item&) = default;
  };
  Legend();
  // `back`: the group whose members these are (empty: none); `only`: the one shown alone (invalid: all are).
  void set(std::vector<Item> items, std::string back, doc::TrackId only);
  std::function<void(doc::TrackId)> onHover;               // invalid: none
  std::function<void(doc::TrackId, bool open)> onPick;     // open: its members
  std::function<void()> onBack;
  // The one the pointer is on in a picture: its name is lit, nothing else happens. Invalid: none.
  void setLit(doc::TrackId t);
  doc::TrackId lit() const noexcept { return lit_; }

  int32_t heightFor(int32_t width) const;  // device px
  const std::vector<Item>& items() const noexcept { return items_; }
  ui::IRect itemRect(size_t i) const noexcept;
  ui::IRect backRect() const noexcept;

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onHoverChanged(bool hovered) override;
  ui::Cursor cursorAt(ui::Vec2 p) const override;

private:
  struct Place {
    int32_t x = 0, y = 0, w = 0;  // from the legend's corner; h: a row
  };
  int32_t place(int32_t width, std::vector<Place>& out) const;  // the back chip, then the items; returns the lines
  void ensurePlaced() const;
  int hit(ui::Vec2 p) const;  // −2 nothing, −1 back, else the item
  void hover(int i);
  std::vector<Item> items_;
  std::string back_;
  doc::TrackId only_, lit_;
  int hover_ = -2;
  mutable std::vector<Place> places_;
  mutable int32_t placedW_ = -1;
};

class VisualizerWindow final : public ui::FloatingWindow {
public:
  static constexpr float kMinW = 380.0f, kMinH = 230.0f;
  enum class View : uint8_t { Stereo, Spectrogram };

  VisualizerWindow(ViewContext& ctx, VisualizerPort& port);
  ~VisualizerWindow() override;
  void setShown(View v, bool on);
  bool shown(View v) const noexcept;
  void closed();  // (the layer destroys it a frame later)

  Legend& legend() const noexcept { return *legend_; }
  StereoPane& stereo() const noexcept { return *stereo_; }
  PrintPane& print() const noexcept { return *print_; }
  ui::Splitter& splitter() const noexcept { return *split_; }
  HighlightReadout& readout() const noexcept { return *readout_; }
  // The settings of the stereo image (response_card.h), beside the window: right of it, else left, else over the right end
  // of the image, never over its middle; false: they are open already.
  bool openResponse();
  bool closeResponse();  // false: they are not open
  // What is drawn, as indices into VisualizerPort::sources(), and the colours in that order.
  const std::vector<uint32_t>& drawn() const noexcept { return drawn_; }
  void refresh();

  void paint(ui::PaintContext& ctx) override;
  void onFrame(double now) override;
  bool onKey(const ui::KeyEvent& e) override;
  ui::InfoText info() const override;

protected:
  void arrangeBody(ui::LayoutPass& pass, const ui::IRect& body) override;

private:
  std::vector<doc::TrackId> soloed() const;
  void applySources();
  void applyViews();
  void updateLooking();
  void remember();
  ViewContext& ctx_;
  VisualizerPort& port_;
  Legend* legend_ = nullptr;
  ui::Toggle* stereoToggle_ = nullptr;
  ui::Toggle* printToggle_ = nullptr;
  ui::Splitter* split_ = nullptr;
  StereoPane* stereo_ = nullptr;
  PrintPane* print_ = nullptr;
  HighlightReadout* readout_ = nullptr;
  bool open_ = true, looking_ = false;
  SourcePick pick_;
  SourceColours colours_;
  doc::TrackId hovered_;
  std::vector<doc::TrackId> solo_;
  std::vector<uint32_t> shown_, drawn_;
  std::vector<Oklch> shownColours_;
  ViewContext::Subscription docSub_;
};

VisualizerWindow* findVisualizer(const ui::Widget& from) noexcept;

}  // namespace pq::views::visualizer
