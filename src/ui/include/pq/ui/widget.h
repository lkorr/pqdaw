#pragma once

// Widget toolkit core (T3.1, SPEC §11): a retained widget tree with top-down integer-pixel layout, damage-
// driven repaint, SDL-independent input (pq/ui/input.h) with hit testing, hover, pointer capture and focus,
// and key routing into scoped keymaps (pq/ui/actions.h).
//
// Design:
//   - One Widget object per *interactive or structural* element (panels, headers, buttons, knobs). Dense
//     content (clips, notes, grid lines, automation points) is drawn by one virtualised widget that reports a
//     content extent and paints only the visible range (ScrollView + Widget::contentExtent); it never becomes
//     thousands of widgets.
//   - Layout is a single top-down pass: a parent assigns each child its rect from the child's Length specs;
//     there is no measure pass. Widgets with an intrinsic size (a label's text width) set a Fixed length when
//     their content changes. A child whose rect did not change and that has nothing dirty below it is not
//     visited, so relayout costs O(what changed).
//   - All rects are integer device pixels. Length values (sizes, min/max, padding, gaps, splitter positions)
//     are logical pixels, multiplied by UiTree::uiScale() (the window's display scale, e.g. 1.5 at 150 %;
//     pq/ui/ui_scale.h) and rounded when the layout runs. Text uses font roles resolved at the same scale
//     (round(role px × scale), hinted, never resampled), so scaled UIs are crisp.
//   - markDirty() reports the widget's rect (clipped by its clipping ancestors) to the tree's Damage; layout
//     reports old and new rects of every widget that moved. The frame loop draws only when something is
//     damaged or a widget asked for a frame (idle = no work at all).
//   - Widget ids are paths of names: "arrangement/track[3]/header/mute". Unnamed widgets (layout wrappers)
//     are transparent in paths. Sibling names must be unique (asserted in dev builds).
//   - Event dispatch (pointer, key, text) and hit testing do not allocate (tested with the allocation trap).
//
// UI thread only. Nothing here is RT-safe or meant for the audio thread.

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/ui/actions.h"
#include "pq/ui/damage.h"
#include "pq/ui/drag.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/input.h"
#include "pq/ui/readout_clock.h"
#include "pq/ui/ui_scale.h"

namespace pq::ui {

class TextSystem;
class TileAtlas;
class TexturePool;
struct SceneFonts;
struct Theme;
struct ThemeFonts;
class UiTree;
class Widget;

// --- geometry -------------------------------------------------------------------------------------------
struct IRect {
  int32_t x = 0, y = 0, w = 0, h = 0;
  int32_t right() const noexcept { return x + w; }
  int32_t bottom() const noexcept { return y + h; }
  bool empty() const noexcept { return w <= 0 || h <= 0; }
  bool contains(Vec2 p) const noexcept {
    return p.x >= static_cast<float>(x) && p.y >= static_cast<float>(y) && p.x < static_cast<float>(x + w) &&
           p.y < static_cast<float>(y + h);
  }
  Rect toRect() const noexcept {
    return {static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + w), static_cast<float>(y + h)};
  }
  bool operator==(const IRect&) const = default;
};
IRect intersect(const IRect& a, const IRect& b) noexcept;

struct ISize {
  int32_t w = 0, h = 0;
  bool operator==(const ISize&) const = default;
};

// --- layout specs ---------------------------------------------------------------------------------------
inline constexpr int32_t kUnbounded = INT32_MAX / 4;

enum class SizeKind : uint8_t {
  Fixed,  // `value` logical px
  Flex,   // main axis: share of the free space by weight `value`; cross axis / stack: fill the parent
};

// One axis of a widget's size request, clamped to [min, max] (logical px) in every case.
struct Length {
  SizeKind kind = SizeKind::Flex;
  float value = 1.0f;
  int32_t min = 0;
  int32_t max = kUnbounded;
  static constexpr Length fixed(float px) noexcept { return {SizeKind::Fixed, px, 0, kUnbounded}; }
  static constexpr Length flex(float weight = 1.0f, int32_t min = 0, int32_t max = kUnbounded) noexcept {
    return {SizeKind::Flex, weight, min, max};
  }
  bool operator==(const Length&) const = default;
};

enum class LayoutKind : uint8_t {
  Stack,   // every child fills the content rect (Flex) or sits in it at its fixed size (overlays), aligned
           // horizontally by the `main` and vertically by the `cross` alignment
  Row,     // children left to right: Fixed widths, Flex widths share the rest; cross axis = height
  Column,  // children top to bottom
  Custom,  // the widget's arrange() override places its children (Splitter, ScrollView, views)
};
enum class Align : uint8_t { Start, Center, End };

struct Insets {
  int16_t left = 0, top = 0, right = 0, bottom = 0;
  static constexpr Insets all(int16_t v) noexcept { return {v, v, v, v}; }
};

// --- painting -------------------------------------------------------------------------------------------
// What widgets draw with. The tree also hands these to widgets outside paint (UiTree::resources()), e.g. a
// menu measuring its items when it opens.
struct PaintResources {
  TextSystem* text = nullptr;         // null: no text (draw-list-only tests); widgets skip their glyphs
  const SceneFonts* fonts = nullptr;  // font roles resolved at the tree's UiScale (pq/ui/scene_textures.h setSceneScale)
  const Theme* theme = nullptr;       // chrome tokens (pq/ui/theme.h); null: themed controls draw nothing
  const ThemeFonts* uiFonts = nullptr;  // the theme's font roles resolved at the tree's UiScale
  TileAtlas* tiles = nullptr;  // the renderer's tile cache (pq/ui/tile_atlas.h); null without a GPU: draw directly
  TexturePool* images = nullptr;  // TX.spectrogram: widget-owned textures (pq/ui/texture_pool.h); null without a GPU
};

// Info-view text (SPEC §9: Live's help text for whatever is under the pointer). A widget provides it by
// overriding Widget::info(). It owns its strings (AQ.12: as views, six texts put together inside an info() pointed at
// strings that were gone when the info view read them); it is asked for when what is under the pointer changes, not per
// frame. The info view itself (T3.7) shows infoFor(tree.hovered()).
struct InfoText {
  std::string title;
  std::string body;
  InfoText() = default;
  InfoText(std::string_view t, std::string_view b) : title(t), body(b) {}
  bool empty() const noexcept { return title.empty() && body.empty(); }
};

// Clipboard text (UTF-8). The SDL implementation lives in pq/ui/window.h; UiTree falls back to an in-process
// one, so tests run without a desktop clipboard.
class Clipboard {
public:
  virtual ~Clipboard() = default;
  virtual std::string text() = 0;
  virtual void setText(std::string_view utf8) = 0;
};

// Tree-wide notifications for things that are not one widget's business: the overlay layer (tooltips) and
// the info view. Called on the UI thread from dispatch; observers must not add or remove observers from the
// callback.
// T6.4: a whole-tree key listener (the computer MIDI keyboard): KB.1: it sees key presses before the focused widget
// (a focused canvas must not eat a note key), except while a text-entry widget has the focus: then after the focus
// chain declined them (the field still types) and before any key scope; and every key release before anything else (a release the listener claims — a key it holds down — must never be swallowed by a text field
// focused meanwhile). Returns true when it took the key.
class KeyListener {
public:
  virtual ~KeyListener() = default;
  virtual bool onTreeKey(const KeyEvent& e) = 0;
};

class TreeObserver {
public:
  virtual ~TreeObserver() = default;
  virtual void onHoverChanged(Widget* /*hovered*/) {}
  // The hovered widget's info() text changed while the pointer stayed on it (Widget::infoChanged: a canvas whose
  // hovered item changed). The info view re-reads it; tooltips are not restarted.
  virtual void onInfoChanged(Widget* /*hovered*/) {}
  virtual void onPointerDown(Vec2 /*pos*/) {}
  // T4.7: a layout pass ran (rects may have moved: a scroll, a splitter, a fold); called before the frame is painted,
  // so an observer that draws over other widgets (the cable layer) can damage what it must repaint.
  virtual void onLayout() {}
};

// VS.32: what the user does to a tree, seen from outside: around each press, release, turn of the wheel and key it is given, but not
// around moves of the pointer. onInput: before anybody has it (`pointer`: null for a key; `repeat`: of one that is held down);
// onInputDone: when everything that it does at once is done. What a run of the wheel left open was ended before (finishWheelRun).
class InputObserver {
public:
  virtual void onInput(const PointerEvent* pointer, bool repeat) = 0;
  virtual void onInputDone() = 0;

protected:
  ~InputObserver() = default;
};

// TX.panel-faces: a tree drawn inside a widget of another tree (the project patch canvas hosts a device's panel in its
// world space at the canvas's zoom: pq/views/devices/panel_face.h). The inner tree keeps its own scale, layout, hover,
// capture and focus; the host forwards input to it and draws its paint where it shows it. What the inner tree's widgets
// need from the outer tree goes through this link: popups open in the outer tree's overlay layer (OverlayLayer::of)
// anchored where the host shows the rect (anchorRect), and the host hears when the inner tree wants work done.
class TreeHost {
public:
  virtual ~TreeHost() = default;
  // The outer tree's widget this tree is drawn in (its overlay layer and clipboard are the inner tree's).
  virtual Widget* hostWidget() const noexcept = 0;
  // A rect of the inner tree (its device px) in the outer tree's device px, where the host shows it now.
  virtual IRect toHost(const IRect& r) const noexcept = 0;
  // The inner tree was damaged, asked for a frame or set a timer: the host updates and repaints it soon. Called from
  // anywhere on the UI thread (inside dispatch, layout or update); the host must not re-enter the tree from here.
  virtual void treeNeedsUpdate() noexcept = 0;
};

struct PaintContext {
  DrawList& dl;
  const PaintResources& res;
  double time;    // seconds (the clock passed to UiTree::update)
  UiScale scale;  // logical → device px: the tree's scale (res.fonts are resolved at it)
  IRect clip;    // the scissor in effect: the visible part of the target (∩ the damage region in a partial
                 // redraw, UiTree::paint). Virtualised widgets draw only what intersects it (see ScrollView).
  IRect widget{};      // where the widget whose paint()/paintOver() runs may draw: its rect + declared visual
                       // overflow (text helpers cut glyph ink to it)
  uint64_t frame = 0;  // UiTree paint serial: one value for every damage rect of one frame (per-frame stats, budgets)
};

// Places children inside a Custom layout (Widget::arrange). place() assigns a rect and lays the child out.
class LayoutPass {
public:
  float scale() const noexcept { return scale_; }
  int32_t px(float logical) const noexcept;
  void place(Widget& child, const IRect& r);

private:
  friend class UiTree;
  explicit LayoutPass(UiTree& tree) noexcept : tree_(tree) {}
  UiTree& tree_;
  float scale_ = 1.0f;
};

// --- widget ---------------------------------------------------------------------------------------------

// AU.6: which ways a drag scrolls the views it rests at the edge of (Widget::dragScrolls, autoScrollDrag).
inline constexpr uint8_t kDragLeft = 1, kDragRight = 2, kDragUp = 4, kDragDown = 8;
inline constexpr uint8_t kDragX = kDragLeft | kDragRight, kDragY = kDragUp | kDragDown, kDragAll = kDragX | kDragY;
inline constexpr uint8_t kDragFollows = 16;  // (dragScrolls only) none, but its content moves with the view

class Widget {
public:
  explicit Widget(std::string name = {});
  virtual ~Widget();
  Widget(const Widget&) = delete;
  Widget& operator=(const Widget&) = delete;

  // --- tree ---
  Widget& addChild(std::unique_ptr<Widget> child);
  template <class W, class... Args>
  W& add(Args&&... args) {
    return static_cast<W&>(addChild(std::make_unique<W>(std::forward<Args>(args)...)));
  }
  // Detaches `child` (clearing hover/capture/focus/timers that pointed into it) and returns it.
  std::unique_ptr<Widget> removeChild(Widget& child);
  void clearChildren();
  // BR22.A: moves `child` to position `index` among the siblings (the last one paints and hit-tests on top). Nothing is
  // detached: hover, capture, focus and timers in it stay.
  void moveChild(Widget& child, size_t index);
  Widget* parent() const noexcept { return parent_; }
  size_t childCount() const noexcept { return children_.size(); }
  Widget& child(size_t i) const noexcept { return *children_[i]; }
  uint32_t indexInParent() const noexcept { return indexInParent_; }
  UiTree* tree() const noexcept { return tree_; }

  const std::string& name() const noexcept { return name_; }
  // Path of named ancestors below the root, e.g. "arrangement/track[3]/header/mute".
  std::string path() const;
  // Finds a descendant by relative path (unnamed widgets are transparent). nullptr when absent.
  Widget* find(std::string_view relativePath) const noexcept;
  bool isAncestorOf(const Widget& w) const noexcept;

  // --- layout spec (logical px) ---
  Widget& setWidth(Length l);
  Widget& setHeight(Length l);
  Widget& setSize(Length w, Length h);
  Widget& setLayout(LayoutKind k);
  Widget& setPadding(Insets p);
  Widget& setGap(int16_t g);
  // Main axis: where Fixed-only children sit when they don't fill the row/column. Cross axis: where a Fixed
  // cross size sits (Flex stretches, up to its max). Stack: `main` = horizontal, `cross` = vertical.
  Widget& setAlign(Align main, Align cross);
  const Length& width() const noexcept { return width_; }
  const Length& height() const noexcept { return height_; }
  LayoutKind layout() const noexcept { return layout_; }

  // Device-pixel rect from the last layout.
  const IRect& rect() const noexcept { return rect_; }

  // The parent must re-arrange (this widget's spec or visibility changed).
  void invalidateLayout() noexcept;
  // This widget must re-arrange its children (its own rect is unaffected), e.g. a scroll offset changed.
  void invalidateArrange() noexcept;

  // --- state ---
  bool visible() const noexcept { return has(kVisible); }
  void setVisible(bool v);
  bool enabled() const noexcept { return has(kEnabled); }
  void setEnabled(bool e);
  bool focusable() const noexcept { return has(kFocusable); }
  void setFocusable(bool f) noexcept { set(kFocusable, f); }
  // SX.6: a press on this (non-focusable) widget or inside it leaves the focus where it is, instead of moving it to the
  // nearest focusable ancestor (or nowhere): a modeless popup whose keys belong to the widget under it.
  bool keepsFocus() const noexcept { return has(kKeepsFocus); }
  void setKeepsFocus(bool k) noexcept { set(kKeepsFocus, k); }
  // Hittable widgets can be the target of pointer events; non-hittable ones let the pointer through to
  // whatever is below them (their children are still hit-tested). Default: true.
  bool hittable() const noexcept { return has(kHittable); }
  void setHittable(bool h) noexcept { set(kHittable, h); }
  // Whether a pointer at `p` (inside the rect) hits this hittable widget itself (SX.6). Default: anywhere in its rect;
  // a widget with see-through parts (a modeless popup's gaps) returns false there and the pointer reaches what is
  // below it. Called by hit testing: must not allocate.
  virtual bool hitsAt(Vec2 /*p*/) const noexcept { return true; }
  // BR22.H: whether this widget takes a pointer at `p` before its children do (what it paints over them: a floating
  // window's resize grip). Default: never. Called by hit testing: must not allocate.
  virtual bool hitsOver(Vec2 /*p*/) const noexcept { return false; }
  // BR20.C: a hit-blocked widget and its whole subtree are skipped by hit testing (still painted): the pointer reaches
  // what is under it. The overlay layer blocks the popups opened before an open menu (a floating window under a
  // context menu), so a press on them is a press outside the menu, as anywhere else in the app.
  bool hitBlocked() const noexcept { return has(kHitBlocked); }
  void setHitBlocked(bool b) noexcept { set(kHitBlocked, b); }
  bool clipsChildren() const noexcept { return has(kClipChildren); }
  void setClipChildren(bool c) noexcept { set(kClipChildren, c); }
  // A text-entry widget: while it has focus it receives TextEvents and swallows printable keys (they never
  // reach ancestors or keymaps).
  bool acceptsTextInput() const noexcept { return has(kTextInput); }
  void setAcceptsTextInput(bool t) noexcept { set(kTextInput, t); }

  bool hovered() const noexcept { return has(kHovered); }
  bool focused() const noexcept { return has(kFocused); }
  bool captured() const noexcept { return has(kCaptured); }

  // Mouse cursor (pq/ui/input.h Cursor): what this widget wants under the pointer at `pos` (device px). The default
  // returns the shape set with setCursor (Inherit = ask the parent). Override for widgets whose parts differ (a
  // note's body vs its edges). While a widget holds the pointer capture (a drag), its cursorAt decides alone.
  void setCursor(Cursor c) noexcept { cursor_ = c; }
  Cursor cursor() const noexcept { return cursor_; }
  virtual Cursor cursorAt(Vec2 /*pos*/) const { return cursor_; }

  // Keymap scope that is active while focus is inside this widget's subtree (kNoScope = none).
  void setKeyScope(ScopeId s) noexcept { keyScope_ = s; }
  ScopeId keyScope() const noexcept { return keyScope_; }

  // --- redraw / time ---
  // Damages this widget's rect (clipped by clipping ancestors). Call when its appearance changed.
  void markDirty() noexcept;
  // Paint that deliberately reaches outside the rect (a popup's drop shadow), in logical px per side. Damage
  // (markDirty, layout moves, removal) and paint culling then use the rect grown by ceil(overflow × scale) + 1
  // device px (the +1 covers AA feathers), so partial redraw (T0.7-fix1) neither leaves the overflow stale nor
  // skips repainting it. Default: none; everything else must paint inside its rect.
  void setVisualOverflow(Insets logicalPx) noexcept;
  const Insets& visualOverflow() const noexcept { return overflow_; }
  // onFrame(now) is called once at the next frame. Re-request from onFrame to animate; stop requesting and
  // the UI is idle again.
  void requestFrame();
  // onTimer(id) is called once at or after now + delaySeconds (the frame loop sleeps until then).
  uint32_t requestTimer(double delaySeconds);
  // OP.2: onTimer(id) at the tree's next readout tick (pq/ui/readout_clock.h). For widgets that only SHOW live audio
  // data (meters, visualiser faces, analysers, modulation rings, cable glow): every one of them is polled in the same
  // frames, at the readout rate (60 Hz by default, a setting), instead of each at its own period and phase. Not for
  // playheads, gestures or open / hover animations: those keep requestFrame / requestTimer. 0 outside a tree.
  uint32_t requestReadoutTimer();
  // VS.26: onTimer(id) in the first frame that can show a moment delaySeconds from now (nextFrameTick): for a line that
  // moves on by itself, at most once per refresh and in the frames of the others. With no refresh period known
  // (UiTree::setReadoutRefresh) a timer, at 144 a second at most.
  uint32_t requestFrameTimer(double delaySeconds);
  void cancelTimer(uint32_t id) noexcept;

  // --- overridables ---
  virtual void paint(PaintContext&) {}
  virtual void paintOver(PaintContext&) {}  // after the children (focus rings, overlays)
  // PL.1: LIGHT: what a widget draws over the finished picture, e.g. the glow of a track that sounds, moving with its level. It is drawn on
  // the way to the screen (FrameDesc::lights), so a change (UiTree::lightsChanged) paints no widget again. Called for a widget with
  // setLights(true) once a frame per part of it that nothing lies over: ctx.clip is that part, ctx.dl is clipped to it.
  virtual void paintLights(PaintContext&) {}
  void setLights(bool on);
  // false: the widget paints nothing itself, what is under it shows beside its children (the layer the popups stand in).
  virtual bool covers() const noexcept { return true; }
  // AU1225: whether it paints every pixel of `part` (device px, the window's) opaque, so that nothing of what lies under it is seen there.
  // Asked of the widgets with setHides() only (the floating windows: a handful at most), each time a widget asks what of it is shown.
  virtual bool hides(const IRect& /*part*/) const noexcept { return false; }
  // Events arrive in device px. Return true when handled: pointer events stop bubbling to ancestors, and a
  // handled Down captures the pointer to this widget until every button is released.
  virtual bool onPointer(const PointerEvent&) { return false; }
  // AQ (views-timeline-6): asked of the widget holding the pointer: its drag sets a VALUE (a knob, a handle), so only the
  // newest position counts. The tree then holds the drag's moves back and hands it the newest one once per frame, before
  // the frame is laid out and painted; whatever else comes first (the release, a key, a wheel, another modifier) finds it
  // delivered (UiTree::deliverHeldMove). Default false: a drag whose every point counts (a stroke, painted steps).
  virtual bool holdsMoves() const noexcept { return false; }
  // AU.6: asked of the widget holding the pointer: the ways its drag scrolls the views around it, 0 while nothing is
  // dragged. While the pointer rests near an edge (and came from further in) the tree calls autoScrollDrag on it and its
  // ancestors every frame. Whenever the view moved under the drag — that way, by the wheel, a key, the follow —
  // (UiTree::contentMoved) the tree hands it the newest move again before the next paint and before the release; the
  // widget keeps what it grabbed under the pointer by anchoring its press in the content.
  virtual uint8_t dragScrolls() const noexcept { return 0; }
  virtual bool onKey(const KeyEvent&) { return false; }
  virtual bool onText(const TextEvent&) { return false; }
  // BR22.A: a key that acts at the pointer, offered to the widget under it and its ancestors before the focused widget
  // (UiTree::keyAtPointer), so the view pointed at answers wherever the focus is: Tab, the pickers of the views. Not while
  // typing, in a menu or dialog, during a drag, or while the focus is moved by the keyboard (its ring shown).
  virtual bool onKeyAtPointer(const KeyEvent&) { return false; }
  // KB.2: a key nothing used (no listener, focused widget, ancestor or binding), offered to the focused widget last
  // (a plugin node editor takes the keys the app leaves). Not while a text field is focused.
  virtual bool onLeftoverKey(const KeyEvent&) { return false; }
  virtual void onHoverChanged(bool /*hovered*/) {}
  virtual void onFocusChanged(bool /*focused*/) {}
  // The focus came into this widget's subtree (itself included) from outside it, or left it. For what the widget shows of it (a
  // window's title bar): the handler changes neither the tree nor the focus.
  virtual void onFocusWithin(bool /*within*/) {}
  virtual void onCaptureLost() {}  // capture ended without a button release (widget removed, window lost focus)
  // BR.AJ: the middle-button pan, one mechanism for every view. A middle press that nothing under the pointer took
  // (onPointer false all the way up) is offered to that widget and its ancestors, nearest first: the first whose
  // panBegin(pos) returns true is captured and gets panBy(delta) — the device px the pointer moved — on every move
  // until the release, then panEnd() (also when the capture is lost). Meanwhile the tree's cursor is Cursor::Move and
  // the widget gets no onPointer. Default: no pan.
  virtual bool panBegin(Vec2 /*pos*/) { return false; }
  virtual void panBy(Vec2 /*delta*/) {}
  virtual void panEnd() {}
  // The user abandoned what the pointer was doing (the window lost focus: UiTree::cancelInteraction): drop any drag
  // or value gesture without keeping it. Called on the captured widget before its onCaptureLost (T3.x-fix-edit).
  virtual void onInteractionCancelled() {}
  // SW-A-03: end the wheel run this widget registered with UiTree::setWheelRun now (its undo step is committed), as
  // its timer would have. Called by the tree on the next press or key, before it is routed.
  virtual void finishWheelRun() {}
  virtual void onFrame(double /*now*/) {}
  virtual void onTimer(uint32_t /*id*/) {}
  // Virtualisation hook: the size of this widget's content when it is the content of a ScrollView with the
  // given viewport. Default: Fixed lengths, else the viewport. Views with huge content return their extent
  // and paint only PaintContext::clip.
  virtual ISize contentExtent(ISize viewport) const;
  // LayoutKind::Custom: place every visible child with pass.place().
  virtual void arrange(LayoutPass& /*pass*/) {}
  // Info-view text for this widget (empty: ask the parent, see infoFor()).
  virtual InfoText info() const { return {}; }
  // SW.U4: the keyboard's CONTEXT-MENU KEY (Menu / Apps, or Shift+F10, when no binding takes it) right-clicks where the
  // focused widget says (device px), through the ordinary pointer dispatch: whatever a right press there opens (the
  // selected clip's menu, the selected block's) opens, and its keys work like any menu's. nullopt: ask the parent; when
  // no one answers, the focused widget's centre.
  virtual std::optional<Vec2> contextMenuPoint() const { return std::nullopt; }
  // Tells the tree that info() changed in place (e.g. another item inside the widget is under the pointer); the
  // tree's observers re-read it when this widget or a child of it is hovered. Cheap when it is not.
  void infoChanged() noexcept;
  // Tooltip text shown after a hover delay by the OverlayLayer (pq/ui/overlay.h). Empty: none.
  virtual std::string_view tooltip() const { return {}; }
  // --- drag and drop (T5.7, pq/ui/drag.h) ---
  // A drag is over this widget at `pos` (device px) with modifiers `mods`: what a drop would do. Effect None = not a
  // target for this payload (the tree asks the parent). Called on every move of the session.
  virtual DropFeedback dragOver(const DragPayload& /*payload*/, Vec2 /*pos*/, Mods /*mods*/) { return {}; }
  // The session left this target (the pointer moved to another one, left the window, or the drag was cancelled).
  virtual void dragLeave() {}
  // The payload was released here (after a dragOver that accepted it). Returns the effect it had (None: nothing done).
  virtual DropEffect drop(const DragPayload& /*payload*/, Vec2 /*pos*/, Mods /*mods*/) { return DropEffect::None; }
  // A drag rests at `pos`: scroll your own axis if `pos` is near your edge, in one of the `ways` (kDragLeft …), by `dt`
  // seconds' worth (0: only report).
  // Returns whether you scrolled (or, with dt = 0, would): the tree keeps frames coming while any widget says so.
  virtual bool autoScrollDrag(Vec2 /*pos*/, double /*dt*/, uint8_t /*ways*/) { return false; }

protected:
  enum Flag : uint32_t {
    kVisible = 1u << 0,
    kEnabled = 1u << 1,
    kFocusable = 1u << 2,
    kHittable = 1u << 3,
    kClipChildren = 1u << 4,
    kTextInput = 1u << 5,
    kHovered = 1u << 6,
    kFocused = 1u << 7,
    kCaptured = 1u << 8,
    kArrangeDirty = 1u << 9,     // my children must be re-arranged
    kDescendantDirty = 1u << 10, // some descendant has kArrangeDirty
    kFrameRequested = 1u << 11,
    kFrozen = 1u << 12,          // layout scratch (flex clamping)
    kKeepsFocus = 1u << 13,      // a press on it leaves the focus where it is (SX.6)
    kHitBlocked = 1u << 14,      // hit testing skips it and its subtree (BR20.C)
    kHides = 1u << 15,           // the tree asks it hides()
  };
  bool has(uint32_t f) const noexcept { return (flags_ & f) != 0; }
  void set(uint32_t f, bool on) noexcept { flags_ = on ? (flags_ | f) : (flags_ & ~f); }
  void setHides() noexcept { set(kHides, true); }  // in the constructor (the tree keeps a list: Widget::attach)

private:
  friend class UiTree;
  friend class LayoutPass;
  void attach(UiTree* tree) noexcept;
  Widget* findSegment(std::string_view segment) const noexcept;

  UiTree* tree_ = nullptr;
  Widget* parent_ = nullptr;
  std::vector<std::unique_ptr<Widget>> children_;
  std::string name_;
  IRect rect_{};
  Length width_{};
  Length height_{};
  Insets padding_{};
  Insets overflow_{};  // setVisualOverflow
  int16_t gap_ = 0;
  LayoutKind layout_ = LayoutKind::Stack;
  Align mainAlign_ = Align::Start;
  Align crossAlign_ = Align::Start;
  ScopeId keyScope_ = kNoScope;
  Cursor cursor_ = Cursor::Inherit;
  uint32_t indexInParent_ = 0;
  // Timers pending when the widget left its tree (a removeChild that moves it, e.g. the circuit view between its home
  // and its floating window): due time and id, queued again on its next attach, so an id the widget keeps stays live.
  std::vector<std::pair<double, uint32_t>> parkedTimers_;
  uint32_t flags_ = kVisible | kEnabled | kHittable | kArrangeDirty;
  int32_t mainSize_ = 0;  // layout scratch
};

// --- splitter -------------------------------------------------------------------------------------------
// Two panes separated by a draggable handle. `position` is the size of the anchored pane in logical px,
// clamped to [minAnchored, maxAnchored]; at layout the anchored pane also yields so the other pane keeps
// minOther (unless that would push the anchored pane below its own minimum). Anchor::Second keeps e.g. a
// bottom detail view at its height while the window resizes.
class Splitter : public Widget {
public:
  enum class Axis : uint8_t { Horizontal, Vertical };  // Horizontal: panes side by side
  enum class Anchor : uint8_t { First, Second };

  Splitter(std::string name, Axis axis, float position, Anchor anchor = Anchor::First);
  void setLimits(int32_t minAnchored, int32_t maxAnchored, int32_t minOther);
  void setHandleThickness(int32_t logicalPx);
  void setHandleColor(Rgba c) noexcept { handleColor_ = c; }
  float position() const noexcept { return position_; }
  void setPosition(float logicalPx);
  IRect handleRect() const noexcept { return handle_; }
  bool dragging() const noexcept { return dragging_; }
  // BR.I: the user moved the handle (called once when a drag that moved it ends) / double-clicked it.
  std::function<void()> onUserMoved, onDoubleClick;

  void arrange(LayoutPass& pass) override;
  bool onPointer(const PointerEvent& e) override;
  void onCaptureLost() override;
  void paint(PaintContext& ctx) override;
  Cursor cursorAt(Vec2 pos) const override;

private:
  Axis axis_;
  Anchor anchor_;
  float position_;
  int32_t minAnchored_ = 0, maxAnchored_ = kUnbounded, minOther_ = 0;
  int32_t thickness_ = 4;
  Rgba handleColor_ = 0;
  IRect handle_{};
  bool dragging_ = false, dragMoved_ = false;
  float dragStart_ = 0;      // pointer main coordinate at Down
  int32_t dragStartPx_ = 0;  // anchored pane size at Down
  int32_t anchoredPx_ = 0;   // from the last layout
};

// The info text of `w` or its nearest ancestor that has one (empty if none). For the info view (T3.7).
InfoText infoFor(const Widget* w);

// --- scroll view ----------------------------------------------------------------------------------------
// Viewport onto its first child (the content). The content's size comes from content->contentExtent(); its
// rect is offset by the scroll position and painted with the viewport as clip, so a virtualised content
// widget draws only PaintContext::clip. Wheel scrolls vertically (Shift+wheel horizontally).
class ScrollView : public Widget {
public:
  ScrollView(std::string name, bool horizontal = true, bool vertical = true);
  ~ScrollView() override;
  Widget* content() const noexcept { return childCount() ? &child(0) : nullptr; }
  int32_t scrollX() const noexcept { return scrollX_; }
  int32_t scrollY() const noexcept { return scrollY_; }
  // Device px; clamped to the content at the next layout.
  void scrollTo(int32_t x, int32_t y);
  ISize contentSize() const noexcept { return content_; }
  void setWheelStep(float logicalPx) noexcept { wheelStep_ = logicalPx; }
  bool scrollsHorizontally() const noexcept { return horizontal_; }
  bool scrollsVertically() const noexcept { return vertical_; }
  // Something that follows the scroll state (Scrollbar in pq/ui/controls.h): told when the scroll position,
  // viewport or content size changes, and when the ScrollView is destroyed. At most 2 per ScrollView; a
  // dependent unlinks itself before it is destroyed.
  struct Dependent {
    virtual ~Dependent() = default;
    virtual void onScrollChanged() noexcept = 0;
    virtual void onScrollViewGone() noexcept = 0;
  };
  bool linkDependent(Dependent* d) noexcept;
  void unlinkDependent(Dependent* d) noexcept;

  void arrange(LayoutPass& pass) override;
  bool onPointer(const PointerEvent& e) override;
  // T5.7: a drag near the viewport's edges scrolls (up to kDragScrollSpeed logical px/s at the edge).
  bool autoScrollDrag(Vec2 pos, double dt, uint8_t ways) override;
  static constexpr float kDragScrollZone = 24.0f;    // logical px from the edge
  static constexpr float kDragScrollSpeed = 900.0f;  // logical px per second at the edge itself
  // One axis of any view that scrolls under a drag: device px per second for a drag at `pos` of [lo, hi); 0 away from
  // the edges and at an edge whose way (`back`: lo's, `on`: hi's) is not open.
  static float dragScrollSpeed(float pos, int32_t lo, int32_t hi, float scale, bool back, bool on) noexcept;

private:
  void notifyDependents() noexcept;
  Dependent* dependents_[2] = {};
  bool horizontal_, vertical_;
  int32_t scrollX_ = 0, scrollY_ = 0;
  ISize content_{};
  float wheelStep_ = 48.0f;
  float dragAccX_ = 0, dragAccY_ = 0;  // T5.7: auto-scroll fractions (device px)
};

// --- tree -----------------------------------------------------------------------------------------------
enum class KeyResult : uint8_t {
  Unhandled,
  Widget,         // the focused widget or an ancestor handled it
  TextSwallowed,  // a focused text-entry widget claimed a printable key
  Action,         // a keymap binding ran an action
  ScopeSwallowed, // a scope with swallowUnbound stopped an unbound key
  Focus,          // Tab / Shift+Tab moved focus
};

// What update() does with a held move (Widget::holdsMoves): hand it over, or keep it for the update before the next frame.
enum class HeldMove : uint8_t { Deliver, Keep };

class UiTree {
public:
  UiTree();
  ~UiTree();
  UiTree(const UiTree&) = delete;
  UiTree& operator=(const UiTree&) = delete;

  Widget& setRoot(std::unique_ptr<Widget> root);
  template <class W, class... Args>
  W& emplaceRoot(Args&&... args) {
    return static_cast<W&>(setRoot(std::make_unique<W>(std::forward<Args>(args)...)));
  }
  Widget* root() const noexcept { return root_.get(); }
  // Path from the root ("" = root). nullptr when absent.
  Widget* find(std::string_view path) const noexcept;

  // Target size in device px and the logical → device scale. Damages everything; a scale change also
  // invalidates every widget's layout (every logical length maps to a new device size).
  void setViewport(uint32_t width, uint32_t height, UiScale scale = {});
  uint32_t width() const noexcept { return width_; }
  uint32_t height() const noexcept { return height_; }
  const UiScale& uiScale() const noexcept { return scale_; }
  float scale() const noexcept { return scale_.factor; }

  // --- frame ---
  // Delivers a held move, runs due timers, frame requests and layout. Call once per loop iteration with the current time
  // (s). Keep: for an update that no frame follows at once (the window loop's, right after a frame).
  void update(double now, HeldMove held = HeldMove::Deliver);
  // True when update() left something to draw (damage). Paint then.
  bool needsPaint() const noexcept { return damage_.needsFrame(); }
  // True when the loop must not block: something to draw, a pending frame request or pending layout.
  bool needsFrame() const noexcept;
  // Earliest pending timer (s), or +infinity. The loop may sleep until then when !needsFrame().
  double nextWakeTime() const noexcept;
  // --- OP.2: the readout grid (pq/ui/readout_clock.h; Widget::requestReadoutTimer) ---
  // The target rate of the readouts (Hz; 30 by default). Applies from each readout's next poll on.
  void setReadoutRate(double hz) noexcept;
  double readoutRate() const noexcept { return readoutHz_; }
  // From the frame loop, before update(): the refresh period the frames are paced by (<= 0: unknown) and when a
  // compositor pass last returned (< 0: unknown), on update()'s clock. The grid's period becomes a whole number of
  // refresh periods and its ticks follow the passes. Never called (tests): the grid runs free at 1 / rate.
  void setReadoutRefresh(double refreshPeriod, double pass) noexcept;
  const ReadoutGrid& readoutGrid() const noexcept { return readoutGrid_; }
  // VS.0: the refresh period told (s; 0: unknown); a tree inside another's widget asks the outer one.
  double refreshPeriod() const noexcept;
  // When a readout asking now is polled next. A tree drawn inside another's widget (TreeHost) uses the outer tree's
  // grid: one phase for everything in the window.
  double nextReadoutTick() const noexcept;
  // VS.26: when a widget asking now for a frame `delay` seconds ahead is looked at (Widget::requestFrameTimer).
  double nextFrameTick(double delay) const noexcept;
  // TX.panel-faces: a widget asked for a frame or layout is pending (needsFrame without the damage).
  bool framesRequested() const noexcept { return !frameRequests_.empty() || layoutPending_; }
  // Draws the whole tree into `dl` (already reset to width()×height()) and clears the damage.
  void paint(DrawList& dl, const PaintResources& res, double now);
  // Partial redraw (T0.7-fix1): paints only the widgets that intersect `region` (PaintContext::clip starts as
  // region ∩ target, so virtualised widgets draw only that range) and clears the damage. Pass the bounding box
  // of damage().rects() (read after update()/layoutNow()) and render the list with those rects as the frame's
  // damage (pq/ui/renderer.h FrameDesc): unchanged pixels stay in the persistent target, so the list needs only
  // what touches the rects. Contract: a widget's paint() / paintOver() stays inside its rect.
  void paint(DrawList& dl, const PaintResources& res, double now, const IRect& region);
  // Partial redraw per damage rect (T3.x-fix-paint, M3 review H8): paints the tree once per rect, each pass under a
  // draw-list clip of that rect (PaintContext::clip = the rect), so the list holds only what touches each rect
  // instead of everything in their bounding box (a playhead column, a readout at the top and meters at the right
  // edge no longer repaint the lanes between them). A widget reaching several rects paints once per rect, inside each.
  // Every pass shares one PaintContext::frame. Render the list with the same rects as the frame's damage. An empty
  // span paints nothing (clears the damage).
  void paint(DrawList& dl, const PaintResources& res, double now, std::span<const IRect> rects);
  // The damage rects of the next frame, clipped to the target (after update()/layoutNow()): what paint(…, rects)
  // and the renderer's FrameDesc::damage take. Returns the count (≤ Damage::kMaxRects); `area` = their total px.
  uint32_t damageRects(IRect (&out)[Damage::kMaxRects], int64_t& area) const noexcept;
  Damage& damage() noexcept { return damage_; }
  // PL.1: the lights moved: a frame is due, nothing is painted again. And they are drawn into `dl` (reset to width() x height()), after
  // paint(); false: there are none. Cheap enough for every frame while there are some: the caller keeps no list of them.
  void lightsChanged() noexcept;
  bool paintLights(DrawList& dl, const PaintResources& res, double now);
  // Forces a full relayout at the next update() (benchmarks, theme changes).
  void invalidateAll() noexcept;
  void layoutNow();  // runs pending layout immediately (update() does this too)
  // BR.J: a layout pass runs now (widgets placed, then the observers' onLayout): what an observer would redo after a
  // change it hears of mid-pass (a canvas rebuilt in its arrange) it can leave to its onLayout.
  bool inLayout() const noexcept { return inLayout_; }

  // --- input ---
  bool dispatch(const InputEvent& e);
  bool dispatchPointer(const PointerEvent& e);
  // A value drag's newest move waits for the next frame (Widget::holdsMoves; needsFrame() is true meanwhile). A tree inside
  // another's widget holds none: the outer one does, asking through the host widget. deliverHeldMove: hands it over now
  // (nothing without one); dropped when its drag has ended.
  bool moveHeld() const noexcept { return heldFor_ != nullptr && heldFor_ == captured_; }
  void deliverHeldMove();
  KeyResult dispatchKey(const KeyEvent& e);
  bool dispatchText(const TextEvent& e);
  // BR.AJ: starts the tree's pan on `w` (Widget::panBegin; the pointer captured to it) — what dispatchPointer does
  // with a middle press nothing took, for a widget that receives presses on another's behalf (a popup's outside-press
  // handler handing the pan to the widget it opened from). False: something holds the pointer, or w does not pan.
  bool beginPan(Widget& w, Vec2 pos);
  // Deepest visible, hittable widget under p (children outside their parent's rect are not hit).
  Widget* hitTest(Vec2 p) const noexcept;

  Widget* hovered() const noexcept { return hovered_; }
  Widget* captured() const noexcept { return captured_; }
  // AU.6: a view scrolled or zoomed: a drag that scrolls (Widget::dragScrolls) gets its newest move again. (Any widget
  // that moves its content without a layout says so; a ScrollView does.)
  void contentMoved() noexcept;
  Widget* focus() const noexcept { return focus_; }
  // The cursor for the pointer now: the captured widget's (during a drag) or the hovered widget's, asking ancestors
  // while a widget says Inherit; Arrow when nothing asks or the pointer is outside the window. Cheap (a walk up
  // the hovered widget's ancestors); the app compares it with what it last applied after each event and frame.
  Cursor cursor() const;
  // The modifier keys held now (kChordMask bits), from the last pointer or key event, including the modifier key that
  // event pressed or released. cursorAt overrides read it to show what a press with them would do (Alt on a
  // canvas: pan); the app re-applies the cursor after key events too, so the cursor follows a modifier with the pointer
  // still (T4.16-fix1).
  Mods mods() const noexcept { return mods_; }
  // TX.resize: whether non-modifier key `k` is held now — pressed and not yet released, from every key event dispatched
  // (wherever the focus is; a hold that does nothing else, like S over a project patch block, which then resizes it).
  // cancelInteraction forgets them (the window lost focus: their releases may never arrive). At most kMaxHeldKeys.
  bool keyHeld(Key k) const noexcept;
  static constexpr uint32_t kMaxHeldKeys = 8;
  // `keyboard`: focus moved by the keyboard (Tab, menu navigation), so controls show a focus ring
  // (focusVisible()); focus from a pointer press does not.
  void setFocus(Widget* w, bool keyboard = false);
  bool canFocus(const Widget& w) const noexcept;  // focusable, enabled and to be seen
  bool focusVisible() const noexcept { return focusVisible_; }
  // Last pointer position seen by dispatch (device px).
  Vec2 pointerPos() const noexcept { return pointer_; }
  // Moves focus to the next (or previous) visible, enabled, focusable widget in tree order, wrapping.
  bool focusNext(bool backwards = false);
  // SW.U4: the context-menu key's right click (Widget::contextMenuPoint of the focus or an ancestor, else the focused
  // widget's centre). False: nothing has the focus.
  bool openContextMenuByKey();
  // SW-A-16: the focus is inside an overlay popup (a menu, a popover, the preferences window).
  bool focusInPopup() const noexcept;
  // SW-A-03: a wheel run (a store gesture held open until a short timer ends it) is open on `w`. The next pointer
  // press or non-modifier key press ends it first (Widget::finishWheelRun), so Ctrl+Z undoes it and a drag right
  // after it is its own undo step. One run at a time: a run on another widget ends the previous one.
  void setWheelRun(Widget* w);
  void finishWheelRun();
  Widget* wheelRun() const noexcept { return wheelRun_; }
  // Ends a capture without a button release (calls onCaptureLost).
  void releaseCapture();
  // The window lost focus mid-gesture (an alt-tab during a drag): a held move, the captured widget's onInteractionCancelled, then
  // releaseCapture. Its drag ends without an edit (M3 review L19).
  void cancelInteraction();

  // --- drag and drop (T5.7, pq/ui/drag.h) ---
  // Starts an internal drag of `payload` from the widget holding the pointer capture (false without one: a drag
  // starts only inside a pointer gesture). The session follows the pointer until the release (drop), Esc or a lost
  // capture (cancel).
  bool beginDrag(DragPayload payload);
  // An external (OS) drag entered the window, moved, left, or was dropped (device px). dragMove / dragDrop return the
  // target's effect (None: refused).
  void dragEnter(DragPayload payload, Vec2 pos, Mods mods);
  DropEffect dragMove(Vec2 pos, Mods mods);
  void dragExit();
  DropEffect dragDrop(Vec2 pos, Mods mods);
  // Ends a session without dropping (dragLeave on the target).
  void cancelDrag();
  // T5.12: an internal drag whose pointer leaves the window ends here (the target sees dragLeave, the source loses the
  // capture) and its payload goes to `handler` (the app starts an OS drag with it: Explorer then owns the gesture; the
  // handler may run a modal loop). Without a handler the session simply follows the pointer outside the window.
  void setDragOutHandler(std::function<void(DragPayload)> handler) { dragOut_ = std::move(handler); }
  bool dragging() const noexcept { return drag_ != nullptr; }
  const DragPayload* dragPayload() const noexcept;
  Widget* dropTarget() const noexcept;
  DropFeedback dropFeedback() const noexcept;
  // Device-px rect of the ghost as last laid out (empty: none).
  IRect dragGhostRect() const noexcept;

  // --- actions and keymaps ---
  // Uses `actions` and `keymap` for key routing (both must outlive the tree or be replaced). Resolves every
  // binding's action id now; ids with no registered action are kept unresolved and do nothing.
  void setKeymap(const ActionRegistry* actions, const Keymap* keymap);
  // Modal scopes (macro mode, a modal dialog) are consulted before the focus chain, newest first.
  // T6.4: the tree's key listener (null: none); it must outlive the tree or be reset.
  void setKeyListener(KeyListener* l) noexcept { keyListener_ = l; }
  KeyListener* keyListener() const noexcept { return keyListener_; }
  void pushModalScope(ScopeId s) noexcept;
  void removeModalScope(ScopeId s) noexcept;
  const ActionRegistry* actions() const noexcept { return actions_; }
  // SW.U3: the menus' hover help for an item without its own (MenuItem::info): a line for its label ("": none). The
  // views set it (views::menuHelp, a table of the stock labels); null: only the items' own lines.
  using MenuHelp = std::string_view (*)(std::string_view label) noexcept;
  void setMenuHelp(MenuHelp fn) noexcept { menuHelp_ = fn; }
  MenuHelp menuHelp() const noexcept { return menuHelp_; }
  // A line to the user from a control (a typed value it cannot read); the views show it in the status line.
  void setNotice(std::function<void(std::string)> fn) { notice_ = std::move(fn); }
  void notice(std::string text) const {
    if (notice_) notice_(std::move(text));
  }

  // --- services for widgets ---
  // What the tree is painted with (the frame loop / TestDriver sets it; must outlive the tree or be reset).
  // Widgets use it to measure text outside paint.
  void setResources(const PaintResources* res) noexcept { resources_ = res; }
  const PaintResources* resources() const noexcept { return resources_; }
  // TX.panel-faces: this tree is drawn inside a widget of another tree (see TreeHost; null: a top-level tree).
  void setHost(TreeHost* host) noexcept { host_ = host; }
  TreeHost* host() const noexcept { return host_; }
  // The clock passed to the last update() (seconds): hosts that drive inner trees use one time base.
  double now() const noexcept { return now_; }
  // VS.32: … or the time of the input that is handed on now. (The last update may be long ago while nothing moves: two notches of the
  // wheel after a pause would be as far apart as the pause.)
  void setNow(double now) noexcept { now_ = now > now_ ? now : now_; }
  // AQ.9: the part of `r` (device px, of widget `w`) that is on screen: clipped as its painting is, by the ancestors that
  // clip their children and by the window; empty while `w` or an ancestor is hidden, the window shows nothing
  // (setPresented), or a floating window lies over all of it (AU1225: Widget::hides; one that lies over some of it cuts
  // nothing off). Whatever uncovers it damages what was covered, all of it: it is painted then, and goes on from there.
  // What a widget with work of its own (a poll, a clock) asks before it does it: is anybody looking?
  IRect shownPart(const Widget& w, IRect r) const noexcept;
  // Damages that part: what markDirty does for the whole widget, for one that knows what moved in it.
  void damagePart(const Widget& w, const IRect& r) noexcept;
  // The frame loop says whether the window shows its frames (false: it is minimised, nothing is painted). While it does
  // not, nothing is on screen and nothing is damaged; all of it is, once it does again.
  // AQ (ui-core-7): meanwhile the timers run on a slow beat instead of up to 144 times a second. They are not stopped:
  // what looks at the playhead also moves the engine's side on (ProjectLink::playhead: the end of a take, live clips,
  // sleeping tracks, retired data). A timer is served at the first beat at or after its time, so at most kHiddenBeat late
  // and all of them together; those due within the first beat keep their time (what stops when hidden finds out then).
  // Shown again, whatever is due runs in the next update, once.
  static constexpr double kHiddenBeat = 0.1;  // seconds
  void setPresented(bool on) noexcept;
  // The clipboard text fields use (null: an in-process clipboard).
  void setClipboard(Clipboard* c) noexcept { clipboard_ = c; }
  Clipboard& clipboard();
  void addObserver(TreeObserver* o);
  // Widget::infoChanged: observers' onInfoChanged when `w` is hovered or contains the hovered widget.
  void infoChanged(const Widget* w);
  void removeObserver(TreeObserver* o) noexcept;
  void addInputObserver(InputObserver* o);
  void removeInputObserver(InputObserver* o) noexcept;

  struct Stats {
    uint64_t framesPainted = 0;
    uint64_t layoutPasses = 0;
    uint64_t widgetsArranged = 0;  // widgets whose children were (re)placed
    uint64_t widgetsPainted = 0;   // last paint
  };
  const Stats& stats() const noexcept { return stats_; }

private:
  friend class Widget;
  friend class LayoutPass;
  void place(Widget& w, const IRect& r);
  void arrangeChildren(Widget& w);
  void arrangeLinear(Widget& w, bool row);
  void arrangeStack(Widget& w);
  void layoutDirty(Widget& w);
  void detachSubtree(Widget& w) noexcept;
  void clearInteraction(Widget& w) noexcept;  // hover / capture / focus inside w end (hidden, disabled, removed)
  void damageWidget(const Widget& w) noexcept;
  void noteOverflow(const Insets& o) noexcept;
  void paintWidget(Widget& w, PaintContext& ctx);
  bool coveredBy(const Widget& by, const Widget& w, const IRect& r) const noexcept;  // `by` hides `r` of `w`, which it lies over
  bool covered(const Widget& w, const IRect& r) const noexcept;                      // … one of hiding_ does
  void cutCovered(const Widget& by, std::vector<IRect>& parts) const;  // PL.1: what `by` lies over goes from `parts`
  Widget* hitRec(Widget& w, Vec2 p, const Widget* skip = nullptr) const noexcept;  // skip: that subtree is not there
  void updateHover(Vec2 p);
  bool holdMove(const PointerEvent& e);  // a value drag's move: kept (true), or not its to keep
  bool bubblePointer(Widget* from, const PointerEvent& e, bool only = false);  // only: `from` alone (BR.AJ)
  bool runBinding(ScopeId scope, const KeyEvent& e, KeyResult& result);
  bool focusInForm() const noexcept;       // the focus is in a popup that took it when it opened (a menu, a dialog)
  bool keyAtPointer(const KeyEvent& e);    // BR22.A: Widget::onKeyAtPointer, from the widget under the pointer up
  void requestFrame(Widget& w);

  std::unique_ptr<Widget> root_;
  std::vector<Widget*> lights_;    // PL.1: Widget::setLights
  std::vector<const Widget*> hiding_;  // AU1225: those with kHides
  std::vector<IRect> lightParts_;  // … scratch
  Damage damage_;
  uint32_t width_ = 0, height_ = 0;
  UiScale scale_{};
  bool layoutPending_ = true;
  bool inLayout_ = false;  // BR.J: layoutNow runs
  uint64_t paintSerial_ = 0;  // PaintContext::frame
  int16_t maxOverflow_ = 0;  // largest visual overflow (logical px) any widget of the tree has declared
  IRect clip_{};  // during layout: the visible area through the clipping ancestors of the widget being placed

  Widget* hovered_ = nullptr;
  Widget* captured_ = nullptr;
  const Widget* heldFor_ = nullptr;  // heldMove_ waits for this widget's drag (null: none; compared with captured_ only)
  PointerEvent heldMove_{};
  // AU.6 (drag.cpp): the captured widget's drag at the edges.
  bool scrollAtEdge(double dt);
  void watchEdges();              // after each move it got
  void followContent();           // its newest move again, if the content moved
  void scrollCaptured(double now);  // update()
  bool dragsCaptured() const noexcept { return captured_ != nullptr && !drag_ && !panning_ && (edgeScroll_ || contentMoved_); }
  Vec2 dragLo_{0, 0}, dragHi_{0, 0};  // where the pointer was since the press
  double edgeTick_ = -1.0;            // update() time of the last step
  bool edgeScroll_ = false;           // near an edge that scrolls: frames keep coming
  bool contentMoved_ = false;
  bool panning_ = false;  // BR.AJ: captured_ pans (Widget::panBegin)
  Vec2 panLast_{0, 0};
  Widget* focus_ = nullptr;
  Widget* wheelRun_ = nullptr;  // SW-A-03
  bool focusVisible_ = false;
  const PaintResources* resources_ = nullptr;
  TreeHost* host_ = nullptr;  // TX.panel-faces
  Clipboard* clipboard_ = nullptr;
  std::unique_ptr<Clipboard> localClipboard_;
  std::vector<TreeObserver*> observers_;
  uint8_t buttonsHeld_ = 0;  // bit (button - 1)
  Mods mods_ = mod::kNone;  // mods()
  std::array<Key, kMaxHeldKeys> held_{};  // keyHeld()
  uint32_t heldCount_ = 0;
  Key tapKey_ = key::kUnknown;       // BR22.A: a held ActionOptions::onTap key nothing has used yet (kUnknown: none)
  ActionIndex tapAction_ = kNoAction;
  Vec2 pointer_{-1e9f, -1e9f};
  bool pointerInside_ = false;

  // T5.7: the drag session (null: none).
  struct DragState;
  std::unique_ptr<DragState> drag_;
  std::function<void(DragPayload)> dragOut_;  // T5.12
  void updateDrag(Vec2 pos, Mods mods);
  void endDrag(bool dropIt);
  void autoScrollDrag(double now);
  IRect ghostRectAt(Vec2 pos) const;
  void paintGhost(PaintContext& ctx);

  std::vector<Widget*> frameRequests_;
  std::vector<Widget*> frameWork_;
  struct Timer {
    double due;
    Widget* widget;
    uint32_t id;
  };
  std::vector<Timer> timers_;
  std::vector<Timer> timerWork_;
  size_t timerCursor_ = 0;  // the timerWork_ entry being dispatched (detachSubtree parks only the ones after it)
  uint32_t nextTimerId_ = 1;
  uint32_t inputs_ = 0;  // VS.32: InputScopes that are open
  double now_ = 0;
  bool presented_ = true;  // AQ.9
  double hiddenFrom_ = 0.0;                     // while not presented: the first beat
  double servedAt(double due) const noexcept;  // when a timer due then runs (setPresented)
  double readoutHz_ = kReadoutHzDefault;  // OP.2
  double readoutRefresh_ = 0.0;
  ReadoutGrid readoutGrid_{};

  struct Bound {
    uint64_t key;  // scope << 48 | mods << 32 | key
    ActionIndex action;
  };
  const ActionRegistry* actions_ = nullptr;
  MenuHelp menuHelp_ = nullptr;  // SW.U3
  std::function<void(std::string)> notice_;
  std::vector<Bound> bindings_;
  std::vector<ScopeRules> scopeRules_;
  static constexpr uint32_t kMaxModalScopes = 8;
  ScopeId modal_[kMaxModalScopes] = {};
  uint32_t modalCount_ = 0;
  KeyListener* keyListener_ = nullptr;  // T6.4

  Stats stats_;
  struct InputScope;
  std::vector<InputObserver*> inputObservers_;
};

}  // namespace pq::ui
