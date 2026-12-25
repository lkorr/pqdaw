#pragma once

// The shell's own widgets (private to pq_views): control bar, transport buttons, position display, info view,
// detail view, status bar, slot hosts.

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/time.h"
#include "pq/document/model.h"

#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "../macro/macro_overlay.h"  // T8.1: MacroLamp
#include "pq/views/prefs/audio_prefs.h"  // PX.1: CpuLoadCursor
#include "pq/views/view_context.h"

namespace pq::views::shell {

// Ableton-style transport / switch button with a drawn icon. Acts on press (Live's transport reacts on mouse
// down). Not focusable: Space must keep reaching the global play/stop action after a click.
class TransportButton : public ui::Control {
public:
  // Metronome, Menu (▾): T6.6; Capture: T6.9; Keyboard: KB.1 (the computer MIDI keyboard)
  // Automation: AR.1 (Automation Arm)
  enum class Icon : uint8_t { Play, Stop, Record, Capture, Loop, Metronome, Menu, Keyboard, Automation, Lock };
  TransportButton(std::string name, Icon icon);
  std::function<void()> onPress;
  std::function<void()> onContext;  // T6.6: a right press (null: ignored)
  void setOn(bool on);
  bool on() const noexcept { return on_; }

  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onCaptureLost() override { setPressed(false); }

private:
  Icon icon_;
  bool on_ = false;
};

// Read-only "bar. beat. sixteenth" readout in a field (Live's arrangement position).
class PositionDisplay : public ui::Control {
public:
  explicit PositionDisplay(std::string name);
  void setText(std::string text);
  const std::string& text() const noexcept { return text_; }
  void paint(ui::PaintContext& ctx) override;

private:
  std::string text_;
};

// GZ.1: the control bar's grid (ViewContext::gridLabel): a press opens the grid menu. The focused
// editor keeps the focus (setKeepsFocus): its keys go on working after the choice.
class GridReadout final : public ui::Label {
public:
  explicit GridReadout(ViewContext& ctx);
  bool onPointer(const ui::PointerEvent& e) override;

private:
  ViewContext& ctx_;
};

// The control bar's CPU load readout ("CPU 13%", "CPU 0.4%" below 10 %: Live's transport-bar meter; T3.x-fix-look,
// PX.1). It reads AudioPrefsPort::cpuLoad (the audio engine's share of each buffer period) at 2 Hz while the transport
// plays or the engine is awake (a computer-keyboard / MIDI note or an audition while stopped), with one last reading
// when both end; an idle session (stopped, engine asleep) has no timer and draws nothing. view_change::kTransport and
// kSignal (the engine woke; also sent when the audio port is attached) re-arm it. Without an audio port, or with no
// stream running, it shows "CPU –". Its info text adds the whole app's CPU use at the last reading.
class CpuMeter : public ui::Control {
public:
  explicit CpuMeter(ViewContext& ctx);
  void paint(ui::PaintContext& ctx) override;
  void onTimer(uint32_t id) override;
  // T6.6: the info text ends with the plugin delay compensation total (read from the transport when hovered);
  // T6.x-fix-warp: and, when any, the Complex clips that played as Tones for want of a stretcher.
  ui::InfoText info() const override;
  // The transport started or stopped, or the engine woke (the control bar forwards view_change::kTransport and
  // kSignal): starts the 2 Hz poll if it should run and does not, or takes the last reading and stops it.
  void activityChanged();
  const std::string& text() const noexcept { return text_; }
  bool polling() const noexcept { return timer_ != 0; }

private:
  bool active() const;  // the transport plays or the engine is awake
  void poll();
  ViewContext& ctx_;
  std::string text_ = "CPU \xE2\x80\x93";
  uint32_t timer_ = 0;
  CpuLoadCursor cursor_;      // PX.1: this reader's interval (the Audio panel keeps its own)
  double processLoad_ = -1.0; // PX.1: the whole app's CPU % at the last reading (< 0: none yet)
  // T5.4: the disk indicator. When streamed reads came late since the last poll, the meter reads "DISK" (in the
  // theme's arm (red) colour) for 2 s.
  uint64_t underruns_ = 0;
  double diskUntil_ = 0.0;
  bool disk_ = false;
  mutable std::string infoBody_;  // T6.6
};

// "1. 1. 1": bar, beat, sixteenth (1-based, Live's position display) at tick t.
std::string formatPosition(const TimeSigMap& sigs, Ticks t);
// "4. 0. 0": a duration in bars, beats and sixteenths of the signature at `at`.
std::string formatDuration(const TimeSigMap& sigs, Ticks at, Ticks length);
// Inverses for type-in ("3.2.1", "3.2", "3"; spaces allowed). nullopt when unparsable.
std::optional<Ticks> parsePosition(const TimeSigMap& sigs, std::string_view text);
std::optional<Ticks> parseDuration(const TimeSigMap& sigs, Ticks at, std::string_view text);

// The control bar (main/control-bar). Values come from the document (tempo, time signature and loop: the first
// tempo point / signature, edited through gestures = one undo step each) and the transport (play state; the
// position display reads the playhead only while playing, on a timer due at the next sixteenth).
class ControlBar : public ui::Widget {
public:
  explicit ControlBar(ViewContext& ctx);
  ~ControlBar() override;
  void paint(ui::PaintContext& ctx) override;
  void onTimer(uint32_t id) override;
  // BR22.L: one row, its spring between the left and the right group. Too narrow for that (below 1280 px): the gaps
  // shrink, then the room of the keyboard's readout while it says nothing goes, then the controls shrink to the widths
  // their texts need (kMin…), then the grid's label goes, then the readout. Everything else fits down to kMinShellWidth.
  void arrange(ui::LayoutPass& pass) override;

  // Re-reads everything from the document and the transport (also called by the subscriptions).
  void refreshDocument();
  void refreshTransport();
  const std::string& positionText() const noexcept { return position_->text(); }
  const std::string& cpuText() const noexcept { return cpu_->text(); }
  // T6.6: the position display's text for a playhead (a count-in shows "-bars. beat. 1" before the start).
  std::string positionText(const PlayheadSnapshot& ph) const;
  void openMetronomeMenu();  // T6.6: count-in, level, cue output (the ▾ beside the metronome; a right click on it)
  // KB.1: the computer MIDI keyboard's menu (the ▾ beside its button; a right click on it): 1Row / Continuous, equave,
  // velocity.
  void openKeyboardMenu();

private:
  void schedulePositionTimer(Ticks tick, double jumpsIn);
  void refreshTuningChip();
  void refreshKeyboard();  // KB.1: the button's light, readout and tooltip
  template <class MakeCommand>
  void bindGesture(ui::ValueControl& c, const char* label, MakeCommand make);

  ViewContext& ctx_;
  ViewContext::Subscription docSub_, viewSub_;
  std::vector<std::pair<const ui::Widget*, float>> minWidths_;  // BR22.L: the controls that shrink, and to what (logical)
  ui::Widget* lamps_ = nullptr;  // T8.1: the macro lamp and the MIDI switch, at the right end of their flexible room
  ui::DragBox* tempo_ = nullptr;
  ui::DragBox* sigNum_ = nullptr;
  ui::DragBox* sigDen_ = nullptr;
  PositionDisplay* position_ = nullptr;
  TransportButton* play_ = nullptr;
  TransportButton* stop_ = nullptr;
  TransportButton* record_ = nullptr;
  TransportButton* capture_ = nullptr;  // T6.9: Capture MIDI
  TransportButton* automationArm_ = nullptr;  // AR.1: Automation Arm
  TransportButton* loop_ = nullptr;
  TransportButton* metronome_ = nullptr;      // T6.6
  TransportButton* metronomeMenu_ = nullptr;  // T6.6: ▾
  TransportButton* keyboard_ = nullptr;      // KB.1: the computer MIDI keyboard
  TransportButton* keyboardMenu_ = nullptr;  // KB.1: ▾
  ui::Label* keyboardReadout_ = nullptr;     // KB.1: equave and velocity while on
  MacroLamp* macroLamp_ = nullptr;           // T8.1: macro mode's switch ("MACRO · 12-EDO" while on)
  struct KeyboardShown {  // KB.1: what the button shows (refreshKeyboard skips an unchanged state)
    ComputerKeyboard::Layout layout;
    ComputerKeyboard::ScaleMode mode;
    bool on;
    int32_t equave, velocity;
    friend bool operator==(const KeyboardShown&, const KeyboardShown&) = default;
  };
  std::optional<KeyboardShown> keyboardShown_;
  ui::DragBox* loopStart_ = nullptr;
  ui::DragBox* loopLength_ = nullptr;
  GridReadout* grid_ = nullptr;
  CpuMeter* cpu_ = nullptr;
  TransportButton* lockEnvelopes_ = nullptr;  // LK.1 / LK.1b: Project::lockEnvelopes, a padlock left of the keyboard switch (BR17.E)
  ui::Toggle* midiMap_ = nullptr;       // MM.2: MIDI Map mode's switch ("MIDI", lit while on)
  ui::Widget* tuningChip_ = nullptr;  // TuningChip (mos_wheel.h) of the selected track, else the project default
  const void* timeline_ = nullptr;  // the timeline node the controls were last read from
  doc::LoopRegion loopShown_{};
  bool loopShownValid_ = false;
  uint32_t timer_ = 0;
};

// The menu bar (T3.19, M3 review H7): Live's row of menus at the top of the window — File, Edit, Create, View, Options,
// Help — built from ui::Menu. Every item runs an action of the context's registry (greyed while the action is disabled
// or not registered, e.g. a view that is not installed) and shows the chord the keymap binds to it. A click on a title
// opens its menu below it; while one is open, moving over another title switches to it and a click on the open title
// closes it (OverlayOptions::onOutsidePointer). Edit's Cut / Copy / Paste / Duplicate / Delete / Select All act on the
// clip view when the focus is in it, else on the arrangement (the focused editor, as Live). Closed menus do not exist;
// the bar repaints only its own rect, on hover and open changes.
class MenuBar : public ui::Widget {
public:
  static constexpr const char* kTitles[] = {"File", "Edit", "Create", "View", "Options", "Help"};
  static constexpr int32_t kMenus = 6;

  explicit MenuBar(ViewContext& ctx);
  ~MenuBar() override;
  void paint(ui::PaintContext& ctx) override;
  void arrange(ui::LayoutPass& pass) override;  // TB.6: the project tabs, after the last title
  bool onPointer(const ui::PointerEvent& e) override;
  void onHoverChanged(bool hovered) override;
  // T4.16a: the pointer hand over a title (the hovered title, kept by onPointer: O(1)).
  ui::Cursor cursorAt(ui::Vec2 pos) const override;

  // Opens menu i (0 = File … 5 = Help) below its title, closing any other; returns it (nullptr without an overlay).
  // SW.U1 keyboard parity: F10 (view.menuBar) opens File with its first item highlighted; in an open menu Left / Right
  // (Right on an item without a submenu) open the neighbouring menu the same way, wrapping around.
  ui::Menu* open(int32_t i);
  ui::Menu* openFromKeyboard(int32_t i);
  void close();
  int32_t openIndex() const noexcept { return open_; }
  ui::Menu* openMenu() const noexcept { return menu_; }
  // Device-px rect of title i (from the last layout).
  ui::IRect titleRect(int32_t i) const;
  void showTabs();  // TB.6: the strip, when the context has ProjectTabs (the constructor calls it)
  // The items menu i shows right now (state-dependent: checks, labels, the focused editor). Tests read them.
  std::vector<ui::MenuItem> items(int32_t i) const;

private:
  int32_t titleAt(ui::Vec2 p) const;
  bool outside(const ui::PointerEvent& e);
  void finishTyping();
  std::string shortcut(std::string_view action) const;
  ui::MenuItem act(std::string label, std::string action) const;

  ViewContext& ctx_;
  int32_t open_ = -1;
  int32_t hover_ = -1;
  ui::Menu* menu_ = nullptr;
  ui::Widget* tabs_ = nullptr;  // TB.6: the TabStrip (null: one project, no tabs)
  std::shared_ptr<MenuBar*> alive_;
};

// Info view (bottom-left, SPEC §9): title + wrapped body of whatever is under the pointer (infoFor(hovered)), re-read
// when the hovered widget's text changes in place (view_change::kInfo, T3.19: the piano roll's pitch readout).
class InfoView : public ui::Widget, private ui::TreeObserver {
public:
  explicit InfoView(ViewContext& ctx);
  ~InfoView() override;
  void attachTo(ui::UiTree& tree);
  void show(const ui::InfoText& t);
  const std::string& title() const noexcept { return title_; }
  const std::string& body() const noexcept { return body_; }
  void paint(ui::PaintContext& ctx) override;

private:
  void onHoverChanged(ui::Widget* hovered) override;
  void onInfoChanged(ui::Widget* hovered) override;
  ViewContext::Subscription sub_;
  std::string title_, body_;
  // Word-wrap cache: line starts in body_ for (font, width).
  std::vector<uint32_t> lines_;
  int32_t wrapWidth_ = -1;
  ui::FontId wrapFont_ = ui::kNoFont;
  ui::UiTree* observing_ = nullptr;
};

// A slot host (Stack). With no children it paints its placeholder background; once a view is installed it paints
// nothing (the view covers it).
class SlotHost : public ui::Widget {
public:
  enum class Fill : uint8_t { Lane, Panel, None };
  SlotHost(std::string name, Fill fill, std::string hint = {});
  void setHint(std::string hint);
  void paint(ui::PaintContext& ctx) override;

private:
  Fill fill_;
  std::string hint_;
};

// Detail view (bottom): a title strip and the clip / device hosts, one visible at a time.
class DetailView : public ui::Widget {
public:
  explicit DetailView(ViewContext& ctx);
  SlotHost& clip() const noexcept { return *clip_; }
  SlotHost& device() const noexcept { return *device_; }
  void refresh();
  void paint(ui::PaintContext& ctx) override;

private:
  ViewContext& ctx_;
  ViewContext::Subscription sub_;
  SlotHost* clip_ = nullptr;
  SlotHost* device_ = nullptr;
  ui::Label* title_ = nullptr;
};

// Status line (bottom): the context's status text, the project name (with "*" when unsaved) and Live's clip /
// device view selectors (SV.1: no Device one while that view is shelved). FD.13: its left end is also the INFO LINE (Ableton's): the name and one-line description of
// whatever is under the pointer (ui::infoFor(tree.hovered()): a widget's setInfo / info(), a canvas's hovered part),
// cleared when the pointer leaves it; a status message set since the pointer last moved onto something wins until then.
// Only while the detail view is hidden: shown, the info view beside it (bottom left too) says the same in full.
class StatusBar : public ui::Widget, private ui::TreeObserver {
public:
  explicit StatusBar(ViewContext& ctx);
  ~StatusBar() override;
  void attachTo(ui::UiTree& tree);
  void refresh();
  void paint(ui::PaintContext& ctx) override;

private:
  void onHoverChanged(ui::Widget* hovered) override;
  void onInfoChanged(ui::Widget* hovered) override;
  void showInfo(const ui::InfoText& t);
  ViewContext& ctx_;
  ViewContext::Subscription sub_;
  ui::UiTree* observing_ = nullptr;
  std::string info_;           // "Title — body" of the hovered part (empty: none)
  bool statusFresh_ = false;   // a status message arrived after the last hover change
  ui::Button* action_ = nullptr;  // FZ.3: ViewContext::statusAction (hidden without one)
  ui::Label* message_ = nullptr;
  ui::Label* project_ = nullptr;
  ui::Toggle* clipSel_ = nullptr;
  ui::Toggle* deviceSel_ = nullptr;
};

}  // namespace pq::views::shell
