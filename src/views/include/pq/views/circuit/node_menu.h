#pragma once

// The node menu (TX.node-menu, SPEC §15 2026-11-02 "cables and the node menu"): Tab in the project patch view and in the
// circuit editor, a cable dropped on empty space, Tab over a cable. A dark panel at the pointer, keyboard first:
//
//   search box   at the top, focused: typing goes straight in (fuzzy over names, aliases and descriptions; every
//                space-separated term must match). Text that names no catalog entry but parses as a patch-language node
//                spec (`tanh`, `0.5`, `440Hz`, `* 2`, `param cutoff = 1kHz`) is offered first as "Place …" (Enter).
//   tabs         down the left: All, Atoms, Meta modules, Instruments, Audio effects, MIDI effects, Visualisers, User
//                library, Recent (Tab / Shift+Tab cycle them; a click picks one)
//   list         the matches grouped by category (headers), compatible entries first (a cable's menu: nodes with an
//                input / an output), the rest dimmed after them; Up / Down / PageUp / PageDown / Home / End move the
//                highlight, the wheel scrolls, hovering highlights, a click or Enter places, Esc closes
//   preview      the highlighted entry: name, kind chip, "N params, M in", description, its ports, PARAMETERS in two
//                columns (name, default)
//
// The menu only chooses: what a choice places is the opener's (onPick / onSpec). Painted in the theme's menu and text
// tokens, no widget per row. CPU: the catalog is shared (built once per library and index snapshot); a keystroke
// re-runs the search (one pass, ≈ 300 entries) and repaints the menu only; no timers, no frames while open and idle.
// UI thread only.

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/views/circuit/node_catalog.h"

namespace pq::views::circuit {

struct NodeMenuOptions {
  std::shared_ptr<const NodeCatalog> catalog;
  NodeFilter filter = NodeFilter::None;
  std::string title;  // shown left of the search box ("Add", "Connect Out →", "Insert on cable"); "" = "Add node"
  // TM.1: the tab it opens on (Modules; All when Modules has nothing `filter` can connect). Until a tab is picked
  // (a click, Tab / Shift+Tab, setTab), a query searches All and lights it; clearing the query returns to this tab.
  NodeTab tab = NodeTab::MetaModules;
  std::vector<graph::SubcircuitRef> callees;  // the circuit editor: its file's patches (typed specs may call them)
  std::function<void(const NodeEntry& e)> onPick;       // a catalog entry chosen (the menu then closes)
  std::function<void(const std::string& spec)> onSpec;  // a typed spec chosen
  // CB.2 (user 2026-12-09: "typing in 'zX' in tab menu while hovering over a cable should give you the option to just
  // append a z-x delay to that cable"): a query the OPENER understands (the project patch view: `z5` — a Math module
  // delaying 5 samples). `typed` answers a query with what it would place (nullopt: nothing); it is then offered as
  // the first row — unless an entry's name is exactly the query (TM.1: an exact name ranks first) — and choosing it
  // calls onTyped with the query.
  struct TypedOffer {
    std::string label;        // the row ("Delay z^-5 (5 samples)")
    std::string chip;         // its kind, right in the row ("DELAY")
    std::string description;  // the preview's text
  };
  std::function<std::optional<TypedOffer>(const std::string& query)> typed;
  std::function<void(const std::string& query)> onTyped;
  std::function<void()> onClosed;                       // closed for any reason (after onPick / onSpec)
};

class NodeMenu : public ui::Control {
public:
  explicit NodeMenu(NodeMenuOptions options);

  // ---- state (tests) ----
  const std::string& query() const noexcept { return buf_.text(); }
  void setQuery(std::string q);
  NodeTab tab() const noexcept { return tab_; }
  void setTab(NodeTab t);
  struct Row {
    enum class Kind : uint8_t { Header, Entry, Spec, Typed, Sample };  // (Typed: NodeMenuOptions::typed's offer)
    Kind kind = Kind::Entry;
    uint32_t entry = 0;     // Entry: index into the catalog; Sample (AQ.13): into the library's index
    NodeCategory category = NodeCategory::Atoms;  // Header
    bool compatible = true;
  };
  const std::vector<Row>& rows() const noexcept { return rows_; }
  int32_t highlighted() const noexcept { return hi_; }  // a row index (never a header), −1 none
  void setHighlighted(int32_t row);
  const NodeEntry* highlightedEntry() const;
  // What an Entry or a Sample row places (a sample's is made when first asked for; valid until the next search), else null.
  const NodeEntry* entryOf(const Row& row) const;
  uint32_t sampleTotal() const noexcept { return sampleTotal_; }  // Samples tab: how many match (rows: kMaxSampleHits at most)
  size_t sampleEntriesMade() const noexcept { return shownSamples_.size(); }
  bool specOffered() const noexcept { return specValid_; }
  // CB.2: the opener's offer for the query (NodeMenuOptions::typed), when it is shown.
  const NodeMenuOptions::TypedOffer* typedOffer() const noexcept { return typed_ ? &*typed_ : nullptr; }
  const NodeCatalog& catalog() const noexcept { return *opt_.catalog; }
  // Places the highlighted row (as Enter does). False: nothing highlighted.
  bool choose();
  // Device-px rects from the last layout: a tab, a list row (scrolled; empty when not visible), the preview pane.
  ui::IRect tabRect(NodeTab t) const noexcept;
  ui::IRect rowRect(int32_t row) const noexcept;
  ui::IRect previewRect() const noexcept;

  static constexpr float kWidth = 740.0f, kHeight = 452.0f;  // logical px (at most the window less a margin)
  // TX.node-menu-fix1: it opens with a fade and a slight growth from the pointer's corner over kOpenSeconds (frames
  // only then). finishOpening(): shown at once (scenes, goldens).
  static constexpr double kOpenSeconds = 0.12;
  static constexpr float kPointerGap = 12.0f;  // logical px between the pointer and the menu's corner
  void finishOpening() noexcept;
  float openProgress() const noexcept;  // 0 … 1

  ui::ISize contentExtent(ui::ISize viewport) const override;
  void paint(ui::PaintContext& ctx) override;
  void onFrame(double now) override;
  bool onPointer(const ui::PointerEvent& e) override;
  bool onKey(const ui::KeyEvent& e) override;
  bool onText(const ui::TextEvent& e) override;
  ui::InfoText info() const override;

private:
  struct Metrics {
    int32_t pad, header, tabsW, tabH, rowH, headH, listW;
  };
  Metrics metrics() const noexcept;
  ui::IRect listRect() const noexcept;
  int32_t rowTop(int32_t row) const noexcept;  // offset of a row from the list's content top (device px)
  int32_t contentHeight() const noexcept;
  void refresh();     // search again (query or tab changed)
  void ensureVisible(int32_t row);
  int32_t step(int32_t from, int32_t dir) const noexcept;
  int32_t rowAt(ui::Vec2 p) const noexcept;
  void close();
  void paintMenu(ui::PaintContext& ctx);
  void paintPreview(ui::PaintContext& ctx, const ui::IRect& r);

  NodeMenuOptions opt_;
  ui::TextBuffer buf_;
  NodeTab tab_ = NodeTab::MetaModules;
  NodeTab openTab_ = NodeTab::MetaModules;  // TM.1: the tab it opened on
  bool tabPicked_ = false;                   // a tab was picked: queries stay in it
  std::vector<Row> rows_;
  std::shared_ptr<const NodeSamples> samples_;  // AQ.13: the catalog's, held while the menu is open
  mutable std::unordered_map<uint32_t, NodeEntry> shownSamples_;  // the samples' entries made since the last search
  uint32_t sampleTotal_ = 0;
  int32_t hi_ = -1;
  int32_t scroll_ = 0;  // device px
  bool specValid_ = false;
  std::optional<NodeMenuOptions::TypedOffer> typed_;  // CB.2
  bool closing_ = false;
  double openAt_ = -1.0;  // the open animation's start (−1: not yet, −2: done)
};

// Opens the menu in `from`'s tree's overlay layer, focused: its top-left kPointerGap right of and below device point
// `at` (its top-right left of it when there is no room on the right; always inside the window). Null when there is no
// overlay layer.
NodeMenu* openNodeMenu(ui::Widget& from, ui::Vec2 at, NodeMenuOptions options);

}  // namespace pq::views::circuit
