// The menu bar (T3.19, M3 review H7): File / Edit / Create / View / Options / Help, Live's structure and names, every
// item an action of the context's registry. See shell_widgets.h.

#include <algorithm>
#include <cmath>

#include "../common/paint.h"
#include "pq/ui/theme.h"
#include "pq/views/visualizer.h"
#include "shell_widgets.h"
#include "tab_strip.h"

namespace pq::views::shell {

using namespace pq::ui;

namespace {

constexpr float kTitlePad = 8.0f;  // logical px each side of a title
constexpr float kBarInset = 4.0f;  // logical px before the first title
constexpr float kTabsGap = 16.0f;  // ... between the last one and the project tabs (TB.6)

// What the Edit menu acts on: the editor holding the focus (M4 review M14: the Device view, the circuit editor and the
// project patch view too, not only the arrangement and the piano roll).
enum class EditScope : uint8_t { Arrangement, PianoRoll, Devices, Circuit, ProjectPatch };
EditScope editScope(const UiTree* tree) {
  if (!tree) return EditScope::Arrangement;
  for (const Widget* w = tree->focus(); w; w = w->parent()) {
    if (w->name() == "clip-view") return EditScope::PianoRoll;
    if (w->name() == "chain-view") return EditScope::Devices;
    if (w->name().rfind("circuit-editor", 0) == 0) return EditScope::Circuit;
    if (w->name() == "project-patch") return EditScope::ProjectPatch;
  }
  return EditScope::Arrangement;
}

}  // namespace

MenuBar::MenuBar(ViewContext& ctx) : Widget("menu-bar"), ctx_(ctx), alive_(std::make_shared<MenuBar*>(this)) {
  setHeight(Length::fixed(20));
  setKeepsFocus(true);  // the focused editor keeps the focus, so Edit knows what it acts on
  std::shared_ptr<MenuBar*> alive = alive_;
  ctx_.setViewAction("view.menuBar", [alive] {  // SW.U1: F10
    if (MenuBar* bar = *alive) (void)bar->openFromKeyboard(bar->open_ >= 0 ? bar->open_ : 0);
  });
  setLayout(LayoutKind::Custom);
  showTabs();
}

void MenuBar::showTabs() {
  if (tabs_ == nullptr && ctx_.projectTabs() != nullptr) tabs_ = &add<TabStrip>(ctx_);
}

void MenuBar::arrange(LayoutPass& pass) {
  if (tabs_ == nullptr) return;
  const IRect r = rect(), last = titleRect(kMenus - 1);
  const int32_t x = std::min(last.right() + pass.px(kTabsGap), r.right());
  pass.place(*tabs_, {x, r.y, r.right() - x, r.h});
}

// The open menu's callbacks reach the bar through alive_ (null from here on). The menu is not closed here: during the
// tree's teardown the overlay layer may already be half destroyed, and it closes (and forgets) its popups itself.
MenuBar::~MenuBar() {
  *alive_ = nullptr;
  ctx_.clearViewAction("view.menuBar");
}

IRect MenuBar::titleRect(int32_t i) const {
  if (i < 0 || i >= kMenus) return {};
  const UiTree* t = tree();
  const PaintResources* res = t ? t->resources() : nullptr;
  const UiScale s = t ? t->uiScale() : UiScale{};
  const IRect r = rect();
  int32_t x = r.x + s.px(kBarInset);
  for (int32_t k = 0; k <= i; ++k) {
    const std::string_view title = kTitles[k];
    const int32_t textW = res && res->text && res->uiFonts ? res->text->measure(res->uiFonts->body, title)
                                                           : static_cast<int32_t>(title.size()) * s.px(7);
    const int32_t w = textW + 2 * s.px(kTitlePad);
    if (k == i) return {x, r.y, w, r.h};
    x += w;
  }
  return {};
}

int32_t MenuBar::titleAt(Vec2 p) const {
  if (!rect().contains(p)) return -1;
  for (int32_t i = 0; i < kMenus; ++i)
    if (titleRect(i).contains(p)) return i;
  return -1;
}

void MenuBar::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const IRect r = rect();
  ctx.dl.addRectFilled(r.toRect(), th->surface.background);
  const ThemeFonts* f = ctx.res.uiFonts;
  if (!f) return;
  for (int32_t i = 0; i < kMenus; ++i) {
    const IRect tr = titleRect(i);
    if (intersect(tr, ctx.clip).empty()) continue;
    Rgba text = th->text.primary;
    if (i == open_) {
      ctx.dl.addRectFilled(tr.toRect(), th->selection.fill);
      text = th->selection.text;
    } else if (i == hover_) {
      ctx.dl.addRectFilled(tr.toRect(), th->control.fill);
    }
    paint::text(ctx, f->body, tr, kTitles[i], text, TextAlign::Center, 0, 0);
  }
}

bool MenuBar::onPointer(const PointerEvent& e) {
  const int32_t i = titleAt(e.pos);
  switch (e.type) {
    case PointerType::Move:
      if (i != hover_) {
        hover_ = i;
        markDirty();
      }
      return i >= 0;
    case PointerType::Down:
      if (e.button != PointerButton::Left || i < 0) return false;
      (void)open(i);
      return true;
    case PointerType::Up: return i >= 0;
    default: return false;
  }
}

Cursor MenuBar::cursorAt(Vec2 pos) const { return hover_ >= 0 ? Cursor::Pointer : Widget::cursorAt(pos); }

void MenuBar::onHoverChanged(bool hovered) {
  if (!hovered && hover_ >= 0) {
    hover_ = -1;
    markDirty();
  }
}

// While a menu is open the overlay layer receives the pointer: moving over another title switches to its menu, a click
// on the open title closes it, a click on another title opens that one; anything else dismisses as usual.
bool MenuBar::outside(const PointerEvent& e) {
  const int32_t i = titleAt(e.pos);
  if (i < 0) return false;
  if (e.type == PointerType::Move) {
    if (i != open_) (void)open(i);
    return true;
  }
  if (e.type == PointerType::Down) {
    if (i == open_) close();
    else (void)open(i);
    return true;
  }
  return false;
}

// What is being typed is an edit once the focus leaves it, and Edit names the last one: so that is done before the menu is made. Then the
// focus is where it was (Edit goes by it), or on what that was in: a field may be gone with its commit.
void MenuBar::finishTyping() {
  UiTree* t = tree();
  if (t == nullptr || t->focus() == nullptr || !t->focus()->acceptsTextInput()) return;
  std::vector<Widget*> path;  // from it up to the root
  for (Widget* w = t->focus(); w != nullptr; w = w->parent()) path.push_back(w);
  t->setFocus(nullptr);
  Widget* there = t->root();  // (no widget of the path is looked into before it is found in the tree)
  if (there != path.back()) return;
  for (size_t k = path.size() - 1; k-- > 0;) {
    size_t c = 0;
    while (c < there->childCount() && &there->child(c) != path[k]) ++c;
    if (c == there->childCount()) break;
    there = path[k];
  }
  while (there != nullptr && !t->canFocus(*there)) there = there->parent();
  t->setFocus(there);
}

Menu* MenuBar::open(int32_t i) {
  if (i < 0 || i >= kMenus) return nullptr;
  OverlayLayer* layer = OverlayLayer::of(*this);
  if (!layer) return nullptr;
  close();
  finishTyping();
  auto menu = std::make_unique<Menu>(items(i), "menu-bar-menu");
  menu->setMinWidthPx(titleRect(i).w);
  Menu* raw = menu.get();
  OverlayOptions o;
  o.anchor = titleRect(i);
  o.placement = Placement::Below;
  std::shared_ptr<MenuBar*> alive = alive_;
  o.onClosed = [alive, raw] {
    MenuBar* bar = *alive;
    if (!bar || bar->menu_ != raw) return;
    bar->menu_ = nullptr;
    bar->open_ = -1;
    bar->markDirty();
  };
  o.onOutsidePointer = [alive](const PointerEvent& ev) {
    MenuBar* bar = *alive;
    return bar && bar->outside(ev);
  };
  menu->setOnSideStep([alive, i](int32_t dir) {  // SW.U1: Left / Right to the neighbouring menu
    if (MenuBar* bar = *alive) (void)bar->openFromKeyboard((i + dir + kMenus) % kMenus);
  });
  open_ = i;
  menu_ = raw;
  layer->open(std::move(menu), std::move(o));
  raw->setHighlighted(-1);
  markDirty();
  return raw;
}

Menu* MenuBar::openFromKeyboard(int32_t i) {
  Menu* m = open(i);
  if (m != nullptr) m->highlightFirst();
  return m;
}

void MenuBar::close() {
  if (!menu_) return;
  Menu* m = menu_;
  menu_ = nullptr;
  open_ = -1;
  if (OverlayLayer* layer = OverlayLayer::of(*this)) layer->close(*m);
  markDirty();
}

std::string MenuBar::shortcut(std::string_view action) const {
  for (const Keymap::Binding& b : ctx_.keymap().bindings())
    if (b.action == action) return formatChord(b.chord);
  return {};
}

// An item that runs `action`: greyed when the action is not registered (its view is not installed) or disabled.
MenuItem MenuBar::act(std::string label, std::string action) const {
  MenuItem m;
  m.label = std::move(label);
  m.shortcut = shortcut(action);
  const ActionIndex a = ctx_.actions().find(action);
  m.enabled = a != kNoAction && ctx_.actions().enabled(a);
  m.action = std::move(action);
  return m;
}

std::vector<MenuItem> MenuBar::items(int32_t i) const {
  std::vector<MenuItem> v;
  auto check = [](MenuItem m, bool on) {
    m.checked = on;
    return m;
  };
  switch (i) {
    case 0:  // File
      v.push_back(act("New Set", "file.new"));
      v.push_back(act("Open Set\xE2\x80\xA6", "file.open"));
      v.push_back(act("Import Ableton Set\xE2\x80\xA6", "file.importAls"));  // AL.1
      if (ctx_.projectTabs() != nullptr) v.push_back(act("Close Tab", "file.closeTab"));  // TB.5
      v.push_back(MenuItem::sep());
      v.push_back(act("Save Set", "file.save"));
      v.push_back(act("Save Set As\xE2\x80\xA6", "file.saveAs"));
      v.push_back(act("Collect All and Save", "file.collectAllAndSave"));  // T5.8
      v.push_back(MenuItem::sep());
      v.push_back(act("Export Audio…", "file.exportAudio"));  // EX.2
      v.push_back(act("Export Tuning (.scl/.kbm)…", "file.exportScala"));  // VP.8: the project default tuning
      v.push_back(MenuItem::sep());
      v.push_back(act("Relink Missing Samples\xE2\x80\xA6", "file.relinkSamples"));
      break;
    case 1: {  // Edit
      // What these two take goes by the focus (the Visualizer has steps of its own), and while a menu is open the focus is in the menu:
      // an item with an action would be asked for it there, and be the document's. So whether there is something is settled here,
      // before it opens, and the action is asked again when the item was chosen: the focus is back then.
      const auto step = [this](std::string label, const char* action) {
        MenuItem m = act(std::move(label), action);
        m.action.clear();
        m.onChoose = [&ctx = ctx_, action] { (void)ctx.actions().invoke(ctx.actions().find(action)); };
        return m;
      };
      v.push_back(step(ctx_.canUndo() ? "Undo " + std::string(ctx_.undoLabel()) : std::string("Undo"), "edit.undo"));
      v.push_back(step(ctx_.canRedo() ? "Redo " + std::string(ctx_.redoLabel()) : std::string("Redo"), "edit.redo"));
      v.push_back(MenuItem::sep());
      const EditScope scope = editScope(tree());
      if (scope == EditScope::Devices) {  // the selected devices (Live's Edit menu in the Device view)
        v.push_back(act("Cut", "device.cut"));
        v.push_back(act("Copy", "device.copy"));
        v.push_back(act("Paste", "device.paste"));
        v.push_back(act("Duplicate", "device.duplicate"));
        v.push_back(act("Delete", "device.delete"));
        v.push_back(MenuItem::sep());
        v.push_back(act("Rename", "device.rename"));
        v.push_back(act("Group", "device.group"));
        v.push_back(act("Ungroup", "device.ungroup"));
        v.push_back(MenuItem::sep());
        v.push_back(act("Activate / Deactivate", "device.toggleActive"));
        break;
      }
      if (scope == EditScope::Circuit || scope == EditScope::ProjectPatch) break;  // their edits are in their canvases
      const bool roll = scope == EditScope::PianoRoll;
      const std::string pre = roll ? "pianoroll." : "arrangement.";
      v.push_back(act("Cut", pre + "cut"));
      v.push_back(act("Copy", pre + "copy"));
      v.push_back(act("Paste", pre + "paste"));
      v.push_back(act("Duplicate", pre + "duplicate"));
      v.push_back(act("Delete", pre + "delete"));
      v.push_back(MenuItem::sep());
      v.push_back(act("Select All", pre + "selectAll"));
      v.push_back(MenuItem::sep());
      if (roll) {
        v.push_back(act("Quantize", "pianoroll.quantize"));
      } else {
        v.push_back(act("Split", "arrangement.split"));
        v.push_back(act("Consolidate", "arrangement.consolidate"));
        v.push_back(MenuItem::sep());
        v.push_back(act("Insert Time", "arrangement.insertTime"));
        v.push_back(act("Duplicate Time", "arrangement.duplicateTime"));
        v.push_back(act("Delete Time", "arrangement.deleteTime"));
        v.push_back(MenuItem::sep());
        v.push_back(act("Rename", "arrangement.rename"));
        v.push_back(act("Group Tracks", "track.group"));
        v.push_back(act("Ungroup Tracks", "track.ungroup"));
      }
      v.push_back(MenuItem::sep());
      v.push_back(check(act("Draw Mode", "edit.toggleDrawMode"), ctx_.drawMode()));
      break;
    }
    case 2:  // Create
      v.push_back(act("Insert Audio Track", "track.newAudio"));
      v.push_back(act("Insert MIDI Track", "track.newMidi"));
      v.push_back(act("Insert Return Track", "track.newReturn"));
      v.push_back(MenuItem::sep());
      v.push_back(act("Insert MIDI Clip", "arrangement.insertMidiClip"));
      v.push_back(MenuItem::sep());
      // M4 review UI item 6: racks into the selected track's chain (the device menu and the browser add devices).
      v.push_back(act("Insert Instrument Rack", "device.addInstrumentRack"));
      v.push_back(act("Insert Audio Effect Rack", "device.addAudioEffectRack"));
      v.push_back(act("Insert Arpeggiator", "device.addArpeggiator"));  // AP.2: onto the MIDI track's notes link
      v.push_back(MenuItem::sep());
      v.push_back(act("New Main Tuning", "tuning.newMain"));
      break;
    case 3:  // View
      v.push_back(check(act("Full Screen", "view.toggleFullscreen"), ctx_.fullscreen()));  // FS.1
      {  // NV.2
        const ui::FloatingWindow* w = ui::FloatingWindow::current(*this);
        v.push_back(check(act("Window as Large as the App", "view.fillWindow"), w != nullptr && w->filled()));
      }
      v.push_back(MenuItem::sep());
      if (!ctx_.shelved().mixerView) v.push_back(act("Arrangement / Mixer", "view.toggleMixer"));  // SV.1 (pq/views/shelved.h)
      v.push_back(act("Circuit", "view.togglePatch"));  // T4.13
      {  // CI.1: where that shows it
        std::vector<MenuItem> modes;
        for (size_t m = 0; m < kCircuitModes; ++m) {
          if (static_cast<CircuitMode>(m) == CircuitMode::DeviceStrip && ctx_.shelved().deviceView) continue;  // SV.1
          modes.push_back(check(MenuItem::item(kCircuitModeNames[m], [c = &ctx_, m] {
                                  ViewPrefs p = c->viewPrefs();
                                  p.circuitMode = static_cast<CircuitMode>(m);
                                  c->setViewPrefs(p);
                                }),
                                ctx_.circuitMode() == static_cast<CircuitMode>(m)));
        }
        v.push_back(MenuItem::sub("Circuit Opens", std::move(modes)));
      }
      if (!ctx_.shelved().classicLayout) {  // IS.5 (shelved: there is one layout, pq/views/shelved.h)
        std::vector<MenuItem> layouts;
        for (const CircuitLayoutChoice& l : kCircuitLayoutChoices) {
          layouts.push_back(check(MenuItem::item(l.name, [c = &ctx_, to = l.layout] {
                                    ViewPrefs p = c->viewPrefs();
                                    p.circuitLayout = to;
                                    c->setViewPrefs(p);
                                  }),
                                  ctx_.viewPrefs().circuitLayout == l.layout));
          layouts.back().info = l.info;
        }
        v.push_back(MenuItem::sub("Circuit Layout", std::move(layouts)));
      }
      if (!ctx_.shelved().classicLayout) {  // CI.3: the floating circuit's mixer column, which only Classic has
        MenuItem pin = check(MenuItem::item("Keep Circuit Mixers in View", [c = &ctx_] {
                               ViewPrefs p = c->viewPrefs();
                               p.circuitPinMixers = !p.circuitPinMixers;
                               c->setViewPrefs(p);
                             }),
                             ctx_.viewPrefs().circuitPinMixers);
        pin.enabled = ctx_.circuitMode() == CircuitMode::Floating && !ctx_.viewPrefs().circuitLayout;  // (IS.5: only Classic has the column)
        v.push_back(std::move(pin));
      }
      v.push_back(act("Track Circuit", "view.trackCircuit"));  // T5.x-circuit-chain
      v.push_back(check(act("Detail View", "view.toggleDetail"), ctx_.detailVisible()));
      if (!ctx_.shelved().deviceView) v.push_back(act("Clip / Device View", "view.toggleClipDevice"));  // SV.1
      v.push_back(check(act("Clip Editor Window", "view.toggleClipWindow"), ctx_.clipWindowShown()));  // ZW.6
      v.push_back(check(act("Browser", "view.toggleBrowser"), ctx_.browserVisible()));  // T5.10
      v.push_back(check(act("Tunings", "view.toggleTunings"), ctx_.tuningsVisible()));
      v.push_back(act("MOS Wheel", "tuning.openMosWheel"));
      v.push_back(act("Groove Window", "arrangement.openGroove"));  // GU2.1
      v.push_back(check(act("Visualizer", "view.toggleVisualizer"), visualizerOpen(*this)));  // VS.1
      if (!ctx_.shelved().deviceView) v.push_back(act("Cables: Show / Fade / Hide", "view.cycleCables"));  // T4.7: the Device view's
      v.push_back(MenuItem::sep());
      v.push_back(act("Zoom In", "arrangement.zoomIn"));
      v.push_back(act("Zoom Out", "arrangement.zoomOut"));
      v.push_back(act("Zoom to Selection", "arrangement.zoomToSelection"));
      v.push_back(act("Zoom Back", "arrangement.zoomBack"));
      v.push_back(MenuItem::sep());
      v.push_back(check(act("Follow", "view.toggleFollow"), ctx_.follow()));
      v.push_back(act("Automation Mode", "arrangement.toggleAutomationMode"));
      v.push_back(act("Keep Groove Lines Visible", "arrangement.toggleGrooveMode"));  // GR.14
      break;
    case 4:  // Options
      v.push_back(act("Narrow Grid", "grid.narrow"));
      v.push_back(act("Widen Grid", "grid.widen"));
      v.push_back(check(act("Triplet Grid", "grid.toggleTriplet"), ctx_.grid().tuplet == 3));
      v.push_back(check(act("Snap to Grid", "grid.toggleSnap"), ctx_.grid().snap));
      v.push_back(check(act("Fixed Grid", "grid.toggleFixed"), ctx_.grid().mode == GridMode::Fixed));
      v.push_back(MenuItem::sep());
      v.push_back(act("Preferences\xE2\x80\xA6", "app.preferences"));
      // Loose .pqp files (the patch language's own: the stdlib's functions) are a developer's tool (GU.11: a block of the
      // project has no patch text).
      v.push_back(MenuItem::sep());
      v.push_back(MenuItem::sub("Developer", {act("Open Patch File in Circuit View\xE2\x80\xA6", "view.openPatch")}));  // T4.2
      break;
    case 5: {  // Help
      v.push_back(act("Hotkeys", "view.hotkeys"));  // HK.1
      v.push_back(MenuItem::sep());
      ViewContext* c = &ctx_;
      v.push_back(MenuItem::item("About pqdaw", [c] {
        c->setStatus("pqdaw \xC2\xB7 a performance-first microtonal DAW (development build)");
      }));
      break;
    }
    default: break;
  }
  return v;
}

}  // namespace pq::views::shell
