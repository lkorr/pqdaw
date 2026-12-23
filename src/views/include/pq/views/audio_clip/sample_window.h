#pragma once

// ZW.1 / ZW.2 (docs/plans/ZW.md): the sample window — the audio clip panel in a window that opens under the selected clip,
// joined to it like a magnifying glass.
//
// Preferences → Display → Windows → Sample Editor: Docked (the default: the panel in the detail view, the popup around
// the clip) or Zoom (ViewPrefs::sampleWindow). Zoom: selecting an audio clip opens a SampleWindow with the panel in it,
// stacked (AudioClipView::showClips: the waveform over one row of cards), and the detail view keeps the device chain; the
// popup is off. A time selection over part of one clip shows that part, the rest dimmed. Several audio clips selected: the
// cards alone, for all of them at once (as Live's clip view).
//
// Where: centred under where the clip was pressed (sampleWindowPlace: below what is highlighted, else above it, else
// beside it; never over it). It stays there while the selection lasts, unless the clip comes under it (a scroll, a
// zoom). Moved by its title or resized it stays where the user put it, until another clip is selected; its size is the
// setting ViewPrefs::sampleWindowW / H. Nowhere to go without covering the highlight: the panel shows docked for this
// selection. It is out of the way while the button is down and while a drag runs in the arrangement. × closes it; a
// press on the clip opens it again.
//
// The panel in the window is the SAME widget as the docked one (as the floating clip editor's: clip_window.h).
//
// SampleLens draws the join in the shell's cable layer (over the panels, under the windows): the frame of what is
// highlighted, a line from each of its corners to the window's, the faces between them tinted. Only faces turned away
// from the highlight are drawn, so nothing covers it. Opening, the frame grows from the clip to the window
// (kGrowSeconds), then the window shows.
//
// CPU: nothing runs while idle. The arrangement's editor calls show() after a layout, a scroll or a selection change; it
// compares a few rects and returns. Frames run only while the frame grows.
// UI thread only.

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/document/model.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/audio_clip/audio_clip_view.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;

// Where a window of `size` goes so that it covers nothing of `clear`, inside `area` (all device px): centred on `pressX`
// (NaN: on `clear`), `gap` below it; when it does not fit there, as high as fits but at least least.h; else above by the
// same rules; else beside it (the wider side, at least `least`). nullopt: nowhere.
std::optional<ui::IRect> sampleWindowPlace(const ui::IRect& area, const ui::IRect& clear, float pressX, ui::ISize size, ui::ISize least,
                                           int32_t gap);

class SampleLens : public ui::Widget {
public:
  static constexpr double kGrowSeconds = 0.12;
  SampleLens();
  // Joins `from` (the highlight as drawn) to `to` (the window), device px, in `colour`; an empty rect: nothing. Damages
  // only on a change.
  void join(const ui::IRect& from, const ui::IRect& to, ui::Rgba colour);
  void clear() { join({}, {}, {}); }
  // The frame grows from `from` to `to`; `done` runs when it is there (at once when not animated).
  void grow(std::function<void()> done);
  bool growing() const noexcept { return done_ != nullptr; }
  void setAnimated(bool on) noexcept { animated_ = on; }

  // The faces and corner lines drawn between two rects: bit 0 top, 1 right, 2 bottom, 3 left (a face shows when that side
  // of `to` lies outside `from`), and the corners (0 top-left, clockwise) with a line: those of a shown face whose line does not
  // cross `from`.
  struct Join {
    uint8_t faces = 0, corners = 0;
  };
  static Join joinOf(const ui::Rect& from, const ui::Rect& to) noexcept;
  const ui::IRect& from() const noexcept { return from_; }
  const ui::IRect& to() const noexcept { return to_; }

  void paint(ui::PaintContext& ctx) override;
  void onFrame(double now) override;

private:
  ui::Rect shownTo() const noexcept;  // `to`, or as far as the frame has grown
  void damage();
  ui::IRect from_{}, to_{};
  ui::Rgba colour_{};
  std::function<void()> done_;
  double growFrom_ = -1.0;
  float grown_ = 1.0f;
  bool animated_ = true;
};

class SampleWindow : public ui::FloatingWindow {
public:
  // Logical px: the first size, and the least of a window with a waveform.
  static constexpr float kWidth = 1020.0f, kHeight = 430.0f, kMinW = 560.0f;
  static constexpr float kSnugW = 900.0f;  // its first width may shrink to this, to stay over the lanes (clear of the track headers)
  static constexpr float kMinH = kTitleH + 110.0f + AudioClipView::kCardsH + kEdge;
  static constexpr float kCompactH = kTitleH + AudioClipView::kCardsH + kEdge;  // several clips: the cards alone

  SampleWindow(std::string name, std::unique_ptr<AudioClipView> view);
  AudioClipView& view() const noexcept { return *view_; }
  // What is said at the right of the title bar (the file, how many clips).
  void setNote(std::string note);
  const std::string& note() const noexcept { return note_; }
  void setColour(ui::Rgba c);  // the clip's: the window's edge, as the lens

  bool onKey(const ui::KeyEvent& e) override;
  ui::InfoText info() const override;
  void paint(ui::PaintContext& ctx) override;
  void paintOver(ui::PaintContext& ctx) override;

protected:
  void arrangeBody(ui::LayoutPass& pass, const ui::IRect& body) override;

private:
  AudioClipView* view_ = nullptr;
  std::string note_;
  ui::Rgba colour_{};
};

class SampleWindows final : public SampleZoom {
public:
  // `docked`: the shell's audio clip view (in the ClipDetail slot).
  SampleWindows(Shell& shell, AudioClipView& docked);
  ~SampleWindows() override;
  SampleWindows(const SampleWindows&) = delete;
  SampleWindows& operator=(const SampleWindows&) = delete;

  void show(const Target& t) override;
  void hide() override;
  void focus() override;

  SampleWindow* window() const noexcept { return win_; }  // open (shown or out of the way); null: none
  bool shown() const noexcept { return win_ != nullptr && win_->visible(); }
  SampleLens& lens() const noexcept { return lens_; }

private:
  void place(const Target& t, bool grow);
  void open();
  void close();
  void conceal();
  void reveal();
  void onClosed();
  void dock();
  void retitle();
  ui::Rgba colour() const;
  void geometryChanged(const ui::FloatingWindow& w);

  ui::UiTree& tree_;  // (not the Shell: the widgets outlive it)
  ui::OverlayLayer& overlay_;
  ViewContext& ctx_;
  AudioClipView& docked_;
  ui::Widget& slot_;  // the detail view's clip slot (the panel's home)
  SampleLens& lens_;
  SampleWindow* win_ = nullptr;
  std::vector<doc::ClipRef> clips_;
  std::optional<TickRange> highlight_;
  uint64_t serial_ = 0;
  bool closed_ = false;    // × : until the next press
  bool closing_ = false;   // close() rather than ×
  bool placed_ = false;    // for this selection
  bool moved_ = false;     // the user put it where it is
  bool wasHidden_ = false; // a drag ran since it was placed
  bool filled_ = false;    // the panel shows this selection
  bool focusNext_ = false;
  float placedW_ = 0.0f, placedH_ = 0.0f;  // logical px: its size as placed (a resize is remembered, a move is not)
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

// The shell's sample window (installAudioClipView creates it; null before).
SampleWindows* sampleWindows(const Shell& shell);

}  // namespace pq::views
