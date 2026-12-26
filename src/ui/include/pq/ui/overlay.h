#pragma once

// Overlays (T3.2): menus (context menus, dropdown lists, nested submenus with keyboard navigation), anchored
// popovers with click-outside dismiss, and hover tooltips. They live in an OverlayLayer: a Custom-layout widget
// that must be the *last* child of the root (so it paints and hit-tests on top) and fills it:
//
//   auto& root = tree.emplaceRoot<Widget>();           // Stack layout (the default)
//   root.add<MainLayout>(...);                          // the app
//   auto& overlays = root.add<OverlayLayer>("overlay"); // last
//
// The layer is hittable only while a dismissable popup is open: then a press outside every popup closes them
// (and is consumed), like Live's menus. Popups are owned by the layer while open; closing one also closes every
// popup opened after it (its submenus). Closed popups are destroyed at the next frame, so a menu item's
// callback may close its own menu.
//
// Keyboard: a popup that takes focus gets it on open and gives it back on close. Menus: Up/Down/Home/End move
// the highlight (skipping separators and disabled items), Right / Enter on a submenu item opens it, Left / Esc
// closes a submenu, Esc closes the root menu, Enter / Space choose. Popovers: Esc dismisses.
//
// UI thread only.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/ui/controls.h"
#include "pq/ui/widget.h"

namespace pq::ui {

class Menu;

enum class Placement : uint8_t {
  Below,    // under the anchor, left-aligned (flips above when there is no room)
  Right,    // to the right of the anchor, top-aligned (submenus; flips to the left)
  AtPoint,  // top-left at anchor.x, anchor.y (context menus; shifted to stay inside)
  Free,     // top-left at anchor.x, anchor.y, clamped inside, never flipped (floating windows, KB.help2)
};

struct OverlayOptions {
  IRect anchor{};  // device px
  Placement placement = Placement::Below;
  bool dismissOnOutsideClick = true;
  bool takeFocus = true;            // focus the popup on open, restore the previous focus on close
  // T6.x-fix-ui (L17): when set, the popup is placed inside this widget's rect on each axis where it fits there (a
  // panel kept off the control bar and the status bar); on an axis where it doesn't, inside the whole layer. The
  // widget must outlive the popup (a shell region).
  const Widget* within = nullptr;
  // PR.1: an independent popup (a floating window) is never closed along with a popup opened before it: several stay
  // open and close one by one. Set by FloatingWindow::floatingOptions.
  // BR22.A: the stacking of the independent popups (the windows): a new one opens on top of the others, and a press
  // anywhere in one raises it (`raise`). Every other popup (menus, popovers, dialogs) is always above all windows.
  bool independent = false;
  std::function<void()> onClosed;   // called once when the popup closes, for any reason
  // Pointer moves and presses outside every popup while this one is open (T3.19: a menu bar switches menus as the
  // pointer moves over its titles, and a press on its own title closes the menu instead of reopening it). Return true
  // to consume a press: the outside-click dismiss is then skipped. Newest popup first. MX.24: also the wheel and
  // releases outside (true consumes them: a popup that lets the canvas under it pan and zoom).
  std::function<bool(const PointerEvent&)> onOutsidePointer;
};

class OverlayLayer : public Widget, private TreeObserver {
public:
  explicit OverlayLayer(std::string name = "overlay");
  ~OverlayLayer() override;

  // Opens `popup` (size: popup->contentExtent(viewport), i.e. its Fixed lengths × scale unless it overrides
  // that, as Menu does). Returns the popup.
  Widget& open(std::unique_ptr<Widget> popup, OverlayOptions options);
  // Closes `popup` and every popup opened after it except the independent ones. No-op if it is not open.
  void close(Widget& popup);
  // Re-places an open popup (a movable panel dragged by its title, T3.x-fix-look). False when it is not open here.
  bool move(Widget& popup, const IRect& anchor, Placement placement);
  // BR22.A: puts an open window (OverlayOptions::independent) on top of the other windows, as a press in it does (for an
  // owner that shows something in a window already open). No-op for any other popup.
  void raise(Widget& popup);
  void closeAll();
  bool isOpen(const Widget& popup) const noexcept;
  // SW.B2: closes the newest open popup that a press outside would dismiss (a menu or popover, not a floating window or a
  // modeless panel); false when there is none. UiTree runs it for an Esc nothing else took (the focus had left the
  // popup: a view toggle or a click in a panel the popup lets through took it).
  bool dismissTop();
  // SW.B2: the options `popup` was opened with (null: not open here).
  const OverlayOptions* optionsOf(const Widget& popup) const noexcept;
  size_t openCount() const noexcept { return entries_.size(); }
  Widget* top() const noexcept { return entries_.empty() ? nullptr : entries_.back().popup; }
  Widget* popup(size_t i) const noexcept { return entries_[i].popup; }  // bottom to top

  // The layer of `w`'s tree: the last child of the root, if it is an OverlayLayer.
  static OverlayLayer* of(const Widget& w) noexcept;
  // TX.panel-faces: `r` (a rect of w's tree) as an anchor in the layer's tree: itself, or for a tree drawn inside
  // another tree's widget (UiTree::host) where that host shows it.
  static IRect anchorRect(const Widget& w, const IRect& r) noexcept;
  // `base`, or `base-2`, `base-3`, … if a popup of that name is open (sibling names must be unique).
  std::string uniqueName(std::string_view base) const;

  // Tooltips: shown `delay` s after the pointer comes to rest on a widget with Widget::tooltip() text,
  // hidden on hover change or any press. Default 0.6 s. The text may hold several lines ('\n').
  void setTooltipDelay(double seconds) noexcept { tooltipDelay_ = seconds; }
  double tooltipDelay() const noexcept { return tooltipDelay_; }
  bool tooltipVisible() const noexcept { return tooltip_ != nullptr; }
  // Shows a tooltip now: text at device position p (galleries, tests; T4.15: a widget that shows tooltips for parts
  // of itself, as the circuit canvas does for its nodes, after its own tooltipDelay() rest).
  void showTooltip(std::string_view text, Vec2 p);
  // BR21.D: shows a tooltip now ABOVE `anchor` (device px), centred on it (below it where there is no room above): a
  // warning mark's reason, popped over the mark.
  void showTooltipAbove(std::string_view text, IRect anchor);
  void hideTooltip();
  // The text of the tooltip shown now ("" when none; tests).
  std::string_view tooltipText() const noexcept { return tooltip_ != nullptr ? std::string_view(tooltipText_) : std::string_view(); }

  bool covers() const noexcept override { return false; }  // PL.1

  void arrange(LayoutPass& pass) override;
  bool onPointer(const PointerEvent& e) override;
  void onFrame(double now) override;
  void onTimer(uint32_t id) override;

private:
  void onHoverChanged(Widget* hovered) override;
  void onPointerDown(Vec2 pos) override;
  void updateHittable() noexcept;
  void observe();
  struct Entry {
    Widget* popup;
    OverlayOptions options;
    Widget* restoreFocus;
    uint64_t opened;  // the order they were opened in (a popup closes those opened after it)
  };
  size_t firstAboveWindows() const noexcept;  // index of the first popup that is not a window (none: entries_.size())
  // Bottom to top: the windows, then the other popups. Entry i's popup is child i.
  std::vector<Entry> entries_;
  uint64_t opened_ = 0;
  std::vector<std::unique_ptr<Widget>> graveyard_;  // closed popups, destroyed at the next frame
  UiTree* observing_ = nullptr;
  Widget* tooltip_ = nullptr;      // the tooltip popup (a child, not an entry)
  Widget* tooltipFor_ = nullptr;   // widget whose tooltip is pending/shown
  uint32_t tooltipTimer_ = 0;
  double tooltipDelay_ = 0.6;
  Vec2 tooltipPos_{0, 0};
  std::optional<IRect> tooltipAbove_;  // BR21.D: placed above this rect (else at tooltipPos_)
  std::string tooltipText_;
};

// --- menus ----------------------------------------------------------------------------------------------
struct MenuItem {
  std::string label;
  std::string shortcut;              // shown right-aligned (e.g. "Ctrl+D"); display only
  std::string action;                // action id run through the tree's ActionRegistry when chosen; a
                                     // disabled action greys the item
  std::function<void()> onChoose;    // called when chosen (after `action`)
  std::vector<MenuItem> submenu;     // non-empty: a submenu item (an arrow; choosing opens it)
  bool enabled = true;
  bool checked = false;
  bool separator = false;
  Rgba swatch = 0;                   // TU.3: a colour dot in the gutter (alpha 0: none), e.g. a tuning's colour
  // WT.7: what a RIGHT-click on the item offers (e.g. "Delete"): a child menu at the pointer, the menu staying open
  // under it; choosing one runs it and closes the whole chain. Empty: a right-click chooses the item, as a left one.
  std::vector<MenuItem> context;
  // SW.U3: what the item does, in a line, for the info view while it is highlighted (Menu::info). Empty: the tree's
  // MenuHelp for its label, else the help of the submenu item that opened its menu (a list of names under "Route to"
  // says what choosing one does).
  std::string info;
  // VS.42: a small picture before the label, painted into the box it is given with the label's ink. (With one item that has one, all
  // labels stand behind that place.)
  std::function<void(PaintContext&, const IRect&, Rgba)> icon;

  static MenuItem item(std::string label, std::function<void()> onChoose = {}, std::string shortcut = {});
  static MenuItem sub(std::string label, std::vector<MenuItem> items);
  static MenuItem sep();
};

// A menu popup. Paints its items itself (no widget per item). Size from the items' text measured with the
// tree's resources at open (UiTree::setResources), else an estimate.
// BR.Q type to jump: printable keys typed into the menu with key focus (a submenu: that one) collect in a short buffer
// and the highlight moves to the first selectable item whose label matches it, ASCII case-insensitive — a label that
// STARTS with the buffer first, else one with a WORD starting with it, else one CONTAINING it. A key that would leave
// no match is dropped (the buffer stays what still matches). Backspace removes one character; kTypeReset seconds
// without a key, a highlight moved another way (arrows, pointer) or a choice empty it. The matched part of the
// highlighted label is underlined. Space is typed text once the buffer is non-empty (else it chooses, as Enter).
class Menu : public Control {
public:
  explicit Menu(std::vector<MenuItem> items, std::string name = "menu");
  const std::vector<MenuItem>& items() const noexcept { return items_; }
  int32_t highlighted() const noexcept { return hi_; }
  void setHighlighted(int32_t i);
  // SW.U3: item i's help line (MenuItem::info, else the tree's MenuHelp for its label, else the help of the parent's
  // item that opened this submenu); "" for a separator or none.
  std::string_view helpFor(int32_t i) const noexcept;
  // The highlighted item: its label and help line (with its shortcut); no item: the menu's own (Control::info).
  InfoText info() const override;
  // Opens the highlighted item's submenu (when it has one) and moves focus there. Returns it.
  Menu* openSubmenu();
  // WT.7: item i's context items (MenuItem::context) as a child menu at device point `at` (null: it has none).
  Menu* openContext(int32_t i, Vec2 at);
  void closeSubmenu();
  Menu* submenu() const noexcept { return child_; }
  Menu* parentMenu() const noexcept { return parent_; }
  // Chooses item i (runs it and closes the whole menu chain); a submenu item opens instead.
  void choose(int32_t i);
  // Device-px rect of item i inside the menu (from the last layout).
  IRect itemRect(int32_t i) const noexcept;
  int32_t scroll() const noexcept { return scroll_; }  // SW.6: device px the items are scrolled up by
  bool scrollable() const noexcept { return maxScroll() > 0; }
  bool selectable(int32_t i) const noexcept;
  static constexpr double kTypeReset = 1.0;
  std::string_view typed() const noexcept { return typed_; }  // the type-to-jump buffer (lower case)
  // At least this wide (device px), e.g. a dropdown's width.
  void setMinWidthPx(int32_t w);
  // SW.U1 (keyboard parity): what Left does in this top menu and Right on an item without a submenu (in it or in any of
  // its submenus): dir -1 / +1. A menu bar opens the neighbouring menu; unset, the keys do nothing there.
  void setOnSideStep(std::function<void(int32_t dir)> fn) { sideStep_ = std::move(fn); }
  // PS.1: called when a key (Up, Down, Home, End) moved the highlight, with the item: a list whose entries are tried as it is
  // walked (the pointer over an item and a typed name only highlight).
  void setOnKeyStep(std::function<void(int32_t item)> fn) { keyStep_ = std::move(fn); }
  // PS.1: the item chosen (set before the menu closes: an OverlayOptions::onClosed can ask), -1: none (Esc, a press outside).
  int32_t chosen() const noexcept { return chosen_; }
  // SW.U1: highlights the first selectable item (what Home does).
  void highlightFirst() { setHighlighted(step(-1, +1)); }

  ISize contentExtent(ISize viewport) const override;
  void paint(PaintContext& ctx) override;
  bool onPointer(const PointerEvent& e) override;
  bool onKey(const KeyEvent& e) override;
  void onTimer(uint32_t id) override;
  void arrange(LayoutPass& pass) override;

private:
  int32_t itemAt(Vec2 p) const noexcept;
  int32_t step(int32_t from, int32_t dir) const noexcept;
  Menu* root() noexcept;
  int32_t itemHeight(int32_t i) const noexcept;  // device px
  // SW.6 (SW-A-32): item i's top from the content's top (device px; offsets_[n]: the items' total), kept per scale
  // (was a sum over the items before i, per item, per paint and pointer move).
  const std::vector<int32_t>& offsets() const noexcept;
  // SW.6: a menu taller than the window (placed at most the window's height) scrolls: wheel, and the highlight kept in
  // view (arrow keys). Device px from the top.
  int32_t maxScroll() const noexcept;
  void setScroll(int32_t px);
  void reveal(int32_t i);
  // Type to jump: where `typed` matches item i's label (npos: nowhere) and the match's rank (0 prefix, 1 word, 2 inside).
  static size_t matchAt(std::string_view label, std::string_view typed, int32_t& rank) noexcept;
  int32_t firstMatch(std::string_view typed) const noexcept;
  bool typeChar(char c);
  bool keyMove(int32_t to);
  void clearTyped();
  void armTypeReset();
  std::vector<MenuItem> items_;
  std::string typed_;
  uint32_t typeTimer_ = 0;
  mutable std::vector<int32_t> offsets_;
  mutable float offsetsScale_ = 0.0f;
  mutable int32_t offsetsItem_ = 0;  // (the theme's item height they were summed with)
  int32_t scroll_ = 0;
  int32_t hi_ = -1;
  Menu* parent_ = nullptr;
  Menu* child_ = nullptr;
  uint32_t openTimer_ = 0;
  int32_t pendingOpen_ = -1;
  int32_t minWidth_ = 0;
  std::function<void(int32_t)> sideStep_;  // SW.U1
  std::function<void(int32_t)> keyStep_;   // PS.1
  int32_t chosen_ = -1;
  mutable std::string infoBody_;            // SW.U3: info()'s body (help + shortcut)
};

// Opens a context menu at device position `at` in `from`'s overlay layer (nullptr when there is none).
Menu* openContextMenu(Widget& from, Vec2 at, std::vector<MenuItem> items);

// --- popover --------------------------------------------------------------------------------------------
// An anchored panel holding arbitrary child widgets (Column layout, padded). Give it a Fixed width and height;
// open it with OverlayLayer::open(..., {anchor, Placement::Below}). Esc or a press outside dismisses it.
class Popover : public Control {
public:
  explicit Popover(std::string name = "popover");
  void paint(PaintContext& ctx) override;
  bool onKey(const KeyEvent& e) override;
  bool onPointer(const PointerEvent& e) override;  // presses inside are consumed (never reach the layer)
};

// --- floating window ------------------------------------------------------------------------------------
// KB.help2: a movable, resizable window over the app, in the overlay layer, while the app under it works as if it
// were not there. Open it with floatingOptions(): no dismiss on an outside press, no focus taken, Placement::Free; so
// presses and keys outside it reach what is under them (menus opened later go over it). A press inside focuses it;
// with the focus, Esc closes it (Popover).
//   title bar   its title and × (closes); dragging the title moves the window, kept wholly inside the layer.
//   edges       a press within kEdge of an edge resizes from that edge, near a corner (kGrip) from the corner (the
//               bottom-right one has a grip); at least the minimum size, inside the layer.
//   filled      NV.2: as large as the layer, over the other windows (setFilled, a double click on the title bar; the app's key
//               asks current()); again: where it was, as large as it was. It is no place of the window's: geometry()
//               stays, onGeometry does not run, a window opened again is not filled.
// Place and size are logical px (top-left from the layer's top-left), the owner's view state: `onGeometry` runs at
// the end of each move / resize. The layer keeps the window on screen when it shrinks (Placement::Free clamps the
// place, the size is capped at the layer's). Subclasses lay out their content in arrangeBody (under the title bar).
// CPU: nothing runs while idle; a drag re-places one popup per move.
class FloatingWindow : public Popover {
public:
  static constexpr float kTitleH = 26.0f, kEdge = 5.0f, kGrip = 14.0f;  // logical px
  struct Geometry {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;  // logical px
    bool operator==(const Geometry&) const = default;
  };

  FloatingWindow(std::string name, std::string title, float minW, float minH);
  const std::string& title() const noexcept { return title_; }
  void setTitle(std::string t);
  float minWidth() const noexcept { return minW_; }
  float minHeight() const noexcept { return minH_; }
  void setMinHeight(float h) noexcept { minH_ = h; }  // (a window whose content comes and goes; then setGeometry)
  // The place and size asked for (logical px; shown clamped to the layer). setGeometry re-places the window (no
  // onGeometry); at the end of a gesture the geometry is what is shown.
  const Geometry& geometry() const noexcept { return geo_; }
  void setGeometry(const Geometry& g);
  std::function<void(FloatingWindow&)> onGeometry;
  bool filled() const noexcept { return filled_; }
  void setFilled(bool on);
  // The window of `from`'s tree that was used last: the one with the focus in it, else the topmost (nullptr: none is open).
  static FloatingWindow* current(const Widget& from) noexcept;
  // Options that open it at `g` as a floating window (`scale`: the tree's).
  static OverlayOptions floatingOptions(const Geometry& g, float scale);
  // The × button; the content area under the title bar (device px, from the last layout).
  Button& closeButton() const noexcept { return *close_; }
  IRect body() const noexcept;
  bool moving() const noexcept { return drag_ == kMove; }
  bool resizing() const noexcept { return drag_ != 0 && drag_ != kMove; }

  ISize contentExtent(ISize viewport) const override;
  void arrange(LayoutPass& pass) final;
  void paint(PaintContext& ctx) override;
  void paintOver(PaintContext& ctx) override;  // the bottom-right grip
  bool hides(const IRect& part) const noexcept final;  // all of it but the rounded corners
  bool hitsOver(Vec2 p) const noexcept override;  // BR22.H: the grip's dots, drawn over the content's corner
  bool onPointer(const PointerEvent& e) override;
  void onFocusWithin(bool within) override;  // its title bar shows it
  void onCaptureLost() override;
  Cursor cursorAt(Vec2 p) const override;

protected:
  // Place the content inside `body` (device px).
  virtual void arrangeBody(LayoutPass& /*pass*/, const IRect& /*body*/) {}

private:
  enum : uint8_t { kLeft = 1, kRight = 2, kTop = 4, kBottom = 8, kMove = 16 };
  uint8_t zoneAt(Vec2 p) const noexcept;
  void place(const IRect& device);  // re-places in the layer (device px) and keeps geo_ in logical px
  std::string title_;
  float minW_, minH_;
  Geometry geo_;
  bool filled_ = false;
  Button* close_ = nullptr;
  uint8_t drag_ = 0;
  Vec2 press_{0.0f, 0.0f};
  IRect pressRect_{};
};

}  // namespace pq::ui
