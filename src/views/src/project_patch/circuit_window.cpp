// CW.1: the floating circuit window (pq/views/project_patch/circuit_window.h).

#include "pq/views/project_patch/circuit_window.h"

#include <algorithm>
#include <utility>

#include "path_bar.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/shell/tethers.h"

namespace pq::views {

using namespace pq::ui;
using project_patch::ProjectPatchView;

namespace {

// Holds the shell's CircuitWindows in the patch slot (invisible).
class CircuitWindowsHost : public Widget {
public:
  CircuitWindowsHost(Shell& shell, ProjectPatchView& view) : Widget("circuit-windows"), windows(std::make_unique<CircuitWindows>(shell, view)) {
    setVisible(false);
    setHittable(false);
  }
  std::unique_ptr<CircuitWindows> windows;
};

bool shownInTree(const Widget& w) noexcept {
  if (w.tree() == nullptr) return false;
  for (const Widget* p = &w; p != nullptr; p = p->parent())
    if (!p->visible()) return false;
  return true;
}

int32_t rowOf(const ArrangementView& arr, doc::TrackId t) noexcept {
  const auto rows = arr.rows();
  for (size_t i = 0; i < rows.size(); ++i)
    if (rows[i].id == t) return static_cast<int32_t>(i);
  return -1;
}

}  // namespace

// --- CircuitWindow ---------------------------------------------------------------------------------------------------

CircuitWindow::CircuitWindow(ProjectPatchView& view) : FloatingWindow("circuit-window", "Circuit", kMinW, kMinH), view_(view) {
  closeButton().setTooltip("Close the circuit window (the circuit view's toggle closes it too)");
  if (!view.context().shelved().classicLayout) layouts_ = &add<project_patch::LayoutSwitch>(view.context());  // IS.5
}

// Esc in the canvas is the canvas's; with the focus on the window itself it closes it.
bool CircuitWindow::onKey(const KeyEvent& e) {
  if (e.down && e.key == key::kEscape && tree() && tree()->focus() && (tree()->focus() == &view_ || view_.isAncestorOf(*tree()->focus())))
    return false;
  return FloatingWindow::onKey(e);
}

InfoText CircuitWindow::info() const {
  const std::string layouts = layouts_ != nullptr ? "Classic and Islands in the title are two ways to lay it out. " : "";
  if (view_.wholeSong())  // IS.5
    return {"Circuit Window", "The circuit of the whole song in a window beside the arrangement (Preferences \xE2\x86\x92 Display \xE2\x86\x92 "
                              "Circuit: Floating). Click a group or a track to go to it, or select it in the arrangement; Q or Zoom out "
                              "goes one layer out, F to the whole song, Shift+F makes the window as large as the app. " + layouts +
                              "Drag the title to move it, an edge or corner to resize it; \xC3\x97 closes it."};
  return {"Circuit Window", "The circuit of the selected tracks in a window beside the arrangement (Preferences \xE2\x86\x92 Display \xE2\x86\x92 "
                            "Circuit: Floating); it works as the circuit view in place. Select a track in the "
                            "arrangement to see it here, Ctrl+click for several; with none selected the whole project is here. "
                            + layouts + "Drag the "
                            "title to move it, an edge or corner to resize it; \xC3\x97 closes it."};
}

void CircuitWindow::arrangeBody(LayoutPass& pass, const IRect& body) {
  const int32_t e = pass.px(kEdge);
  if (layouts_ != nullptr) {  // IS.5: in the title bar, beside the ×
    using project_patch::LayoutSwitch;
    const IRect x = closeButton().rect();
    const int32_t w = pass.px(LayoutSwitch::kWidth), h = std::min(pass.px(LayoutSwitch::kHeight), std::max(0, body.y - rect().y - 2));
    pass.place(*layouts_, {x.x - pass.px(10.0f) - w, x.y + (x.h - h) / 2, w, h});
  }
  if (view_.parent() == this) pass.place(view_, {body.x + e, body.y, std::max(0, body.w - 2 * e), std::max(0, body.h - e)});
}

// --- CircuitWindows --------------------------------------------------------------------------------------------------

CircuitWindows::CircuitWindows(Shell& shell, ProjectPatchView& view)
    : tree_(shell.tree()), overlay_(shell.overlay()), ctx_(shell.context()), view_(view), trackArea_(shell.slot(ShellSlot::TrackArea)) {
  floating_ = ctx_.circuitMode() == CircuitMode::Floating;
  view_.setHome(&shell.slot(ShellSlot::Patch));
  view_.floats = [c = &ctx_] { return c->circuitMode() == CircuitMode::Floating; };
  // (The slot holds the view and this: with the tree the view goes first, so ~CircuitWindows must not reach for it, and
  // what the view keeps of this asks alive_.)
  view_.placeFloating = [this, life = std::weak_ptr<bool>(alive_)](bool on) {
    if (const auto a = life.lock(); a && *a) place(on);
  };
  // Shared selection: a block selected in the window selects its track in the arrangement (after what the view does).
  auto prev = std::move(view_.canvas().onSelectionChanged);
  view_.canvas().onSelectionChanged = [this, prev = std::move(prev), life = std::weak_ptr<bool>(alive_)] {
    if (prev) prev();
    if (const auto a = life.lock(); a && *a) selectionChanged();
  };
  viewSub_ = ctx_.observe([this, track = ctx_.selectedTrack()](uint32_t bits) mutable {
    // VS.33: also told when more tracks are selected beside the first: that frames nothing again.
    if ((bits & view_change::kSelection) != 0 && std::exchange(track, ctx_.selectedTrack()) == ctx_.selectedTrack()) bits &= ~view_change::kSelection;
    onView(bits);
  });
  // The tether: from the window to the selected track's lane in the arrangement.
  TetherLayer& layer = tetherLayer(shell);
  layer.addSource([this, life = std::weak_ptr<bool>(alive_)](std::vector<TetherLayer::Spec>& out) {
    const auto a = life.lock();
    if (!a || !*a || window_ == nullptr) return;
    ArrangementView* arr = arrangement();
    if (arr == nullptr || !shownInTree(*arr)) return;
    const int32_t row = rowOf(*arr, ctx_.selectedTrack());
    if (row < 0) return;
    const IRect r = arr->rowLaneRect(row);
    if (r.w <= 0 || r.h <= 0) return;
    out.push_back({window_->rect().toRect(), r.toRect(), arr->lanesViewport().toRect(), reinterpret_cast<uintptr_t>(window_)});
  });
}

CircuitWindows::~CircuitWindows() { *alive_ = false; }

ArrangementView* CircuitWindows::arrangement() const { return dynamic_cast<ArrangementView*>(trackArea_.find("arrangement")); }

FloatingWindow::Geometry CircuitWindows::firstGeometry() const {
  // Over the right part of the panels, the arrangement's start and its headers' side... the lanes' left part visible.
  const float sc = tree_.scale();
  const Widget* bodyW = tree_.find("main/body");
  const IRect body = bodyW ? bodyW->rect() : overlay_.rect();
  const float margin = 12.0f;
  const float bx = static_cast<float>(body.x) / sc, by = static_cast<float>(body.y) / sc;
  const float bw = static_cast<float>(body.w) / sc, bh = static_cast<float>(body.h) / sc;
  FloatingWindow::Geometry g;
  g.w = std::max(CircuitWindow::kMinW, std::min(CircuitWindow::kWidth, bw * 0.62f));
  g.h = std::max(CircuitWindow::kMinH, std::min(CircuitWindow::kHeight, bh * 0.75f));
  g.x = std::max(bx, bx + bw - g.w - margin);
  g.y = std::max(by, by + bh - g.h - margin);
  return g;
}

void CircuitWindows::place(bool on) {
  if (!on) {
    if (window_ != nullptr) overlay_.close(*window_);  // onClosed moves the view home
    return;
  }
  if (window_ != nullptr) return;
  Widget* home = view_.home();
  if (home == nullptr || view_.parent() != home) return;
  auto win = std::make_unique<CircuitWindow>(view_);
  CircuitWindow* w = win.get();
  const ViewPrefs& p = ctx_.viewPrefs();
  FloatingWindow::Geometry g{p.circuitWindowX, p.circuitWindowY, p.circuitWindowW, p.circuitWindowH};
  if (g.w <= 0.0f || g.h <= 0.0f) g = firstGeometry();
  w->setGeometry(g);
  w->addChild(home->removeChild(view_));  // the same view, alive throughout
  w->onGeometry = [this](FloatingWindow& fw) {
    ViewPrefs q = ctx_.viewPrefs();
    const FloatingWindow::Geometry& now = fw.geometry();
    q.circuitWindowX = now.x, q.circuitWindowY = now.y, q.circuitWindowW = now.w, q.circuitWindowH = now.h;
    ctx_.setViewPrefs(q);
  };
  OverlayOptions o = FloatingWindow::floatingOptions(g, tree_.scale());
  o.onClosed = [this, life = std::weak_ptr<bool>(alive_)] {
    if (const auto a = life.lock(); a && *a) onClosed();
  };
  overlay_.open(std::move(win), std::move(o));
  window_ = w;
  tree_.layoutNow();  // the canvas's rect in the window (setShown frames the project in it next)
}

void CircuitWindows::onClosed() {
  CircuitWindow* w = window_;
  window_ = nullptr;
  if (w == nullptr) return;
  if (view_.parent() == w)
    if (Widget* home = view_.home()) home->addChild(w->removeChild(view_));  // home (its slot stays hidden)
  view_.floatingClosed();
}

void CircuitWindows::onView(uint32_t bits) {
  if (bits & view_change::kPrefs) {
    const bool f = ctx_.circuitMode() == CircuitMode::Floating;
    if (f != floating_) {
      floating_ = f;
      if (!f && window_ != nullptr) {
        overlay_.close(*window_);  // In place: the window goes (the circuit hidden; its toggle shows it in place)
      } else if (f && view_.shown() && !view_.floating()) {
        view_.setShown(false, false);  // Floating while shown in place: into its window
        view_.setShown(true, false);
      }
    }
    view_.canvas().updateColumn();  // CI.3: circuitPinMixers
  }
  // Shared selection: the tracks selected in the arrangement are what the window shows (CV.2), framed and unfolded.
  if ((bits & view_change::kSelection) && window_ != nullptr && !syncing_) {
    syncing_ = true;
    view_.followSelection();
    syncing_ = false;
  }
}

void CircuitWindows::selectionChanged() {
  if (window_ == nullptr || syncing_) return;
  const auto& sel = view_.canvas().selection();
  if (sel.nodes.empty()) return;
  const project_patch::ProjectPatch& pp = view_.patch();
  const uint32_t n = sel.nodes.front();
  if (n >= pp.nodes.size() || pp.nodes[n].band >= pp.bands.size()) return;
  const doc::TrackId t = pp.bands[pp.nodes[n].band].track;
  if (!t.valid() || t == ctx_.selectedTrack()) return;
  syncing_ = true;
  view_.selectHere([&] {
    ArrangementView* arr = arrangement();
    if (arr == nullptr) return ctx_.setSelectedTrack(t);
    if (view_.selectsTrack(t)) return ctx_.setSelectedTracks(arr->selection().tracks, t);  // CV.2: one of several selected tracks: they stay selected
    arr->selectTrack(t, 0, false);  // BR22.C: the keys stay with the circuit (Ctrl+G, Delete act on its selection)
    if (const int32_t row = rowOf(*arr, t); row >= 0) arr->revealRow(row);
  });
  syncing_ = false;
}

CircuitWindows* circuitWindows(const Shell& shell) {
  auto* h = dynamic_cast<CircuitWindowsHost*>(shell.slot(ShellSlot::Patch).find("circuit-windows"));
  return h ? h->windows.get() : nullptr;
}

void installCircuitWindows(Shell& shell, ProjectPatchView& view) { shell.slot(ShellSlot::Patch).add<CircuitWindowsHost>(shell, view); }

}  // namespace pq::views
