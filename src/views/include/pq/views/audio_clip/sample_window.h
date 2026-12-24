#pragma once

// ZW.1 / ZW.2 (docs/plans/ZW.md): the sample window — the audio clip panel in a window that opens under the selected clip,
// joined to it like a magnifying glass.
//
// Preferences → Display → Windows → Sample Editor: Docked (the default: the panel in the detail view, the popup around
// the clip) or Zoom (ViewPrefs::sampleWindow). Zoom: selecting an audio clip opens a SampleWindow with the panel in it,
// stacked (AudioClipView::showClips: the waveform over one row of cards), and the detail view keeps the device chain; the
// popup is off. A time selection over part of one clip shows that part, the rest dimmed. Several audio clips selected: the
// cards alone, for all of them at once (as Live's clip view), on however many tracks; every clip one track has in the
// highlighted stretch: those clips side by side as well (ZW.5, AudioClipView::showClips `group`).
//
// Where: ZW.4 (ticket 2026-12-23_18-13-10): dragged somewhere by its title, it always opens there
// (ViewPrefs::clipWindowPlaced, X / Y), whatever lies under it; a double-click on the title gives the place up. Until
// then: centred under where the clip was pressed (sampleWindowPlace: below what is highlighted, else above it, else
// beside it; never over it), and it stays there, for the next clip too, unless what is highlighted comes under it. Its
// size is the setting ViewPrefs::clipWindowW / H. The piano roll's window has the same place and size: one or the other is
// open, and the one that opens takes over where the other was, the lens gliding (ViewContext::takeEditorPlace).
// ZW.6 (user 2026-12-23): once open it stays up, whatever is pressed, dragged or selected. While a button is down or a drag
// runs in the arrangement it goes on with what it shows; then it changes over once, in place, the lens gliding from the one
// clip to the other. Without an audio clip selected it keeps the clips it had; they are gone: it says so and waits, empty.
// It opens (the frame grows) only when it was not there. Nowhere to open without covering the highlight: the panel shows
// docked for this selection (one that is open stays where it is). × or Ctrl+Alt+E (view.toggleClipWindow) closes it and keeps
// it closed (ViewPrefs::clipWindowOpen, the piano roll's window too); the key, View > Clip Editor Window or a double-click
// on a clip opens it again.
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
#include "pq/ui/theme.h"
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

// ZW.4: where an editor's window goes: this one's and the piano roll's (clip_window.h) are one place on the screen, with one
// size (ViewPrefs::clipWindow*). Where the user put it, whatever is under it; until then on from `current` (this window's
// rect or the other editor's) while that covers nothing of `clear`; else by sampleWindowPlace. nullopt: nowhere.
inline constexpr float kEditorWidth = 1020.0f, kEditorHeight = 430.0f;  // logical px: the first size
struct EditorPlacing {  // device px
  ui::IRect all{}, area{}, lanes{}, clear{};  // the layer, the panels, the lanes' viewport, the highlight
  float pressX = 0.0f;                        // as sampleWindowPlace
  ui::ISize size{}, least{};                  // size: a compact window's
  bool compact = false;                       // the cards alone: its size is its own
  float scale = 1.0f;
  std::optional<ui::IRect> current;
};
std::optional<ui::IRect> placeEditor(const ViewPrefs& prefs, const EditorPlacing& q);
// The user dragged or sized it (from `was`): what the next opening uses.
void keepEditorGeometry(ViewContext& ctx, const ui::FloatingWindow::Geometry& was, const ui::FloatingWindow::Geometry& now, bool compact);

class SampleLens : public ui::Widget {
public:
  static constexpr double kGrowSeconds = 0.12;
  explicit SampleLens(std::string name = "sample-lens");
  // Joins `from` (the highlight as drawn) to `to` (the window), device px, in `colour`; an empty rect: nothing. Damages
  // only on a change.
  // `glide`: the join moves from the highlight it had to `from` in kGrowSeconds (another clip), rather than at once.
  void join(const ui::IRect& from, const ui::IRect& to, ui::Rgba colour, bool glide = false);
  void clear() { join({}, {}, {}); }
  // The frame grows from `from` to `to`; `done` runs when it is there (at once when not animated).
  void grow(std::function<void()> done);
  bool growing() const noexcept { return done_ != nullptr; }
  bool gliding() const noexcept { return gliding_; }
  void setAnimated(bool on) noexcept { animated_ = on; }

  // The faces and corner lines drawn between two rects: bit 0 top, 1 right, 2 bottom, 3 left (a face shows when that side
  // of `to` lies outside `from`), and the corners (0 top-left, clockwise) with a line: all four as soon as a face shows (user,
  // 2026-12-24: the frame reads as one only with every line, also those that cross the clip or a face).
  struct Join {
    uint8_t faces = 0, corners = 0;
  };
  static Join joinOf(const ui::Rect& from, const ui::Rect& to) noexcept;
  const ui::IRect& from() const noexcept { return from_; }
  const ui::IRect& to() const noexcept { return to_; }

  void paint(ui::PaintContext& ctx) override;
  void onFrame(double now) override;

private:
  ui::Rect shownTo() const noexcept;    // `to`, or as far as the frame has grown
  ui::Rect shownFrom() const noexcept;  // `from`, or as far as the join has glided
  void damage();
  ui::IRect from_{}, to_{};
  ui::Rgba colour_{};
  std::function<void()> done_;
  double growFrom_ = -1.0;
  float grown_ = 1.0f;
  ui::Rect glideFrom_{};  // what the glide started from
  double glideAt_ = -1.0;
  float glided_ = 1.0f;
  bool gliding_ = false;
  bool animated_ = true;
};

// The edge of a window joined by a lens, in the clip's colour as the lens's lines.
void paintLensEdge(ui::PaintContext& ctx, const ui::Theme& th, const ui::IRect& window, ui::Rgba colour);

class SampleWindow : public ui::FloatingWindow {
public:
  static constexpr float kMinW = 560.0f;  // logical px: the least of a window with a waveform
  static constexpr float kSnugW = 900.0f;  // its first width may shrink to this, to stay over the lanes (clear of the track headers)
  static constexpr float kMinH = kTitleH + 110.0f + AudioClipView::kCardsH + kEdge;
  static constexpr float kCompactH = kTitleH + AudioClipView::kCardsH + kEdge;  // several clips: the cards alone

  SampleWindow(std::string name, std::unique_ptr<AudioClipView> view);
  AudioClipView& view() const noexcept { return *view_; }
  // What is said at the right of the title bar (the file, how many clips).
  void setNote(std::string note);
  const std::string& note() const noexcept { return note_; }
  void setColour(ui::Rgba c);  // the clip's: the window's edge, as the lens
  void setEmpty(bool on);      // ZW.6: nothing to show: a line in the panel's place says what to do

  std::function<void()> onHome;  // ZW.4: a double-click on the title: back to opening under the clip

  bool onKey(const ui::KeyEvent& e) override;
  bool onPointer(const ui::PointerEvent& e) override;
  ui::InfoText info() const override;
  void paint(ui::PaintContext& ctx) override;
  void paintOver(ui::PaintContext& ctx) override;

protected:
  void arrangeBody(ui::LayoutPass& pass, const ui::IRect& body) override;

private:
  AudioClipView* view_ = nullptr;
  std::string note_;
  ui::Rgba colour_{};
  bool empty_ = false;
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
  void want() override { wanted_ = true; }

  SampleWindow* window() const noexcept { return win_; }  // open (shown or out of the way); null: none
  bool shown() const noexcept { return win_ != nullptr && win_->visible(); }
  bool up() const noexcept { return shown() || (win_ != nullptr && lens_.growing()); }  // on show, or opening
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
  bool closed_ = false;    // the piano roll's window took its place: until the next press on an audio clip
  bool wanted_ = false;    // ZW.6: want(): open it with whatever there is
  bool closing_ = false;   // close() rather than ×
  bool placed_ = false;    // for this selection
  bool moved_ = false;     // the user put it where it is, or sized it, for this selection
  bool rehome_ = false;    // ZW.4: the place was given up: under the clip again
  bool glide_ = false;     // the lens's next join glides (the window went on to another clip)
  bool wasHidden_ = false; // a drag ran since it was placed
  bool filled_ = false;    // the panel shows this selection
  bool focusNext_ = false;
  std::optional<TickRange> group_;  // ZW.5: the clips are one track's in this stretch
  ui::FloatingWindow::Geometry placedAt_{};  // as placed or left by the user (a move and a resize are told apart by it)
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

// ZW.6: the keyboard goes to the arrangement (from an editor's window that closed with it).
void focusArrangement(ui::UiTree& tree);

// The shell's sample window (installAudioClipView creates it; null before).
SampleWindows* sampleWindows(const Shell& shell);

}  // namespace pq::views
