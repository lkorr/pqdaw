#pragma once

// Base controls (T3.2, SPEC §9 / §11): label, button, toggle (activator / solo / arm style), Ableton numeric
// drag box, fader, knob (with a modulation-range ring hook), single-line text edit, dropdown, scrollbar and a
// PQ Meter-style peak/RMS meter. Menus, popovers and tooltips are in pq/ui/overlay.h.
//
// Conventions shared by every control:
//   - Sizes come from the caller's layout (Length, logical px). Controls draw in device px from their rect;
//     strokes that should look 1 px (borders, focus rings) are 1 device px at any UI scale (Q31), everything
//     else (radii, arc widths, insets) is logical px × the tree's UiScale.
//   - Colours and font roles come from PaintContext::res.theme / res.uiFonts (pq/ui/theme.h). A control painted
//     without a theme draws nothing. The meter alone uses PQ Meter's signal palette (signal_theme).
//   - States: normal / hover / pressed / focused / disabled (VisualState). Value controls and text fields show
//     their focus ring whenever they have focus (they then take keys, like Live's selected parameter);
//     buttons, toggles and dropdowns only after keyboard focus (UiTree::focusVisible()).
//   - Callbacks are std::function on the UI thread. A value control reports a user edit as a gesture:
//     onGestureBegin (lazily, at the first actual change), onChange per change, onGestureEnd once; a drag,
//     a type-in, a Delete reset or one arrow key are each one gesture = one undo step (T3.4 History).
//   - Info view / tooltip text: Control::setInfo / setTooltip (Widget::info(), Widget::tooltip()).
//   - Mouse cursor (T4.16a): what a press does. Buttons, toggles, dropdowns: Pointer; value controls: ResizeNS (a
//     vertical drag; a horizontal fader ResizeEW); text fields and a number box's type-in: Text; a scrollbar's thumb:
//     the resize cursor of its axis; a meter's clip lamps (when they reset): Pointer. Disabled controls: their parent's.
//
// UI thread only. Nothing here is RT-safe. Painting does not allocate once text runs are cached; value
// changes format their display text once per change, never per frame.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/ui/text.h"
#include "pq/ui/widget.h"

namespace pq::ui {

struct Theme;
struct ThemeFonts;

// --- state ----------------------------------------------------------------------------------------------
struct VisualState {
  bool hover = false;
  bool pressed = false;
  bool focus = false;     // focus ring visible
  bool disabled = false;
};
// Bits for Control::setStateOverride.
namespace vis {
inline constexpr uint8_t kNormal = 0;
inline constexpr uint8_t kHover = 1u << 0;
inline constexpr uint8_t kPressed = 1u << 1;
inline constexpr uint8_t kFocus = 1u << 2;
inline constexpr uint8_t kDisabled = 1u << 3;
inline constexpr uint8_t kLive = 0xFF;  // no override
}  // namespace vis

enum class FontRoleId : uint8_t { Small, Body, BodyStrong, Title, Numeric };
enum class TextAlign : uint8_t { Left, Center, Right };
enum class TextTone : uint8_t { Primary, Secondary };

FontId fontOf(const ThemeFonts& f, FontRoleId role) noexcept;

// --- control base ---------------------------------------------------------------------------------------
class Control : public Widget {
public:
  explicit Control(std::string name);

  Control& setTooltip(std::string text);
  // Info-view title and body (Live's help text for the hovered control).
  Control& setInfo(std::string title, std::string body);
  InfoText info() const override { return {infoTitle_, infoBody_}; }
  std::string_view tooltip() const override { return tooltip_; }

  // Paint as if in the given state (vis:: bits) regardless of input: for screenshot galleries and goldens.
  // vis::kLive (default) follows input.
  void setStateOverride(uint8_t bits);
  // The state paint() uses.
  VisualState visualState() const noexcept;

protected:
  void onHoverChanged(bool) override { markDirty(); }
  void onFocusChanged(bool) override { markDirty(); }
  // The pressed look (set by subclasses while a press or drag is in progress).
  void setPressed(bool p) noexcept;
  bool pressedNow() const noexcept { return pressed_; }
  // Value controls and text fields: the focus ring shows for pointer focus too.
  bool focusRingOnPointerFocus_ = false;

private:
  std::string tooltip_, infoTitle_, infoBody_;
  uint8_t override_ = vis::kLive;
  bool pressed_ = false;
};

// --- label ----------------------------------------------------------------------------------------------
class Label : public Control {
public:
  Label(std::string name, std::string text, FontRoleId font = FontRoleId::Small, TextTone tone = TextTone::Secondary,
        TextAlign align = TextAlign::Left);
  void setText(std::string text);
  const std::string& text() const noexcept { return text_; }
  void paint(PaintContext& ctx) override;

private:
  std::string text_;
  FontRoleId font_;
  TextTone tone_;
  TextAlign align_;
};

// --- button ---------------------------------------------------------------------------------------------
// Momentary push button: fires onClick on release inside (or Space / Enter when focused).
class Button : public Control {
public:
  Button(std::string name, std::string text);
  std::function<void()> onClick;
  void setText(std::string text);
  const std::string& text() const noexcept { return text_; }

  void paint(PaintContext& ctx) override;
  bool onPointer(const PointerEvent& e) override;
  bool onKey(const KeyEvent& e) override;
  void onCaptureLost() override;

private:
  std::string text_;
  bool inside_ = false;
};

// --- toggle ---------------------------------------------------------------------------------------------
// Latching square button in Live's track-header style. It flips on press (as Live's mute/solo/arm do).
// Which style: what is switched on or off by itself is an Accent, whatever stands beside it (the Visualizer's Follow, EQ Marks, Ahead); of
// two or three of which one is always chosen each is a Choice, in one frame, so that the accent is left to what somebody switched on. Three
// exceptions. In the Circuit window's title bar Classic | Islands is a Tool: the bar has the colour of a lit Choice. In the
// Visualizer's header: the tool in hand (Find | EQ Line | EQ Brush) is a Tool and has the accent, because it says
// what the next click does; Stereo Image | Spectrogram are Choices though both can be on, because they say what is seen, and one always is.
enum class ToggleStyle : uint8_t {
  Accent,     // generic on/off (orange when on)
  Activator,  // track activator: shows the track number, yellow when on (= not muted)
  Solo,       // "S", blue when on
  Arm,        // record arm: a dot (or text), red when on
  // Side by side in one frame, which their parent paints (paintChoices):
  Choice,  // one of several: a lighter field when on
  Tool,    // what is in hand: orange when on
};
class Toggle : public Control {
public:
  Toggle(std::string name, std::string text, ToggleStyle style = ToggleStyle::Accent, bool on = false);
  std::function<void(bool on)> onToggle;  // user changes only
  bool on() const noexcept { return on_; }
  void setOn(bool on);  // programmatic: no callback
  void setStyle(ToggleStyle s);  // (one of several that at times is the only one)
  void setText(std::string text) {
    if (text == text_) return;
    text_ = std::move(text);
    markDirty();
  }
  // The word while it is off, for a toggle whose text names its state ("On" / "Off") and not the thing it switches: both
  // words in the bold face, the off one in the secondary ink. Empty (the default): one text for both states.
  void setOffText(std::string text) {
    if (text == offText_) return;
    offText_ = std::move(text);
    markDirty();
  }
  std::string_view shownText() const noexcept { return on_ || offText_.empty() ? text_ : offText_; }

  void paint(PaintContext& ctx) override;
  bool onPointer(const PointerEvent& e) override;
  bool onKey(const KeyEvent& e) override;
  void onCaptureLost() override;

private:
  void flip();
  std::string text_, offText_;
  ToggleStyle style_;
  bool on_;
};

// The frame of toggles of those two styles that are side by side, to be painted by their parent (under them): one box round those
// that are to be seen, a line between two that are off.
void paintChoices(PaintContext& ctx, std::span<const Toggle* const> toggles);
// A row whose children are such toggles.
class Choices : public Widget {
public:
  using Widget::Widget;
  void paint(PaintContext& ctx) override;
};

// --- text buffer ----------------------------------------------------------------------------------------
// TI.1: the caret's blink half-period (on for this long, off for this long), shared by every text field (TextEdit,
// the faces' type-ins: pq/views/face_type_in.h). Any key or click shows it again and restarts the period.
inline constexpr double kCaretBlinkSeconds = 0.53;

// Editing state of a single-line UTF-8 buffer: caret and selection at code point boundaries, word moves,
// clipboard, undo. Shared by TextEdit, DragBox's type-in and the faces' type-ins (views::FaceTypeIn). Pure logic (no
// drawing, no tree). Painting maps byte offsets to x with TextRun::caretX and clicks to bytes with TextRun::hitTest
// (cluster stops).
// TI.1 UNDO: every edit that changes the text is a step (the text, caret and selection before it); a run of typing
// (insert) or of erasing (Backspace / Delete) with no caret move, click or other edit between is ONE step; a paste, a
// cut, a word erase or an erase of a selection is a step of its own. Ctrl+Z undoes, Ctrl+Y / Ctrl+Shift+Z redoes (a new
// edit drops the redo). setText starts a new history.
class TextBuffer {
public:
  const std::string& text() const noexcept { return text_; }
  void setText(std::string text);  // caret to the end, no selection, no history
  uint32_t caret() const noexcept { return caret_; }
  uint32_t anchor() const noexcept { return anchor_; }
  bool hasSelection() const noexcept { return caret_ != anchor_; }
  uint32_t selBegin() const noexcept { return caret_ < anchor_ ? caret_ : anchor_; }
  uint32_t selEnd() const noexcept { return caret_ < anchor_ ? anchor_ : caret_; }
  std::string_view selected() const noexcept { return std::string_view(text_).substr(selBegin(), selEnd() - selBegin()); }

  void setCaret(uint32_t byte, bool extend);  // snapped to a code point boundary
  void selectAll();
  void selectWordAt(uint32_t byte);
  // TI.1: a press at `byte` with click count `clicks`: 1 places the caret (`extend`: Shift, the selection grows to it),
  // 2 selects the word there, 3 or more selects all. A drag after it: setCaret(byte, true).
  void click(uint32_t byte, uint32_t clicks, bool extend);
  void insert(std::string_view utf8);  // typing: replaces the selection; stops at maxBytes (whole code points)
  void paste(std::string_view utf8);   // the same as one undo step of its own
  void moveLeft(bool word, bool extend);
  void moveRight(bool word, bool extend);
  void home(bool extend);
  void end(bool extend);
  void backspace(bool word);
  void del(bool word);
  void cut(Clipboard& clipboard);  // the selection to the clipboard and erased (one step); nothing without one
  // TI.1: undo / redo (see above); false when there is nothing to undo / redo.
  bool undo();
  bool redo();
  bool canUndo() const noexcept { return !undo_.empty(); }
  bool canRedo() const noexcept { return !redo_.empty(); }
  // Editing keys: arrows, Home/End, Backspace/Delete (Ctrl: by word), Ctrl+A/C/X/V, Ctrl+Z (undo), Ctrl+Y /
  // Ctrl+Shift+Z (redo). Returns whether the key was an editing key (Enter/Esc/Tab are not). `changed` reports a text
  // change.
  bool handleKey(const KeyEvent& e, Clipboard& clipboard, bool& changed);

  uint32_t maxBytes = 1024;
  static constexpr size_t kMaxUndo = 200;  // the oldest steps go first

private:
  enum class Run : uint8_t { None, Type, Erase };  // what a step coalesces with (None: nothing)
  struct Snap {
    std::string text;
    uint32_t caret = 0, anchor = 0;
  };
  uint32_t prevBoundary(uint32_t i) const noexcept;
  uint32_t nextBoundary(uint32_t i) const noexcept;
  uint32_t wordLeft(uint32_t i) const noexcept;
  uint32_t wordRight(uint32_t i) const noexcept;
  void eraseSelection();
  void insertRaw(std::string_view utf8);
  // An edit: `before` is the state ahead of it; the history records it when the text changed (a run of `kind`
  // continuing the last step adds nothing).
  void recordEdit(Snap&& before, Run kind);
  Snap snap() const { return {text_, caret_, anchor_}; }

  std::string text_;
  uint32_t caret_ = 0, anchor_ = 0;
  std::vector<Snap> undo_, redo_;
  Run run_ = Run::None;
};

// --- value controls -------------------------------------------------------------------------------------
struct ValueSpec {
  double min = 0.0, max = 1.0, def = 0.0;
  double step = 0.0;          // value quantum (0 = continuous); drags accumulate unquantised and snap
  double dragPixels = 200.0;  // logical px of vertical drag that sweeps min..max (coarse)
  double fineFactor = 0.1;    // Shift held: drag and key sensitivity × fineFactor
  double keyStep = 0.0;       // Up/Down / wheel step; 0 = max(step, (max − min) / 100)
  double coarseStep = 0.0;    // BR.Q: > 0: Shift+Up/Down step by this instead of the fine step (an octave, 6 dB)
  int decimals = 2;           // default formatter
  std::string unit;           // default formatter: appended after a space ("dB", "Hz", "%")
};

// The value controls' default display text (fixed `decimals`, then " unit") and type-in parser (a decimal number,
// optionally followed by the unit, case-insensitive; a leading '+' is allowed). Shared with ui::RadialMenu's controls.
std::string formatValue(double v, const ValueSpec& spec);
// A typed number and what follows it (`rest`, trimmed: a unit). '.' or ',' is the decimal point ("1,5"), a leading '+' is
// allowed. nullopt: it does not begin with a number. Readers of typed values begin with
// this one; ratios, pitches and bars have their own.
struct TypedNumber {
  double value = 0.0;
  std::string_view rest;
};
std::optional<TypedNumber> readNumber(std::string_view text) noexcept;
// Whether `typed` is `unit`, in any case.
bool sameUnit(std::string_view typed, std::string_view unit) noexcept;
std::optional<double> parseValue(std::string_view text, const ValueSpec& spec);

// Shared value model, gestures and keys of DragBox, Fader and Knob. Keys when focused: Up/Down (+Shift: fine, or
// spec.coarseStep when the control declares one) step, Delete / Backspace = default (Live's "Delete returns a parameter to its default").
// Mouse wheel over the control (T4.16a; Knob / Fader / DragBox call handleWheel, subclasses with their own onPointer
// may too): one key step per notch (Shift: fine; Ctrl / Alt pass the wheel on, e.g. to zoom). A run of notches is one
// gesture (one undo step): it ends kWheelGestureSeconds after the last notch, or at once when the pointer leaves, a
// drag or key starts, or the type-in opens; Esc cancels it. setWheelAdjusts(false) leaves the wheel to the parent
// (the arrangement headers' boxes: the wheel scrolls the tracks there).
class ValueControl : public Control {
public:
  ValueControl(std::string name, ValueSpec spec);

  double value() const noexcept { return value_; }
  // Programmatic: clamps and quantises, no callbacks.
  void setValue(double v);
  double normalized() const noexcept;  // (value − min) / (max − min)
  const ValueSpec& spec() const noexcept { return spec_; }
  void setSpec(ValueSpec spec);
  bool inGesture() const noexcept { return gesture_; }
  // ZW.2: the control stands for several values that differ (`value()` is the first one's). An exact edit then applies
  // even when it equals value(). exactEdit: during onChange, the value was typed or reset to the default rather than
  // moved from the last one (an owner of several values sets them all to it; a moved one shifts each).
  void setMixed(bool on) noexcept { mixed_ = on; }
  bool mixed() const noexcept { return mixed_; }
  bool exactEdit() const noexcept { return exact_; }

  std::function<void()> onGestureBegin;
  std::function<void(double value)> onChange;
  std::function<void()> onGestureEnd;
  // Esc during a drag or gesture (T3.x-fix-edit, M3 review M12b / Q92.6): the value returns to where the gesture
  // started and this runs instead of onGestureEnd (unset: onChange(start value), then onGestureEnd).
  std::function<void()> onGestureCancel;
  // Ends the current drag / gesture without keeping it (see onGestureCancel). False when none was running.
  bool cancelGesture();
  // Display text for a value (default: fixed `decimals` + unit). Called once per change.
  std::function<std::string(double value)> formatter;
  // Type-in parser (default: a decimal number, optionally followed by the unit; "-inf" when min is −inf).
  std::function<std::optional<double>(std::string_view text)> parser;

  // The wheel adjusts the value (default on; see above).
  void setWheelAdjusts(bool on) noexcept { wheelAdjusts_ = on; }
  bool wheelAdjusts() const noexcept { return wheelAdjusts_; }
  static constexpr double kWheelGestureSeconds = 0.4;
  // The user's "return to default" (Delete, a knob's or fader's double-click): one gesture.
  void resetToDefault();

  const std::string& valueText() const noexcept { return text_; }
  std::optional<double> parse(std::string_view text) const;

  bool onKey(const KeyEvent& e) override;
  bool holdsMoves() const noexcept override { return true; }  // every drag on it sets its value (or its type-in's caret)
  void onCaptureLost() override;
  void onInteractionCancelled() override { (void)cancelGesture(); }
  void finishWheelRun() override { finishWheel(); }  // SW-A-03
  void onHoverChanged(bool hovered) override;
  void onTimer(uint32_t id) override;

  // T4.17: a type-in over a focused Knob or Fader (Live: select a parameter, type a value). A digit, '.' or '-' typed
  // while focused opens a field over the control holding it, a Ctrl+click an empty one; Enter commits (one gesture), Esc cancels, focus loss
  // commits; an unparsable entry reverts. DragBox has its own (inside its box).
  bool typingIn() const noexcept { return typing_; }
  const TextBuffer& typeInBuffer() const noexcept { return typeIn_; }

protected:
  // The type-in's keys / text (false: not the type-in's) and its field, drawn over the control (paintOver).
  bool typeInKey(const KeyEvent& e);
  bool typeInPress(const PointerEvent& e);  // a left press: Ctrl opens it (a double one too), and while it is open it has them
  void beginTypeIn(std::string text);
  bool typeInText(const TextEvent& e);
  void typeInFocus(bool focused);
  // `area`: where the field goes (empty: centred across the control).
  void paintTypeIn(PaintContext& ctx, IRect area = {});
  void endTypeIn(bool commit);
  // Typed text as the value (one gesture); unreadable: the value stays, and the tree's notice says so.
  void setTyped(const std::string& text);
  // A Wheel event: steps the value (see above). False when the wheel is not the control's (pass it on).
  bool handleWheel(const PointerEvent& e);
  // Ends a wheel gesture now (no-op when none is running).
  void finishWheel();
  double clampQuantise(double v) const noexcept;
  // A user edit: starts the gesture if needed, sets, notifies.
  void userSet(double v);
  // A typed value or a reset: one gesture of its own, reported with exactEdit().
  void userSetExact(double v);
  void endGesture();
  // Relative drag: `unitsPerPx` is the coarse change per device px along `axis` (pointer up/right = more).
  void dragStart(Vec2 pos);
  void dragMove(Vec2 pos, Mods m, double unitsPerPx, bool vertical);
  void dragEnd();
  bool dragging() const noexcept { return dragging_; }
  double keyStep() const noexcept;
  void refreshText();

  ValueSpec spec_;
  double value_ = 0.0;
  double raw_ = 0.0;  // unquantised accumulator of the current drag
  bool mixed_ = false, exact_ = false;  // ZW.2
  Vec2 last_{0, 0};
  bool dragging_ = false;
  bool gesture_ = false;
  double gestureStart_ = 0.0;  // value_ when the current gesture began (cancelGesture restores it)
  std::string text_;
  double wheelRaw_ = 0.0;     // unquantised accumulator of the current wheel run (trackpads send fractions)
  uint32_t wheelTimer_ = 0;   // the wheel gesture's end (0: no wheel gesture)
  bool wheelAdjusts_ = true;
  bool typing_ = false;       // T4.17: the type-in is open (Knob, Fader)
  TextBuffer typeIn_;
};

// Live's numeric box: vertical drag (Shift fine), Ctrl+click (or Enter, or a digit / '.' / '-' typed while focused:
// the type-in starts with it) to type a value (Enter commits, Esc cancels, focus loss commits), double-click or Delete
// = default (SW.7: double-click resets on every value control), Up/Down step, wheel (see ValueControl).
class DragBox : public ValueControl {
public:
  DragBox(std::string name, ValueSpec spec, TextAlign align = TextAlign::Center);
  // Field (default): the sunken field colour, for boxes inside panels. OnWindow: Live's transport fields, panel-coloured
  // boxes on the window-coloured control bar (T3.x-fix-look, Q107.1 option B).
  enum class Style : uint8_t { Field, OnWindow };
  void setStyle(Style s) noexcept {
    style_ = s;
    markDirty();
  }
  bool editing() const noexcept { return editing_; }
  // A double-click types a value instead of setting the default (a value whose default means nothing: a tempo).
  void setDoubleClickTypes(bool on) noexcept { doubleClickTypes_ = on; }
  // Type-in mode (Enter, Ctrl+click, a digit; a double-click with setDoubleClickTypes). The current text is selected.
  void beginEdit();
  void commitEdit();
  void cancelEdit();
  const TextBuffer& editBuffer() const noexcept { return edit_; }

  void paint(PaintContext& ctx) override;
  bool onPointer(const PointerEvent& e) override;
  bool onKey(const KeyEvent& e) override;
  bool onText(const TextEvent& e) override;
  void onFocusChanged(bool focused) override;
  Cursor cursorAt(Vec2 pos) const override { return editing_ ? Cursor::Text : ValueControl::cursorAt(pos); }

private:
  void endEdit();
  TextBuffer edit_;  // the type-in buffer
  TextAlign align_;
  Style style_ = Style::Field;
  bool editing_ = false;
  bool doubleClickTypes_ = false;
};

// Fader: a track with a value fill and a thumb. Dragging the thumb is relative (the thumb follows the pointer;
// Shift: fine); pressing the track elsewhere jumps there first, then drags. Double-click: the default value.
// Ctrl+click: type a value.
class Fader : public ValueControl {
public:
  enum class Orientation : uint8_t { Vertical, Horizontal };
  Fader(std::string name, ValueSpec spec, Orientation o = Orientation::Vertical);
  Orientation orientation() const noexcept { return orient_; }
  // Device-px thumb rect from the last layout (tests).
  IRect thumbRect() const noexcept;

  void paint(PaintContext& ctx) override;
  void paintOver(PaintContext& ctx) override { paintTypeIn(ctx); }
  bool onPointer(const PointerEvent& e) override;
  bool onKey(const KeyEvent& e) override { return typeInKey(e) || ValueControl::onKey(e); }
  bool onText(const TextEvent& e) override { return typeInText(e); }
  void onFocusChanged(bool focused) override { typeInFocus(focused); }

private:
  int32_t trackLength() const noexcept;  // device px of travel
  Orientation orient_;
};

// Modulation-range ring (SPEC §11 "a modulated knob shows a live ring of its modulation range"): normalised
// 0..1 positions on the knob's travel. Drawn in the signal palette (it is a signal display). The modulation
// source (M4) updates it and marks the knob dirty.
struct ModulationRing {
  bool active = false;
  float lo = 0.0f, hi = 0.0f;  // range swept by the modulation
  float current = -1.0f;       // live modulated position (< 0: none)
  // T4.7: the part of [lo, hi] the modulation swept since the last poll (liveHi < liveLo: none), drawn brighter.
  float liveLo = 0.0f, liveHi = -1.0f;
  bool operator==(const ModulationRing&) const = default;
};

// Rotary knob, Live style: track arc, value arc (from the minimum, or from 0 for bipolar ranges), needle.
// Vertical drag over spec.dragPixels sweeps the range (Shift: fine). Double-click: the default value.
// Ctrl+click: type a value.
class Knob : public ValueControl {
public:
  Knob(std::string name, ValueSpec spec);
  void setModulation(const ModulationRing& m);
  const ModulationRing& modulation() const noexcept { return mod_; }
  // Travel: 7 o'clock to 5 o'clock, clockwise (screen angles, radians).
  static constexpr float kStartAngle = 2.35619449f;  // 0.75 π
  static constexpr float kSweep = 4.71238898f;       // 1.5 π

  void paint(PaintContext& ctx) override;
  void paintOver(PaintContext& ctx) override { paintTypeIn(ctx); }
  bool onPointer(const PointerEvent& e) override;
  bool onKey(const KeyEvent& e) override { return typeInKey(e) || ValueControl::onKey(e); }
  bool onText(const TextEvent& e) override { return typeInText(e); }
  void onFocusChanged(bool focused) override { typeInFocus(focused); }

private:
  ModulationRing mod_;
};

// --- text edit ------------------------------------------------------------------------------------------
// Single-line text field: click / drag to place the caret and select, double-click selects a word, Shift
// extends, a triple-click selects all (TextBuffer::click); keys as TextBuffer (undo / redo included); Enter commits
// (onCommit), Esc reverts to the last committed text (onCancel) — with nothing to revert and no onCancel it is not
// handled (SW.B2: it reaches the popover or view holding the field, which closes); focus loss commits. Takes printable keys while focused
// (they never reach keymaps). The caret blinks with a kCaretBlinkSeconds timer while focused (no per-frame work).
class TextEdit : public Control {
public:
  TextEdit(std::string name, std::string text = {});
  std::function<void(const std::string&)> onChange;  // every edit
  std::function<void(const std::string&)> onCommit;
  std::function<void()> onCancel;
  std::function<void()> onEnter;  // Enter only (after onCommit; focus loss commits without it)
  // AQ.21: the focus left (after the commit, if the text had changed): a field put over something for one edit goes.
  std::function<void()> onBlur;
  // false: Esc keeps the text and only calls onCancel (a live search field, whose every edit already applied).
  bool revertOnEscape = true;
  // BR22.H: a short value field (EDO): the click that enters it (and the first one after Enter) selects the text, so
  // typing replaces it, as in a number box; the next click places the caret.
  bool selectAllOnClick = false;

  const std::string& text() const noexcept { return buf_.text(); }
  void setText(std::string text);  // programmatic: also the new committed text, no callbacks
  void setPlaceholder(std::string p) { placeholder_ = std::move(p); }
  TextBuffer& buffer() noexcept { return buf_; }
  const TextBuffer& buffer() const noexcept { return buf_; }
  int32_t scrollX() const noexcept { return scrollX_; }

  void paint(PaintContext& ctx) override;
  bool onPointer(const PointerEvent& e) override;
  bool onKey(const KeyEvent& e) override;
  bool onText(const TextEvent& e) override;
  void onFocusChanged(bool focused) override;
  void onTimer(uint32_t id) override;

private:
  uint32_t byteAtX(int32_t deviceX);
  void edited(bool changed);
  void restartBlink();
  TextBuffer buf_;
  std::string committed_;
  std::string placeholder_;
  int32_t scrollX_ = 0;
  uint32_t blinkTimer_ = 0;
  bool caretOn_ = true;
  bool selecting_ = false;
  bool fresh_ = true;  // selectAllOnClick: nothing clicked or typed since the field was entered / committed
};

// --- dropdown -------------------------------------------------------------------------------------------
// Live's chooser: shows the current item; click (or Enter / Space) opens a menu in the OverlayLayer; Up/Down
// change the item directly when focused.
class Dropdown : public Control {
public:
  Dropdown(std::string name, std::vector<std::string> items, int32_t index = 0);
  ~Dropdown() override;
  std::function<void(int32_t index)> onChange;  // user changes only
  int32_t index() const noexcept { return index_; }
  void setIndex(int32_t i);  // programmatic
  // Programmatic (T3.18: device lists change on hot-plug): new items and index, no callback. An open menu closes.
  void setItems(std::vector<std::string> items, int32_t index);
  const std::vector<std::string>& items() const noexcept { return items_; }
  bool menuOpen() const noexcept { return menu_ != nullptr; }
  void openMenu();

  void paint(PaintContext& ctx) override;
  bool onPointer(const PointerEvent& e) override;
  bool onKey(const KeyEvent& e) override;

private:
  void choose(int32_t i);
  std::vector<std::string> items_;
  int32_t index_;
  Widget* menu_ = nullptr;  // open menu (owned by the overlay layer)
  std::shared_ptr<Dropdown*> alive_;  // menu callbacks reach the dropdown through this (null once destroyed)
};

// --- scrollbar ------------------------------------------------------------------------------------------
// Bound to a ScrollView: thumb size = viewport / content, drag the thumb, press the track to page. Repaints
// when the view scrolls (ScrollView::Dependent). Lay it out next to the view (e.g. a Row of the view and a
// Fixed(theme.size.scrollbar) scrollbar).
class Scrollbar : public Control, private ScrollView::Dependent {
public:
  enum class Axis : uint8_t { Vertical, Horizontal };
  Scrollbar(std::string name, ScrollView& view, Axis axis = Axis::Vertical);
  ~Scrollbar() override;
  ScrollView* view() const noexcept { return view_; }
  // Device-px thumb rect for the current scroll state (empty when everything fits).
  IRect thumbRect() const noexcept;

  void paint(PaintContext& ctx) override;
  bool onPointer(const PointerEvent& e) override;
  void onCaptureLost() override;
  Cursor cursorAt(Vec2 pos) const override;

private:
  void onScrollChanged() noexcept override { markDirty(); }
  void onScrollViewGone() noexcept override;
  int32_t viewLen() const noexcept;
  int32_t contentLen() const noexcept;
  int32_t scrollPos() const noexcept;
  void scrollToPos(int32_t p);
  ScrollView* view_;
  Axis axis_;
  bool dragging_ = false;
  float grab_ = 0.0f;  // pointer offset inside the thumb at press
};

// --- meter ----------------------------------------------------------------------------------------------
// Peak/RMS levels in dBFS for one frame, filled by whoever owns the analysis (M3: T3.10's MeterSource).
struct MeterLevels {
  uint8_t channels = 2;  // 1 or 2
  float rmsDb[2] = {-200.0f, -200.0f};
  float peakDb[2] = {-200.0f, -200.0f};
  float holdDb[2] = {-200.0f, -200.0f};
  bool clip[2] = {false, false};
  bool operator==(const MeterLevels&) const = default;
};

// PQ Meter's level meter look (src/modules/level_meter.cpp, portrait) at track-meter size: per channel a well,
// an RMS body (green L / salmon R, amber above −18 dBFS, red above −6), a bright peak cap, a hold tick and a
// clip lamp on top. Colours are signal_theme's (SPEC §11.1). setLevels() repaints only when a drawn pixel
// would change, so a meter fed at 60 Hz with a steady signal costs no frames.
class Meter : public Control {
public:
  explicit Meter(std::string name, float floorDb = -60.0f);
  void setLevels(const MeterLevels& l);
  const MeterLevels& levels() const noexcept { return levels_; }
  std::function<void()> onResetClip;  // click on the lamps

  void paint(PaintContext& ctx) override;
  bool onPointer(const PointerEvent& e) override;
  Cursor cursorAt(Vec2 pos) const override;

private:
  struct Px {
    int16_t rms[2], peak[2], hold[2];
    bool clip[2];
    uint8_t channels;
    bool operator==(const Px&) const = default;
  };
  Px pixels(const MeterLevels& l) const noexcept;
  int32_t lampHeight() const noexcept;
  MeterLevels levels_;
  Px drawn_{};
  float floorDb_;
};

}  // namespace pq::ui
