// PR.1: the floating clip editor (pq/views/piano_roll/clip_window.h).

#include "pq/views/piano_roll/clip_window.h"

#include <algorithm>
#include <cmath>

#include "pq/views/arrangement/arrangement.h"
#include "pq/views/piano_roll/clip_view.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/tethers.h"
#include "pq/views/shell/shell.h"

namespace pq::views {

using namespace pq::ui;

namespace {

bool sameClip(const doc::ClipRef& a, const doc::ClipRef& b) noexcept { return a.track == b.track && a.clip == b.clip; }

constexpr float kCascade = 28.0f;  // logical px: a further window opens this far right and down of the following one

// Holds the shell's ClipWindows in the clip slot (invisible: the slot's placeholder logic ignores it).
class ClipWindowsHost : public Widget {
public:
  ClipWindowsHost(Shell& shell, ClipView& docked) : Widget("clip-windows"), windows(std::make_unique<ClipWindows>(shell, docked)) {
    setVisible(false);
    setHittable(false);
  }
  std::unique_ptr<ClipWindows> windows;
};

}  // namespace

// --- ClipWindow ------------------------------------------------------------------------------------------------------

ClipWindow::ClipWindow(std::string name, ClipWindows& owner, std::unique_ptr<ClipView> view, bool docked)
    : FloatingWindow(std::move(name), "Clip", kMinW, kMinH), owner_(owner), docked_(docked) {
  closeButton().setTooltip("Close the clip editor (Esc on its title closes it too)");
  pin_ = &add<Toggle>("pin", "Pin", ToggleStyle::Accent);
  pin_->setFocusable(false);
  pin_->setTooltip("Pin: keep this window on its clip (the next clip opens another window)");
  pin_->setInfo("Pin Clip Window", "Pinned, the window stays on its clip: opening another MIDI clip opens a second "
                                   "window instead of showing it here. Unpinned, it follows the clip you open.");
  pin_->onToggle = [this](bool) { owner_.pinChanged(*this); };
  view_ = &static_cast<ClipView&>(addChild(std::move(view)));
}

doc::ClipRef ClipWindow::clip() const { return view_->target().value_or(doc::ClipRef{}); }

bool ClipWindow::pinned() const noexcept { return pin_->on(); }

void ClipWindow::setPinned(bool on) {
  if (pin_->on() == on) return;
  pin_->setOn(on);
  owner_.pinChanged(*this);
}

// Esc in the roll is the roll's (it deselects; FloatingWindow would close the window first, as an ancestor of the
// focus): only with the focus on the window itself does it close.
bool ClipWindow::onKey(const KeyEvent& e) {
  if (e.down && e.key == key::kEscape && tree() && tree()->focus() && view_->isAncestorOf(*tree()->focus())) return false;
  return FloatingWindow::onKey(e);
}

InfoText ClipWindow::info() const {
  return {"Clip Editor", "The MIDI clip's note editor in a window (Preferences \xE2\x86\x92 Display \xE2\x86\x92 Clip Editor: "
                         "Floating); it works as the docked one. Drag the title to move it, an edge or corner to resize "
                         "it. Pin keeps it on its clip; \xC3\x97 closes it."};
}

void ClipWindow::arrangeBody(LayoutPass& pass, const IRect& body) {
  const IRect c = closeButton().rect();
  const int32_t w = pass.px(36.0f), gap = pass.px(4.0f);
  pass.place(*pin_, {c.x - gap - w, c.y, w, c.h});
  // The edges stay the window's (resize), the roll fills the rest.
  const int32_t e = pass.px(kEdge);
  if (view_->visible()) pass.place(*view_, {body.x + e, body.y, std::max(0, body.w - 2 * e), std::max(0, body.h - e)});
}

// --- ClipWindows -----------------------------------------------------------------------------------------------------

ClipWindows::ClipWindows(Shell& shell, ClipView& docked)
    : tree_(shell.tree()), overlay_(shell.overlay()), ctx_(shell.context()), docked_(docked), slot_(shell.slot(ShellSlot::ClipDetail)) {
  floating_ = ctx_.viewPrefs().floatingClipEditor;
  clipShown_ = ctx_.detailVisible() && ctx_.detailMode() == DetailMode::Clip;
  tree_.addObserver(this);
  ctx_.setClipEditorOpener([this](const doc::ClipRef& clip, bool focus) { return show(clip, focus) != nullptr; });
  docSub_ = ctx_.subscribe([this](const doc::StoreEvent&) { onDocument(); });
  viewSub_ = ctx_.observe([this](uint32_t bits) { onView(bits); });
}

ClipWindows::~ClipWindows() {
  *alive_ = false;
  tree_.removeObserver(this);
  ctx_.setClipEditorOpener({});
  ctx_.setFloatingClip({});
}

std::vector<ClipWindow*> ClipWindows::windows() const { return open_; }

ClipWindow* ClipWindows::unpinned() const {
  for (ClipWindow* w : open_)
    if (!w->pinned()) return w;
  return nullptr;
}

FloatingWindow::Geometry ClipWindows::firstGeometry() const {
  // Over the lower part of the panels (the arrangement), as wide as they allow: where the docked editor would be.
  const float sc = tree_.scale();
  const Widget* bodyW = tree_.find("main/body");
  const IRect body = bodyW ? bodyW->rect() : overlay_.rect();
  const float margin = 12.0f;
  const float bx = static_cast<float>(body.x) / sc, by = static_cast<float>(body.y) / sc;
  const float bw = static_cast<float>(body.w) / sc, bh = static_cast<float>(body.h) / sc;
  FloatingWindow::Geometry g;
  g.w = std::max(ClipWindow::kMinW, std::min(ClipWindow::kWidth, bw - 2.0f * margin));
  g.h = std::max(ClipWindow::kMinH, std::min(ClipWindow::kHeight, bh * 0.6f));
  g.x = std::max(0.0f, bx + std::max(0.0f, (bw - g.w) * 0.5f));
  g.y = std::max(by, by + bh - g.h - margin);
  return g;
}

void ClipWindows::retitle(ClipWindow& w) const {
  const doc::ClipRef ref = w.clip();
  const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), ref.track);
  const int32_t i = t ? doc::findClipIndex(*t, ref.clip) : -1;
  if (i < 0) return;
  const std::string& clip = t->clips[static_cast<size_t>(i)].name();
  w.setTitle(t->name + " \xC2\xB7 " + (clip.empty() ? std::string("Clip") : clip));
}

ClipWindow* ClipWindows::show(const doc::ClipRef& clip, bool focus) {
  if (!ctx_.viewPrefs().floatingClipEditor || !ctx_.clipFloats(clip)) return nullptr;
  if (const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), clip.track);  // ZW.1: an audio clip floats in the sample window
      t->clips[static_cast<size_t>(doc::findClipIndex(*t, clip.clip))].isAudio())
    return nullptr;
  ClipWindow* w = nullptr;
  for (ClipWindow* o : open_)
    if (sameClip(o->clip(), clip)) w = o;
  if (w == nullptr && (w = unpinned()) != nullptr) w->view().setTarget(clip);
  if (w == nullptr) {
    // The docked view when it is at home, else a view of the window's own (the docked one is in a pinned window).
    const bool dockedFree = docked_.parent() == &slot_;
    std::unique_ptr<ClipView> view;
    if (dockedFree) view.reset(static_cast<ClipView*>(slot_.removeChild(docked_).release()));
    else view = std::make_unique<ClipView>(ctx_);
    view->setTarget(clip);
    const ViewPrefs& p = ctx_.viewPrefs();
    FloatingWindow::Geometry g{p.clipWindowX, p.clipWindowY, p.clipWindowW, p.clipWindowH};
    if (g.w <= 0.0f || g.h <= 0.0f) g = firstGeometry();
    const float k = kCascade * static_cast<float>(open_.size());
    g.x += k, g.y += k;
    auto win = std::make_unique<ClipWindow>(overlay_.uniqueName("clip-window"), *this, std::move(view), dockedFree);
    w = win.get();
    w->setGeometry(g);
    w->onGeometry = [this](FloatingWindow& fw) { geometryChanged(fw); };
    OverlayOptions o = FloatingWindow::floatingOptions(g, tree_.scale());
    o.onClosed = [this, w, alive = std::weak_ptr<bool>(alive_)] {
      if (const auto a = alive.lock(); a && *a) onClosed(w);
    };
    overlay_.open(std::move(win), std::move(o));
    open_.push_back(w);
  }
  retitle(*w);
  overlay_.raise(*w);  // BR22.A: a clip shown in a window that was open already: on top, as a new one
  ctx_.setActiveClipView(&w->view());
  ctx_.setFloatingClip(clip);
  if (focus) {
    tree_.layoutNow();
    if (Widget* notes = w->view().find("notes")) tree_.setFocus(notes);
  }
  if (onChanged) onChanged();
  return w;
}

void ClipWindows::close(ClipWindow& w) { overlay_.close(w); }

void ClipWindows::closeAll() {
  while (!open_.empty()) close(*open_.back());
}

void ClipWindows::onClosed(ClipWindow* w) {
  std::erase(open_, w);
  ClipView* own = w->docked_ ? nullptr : w->view_;
  if (w->docked_) {
    // The docked view goes home (alive throughout: nothing is destroyed here), following the detail clip again.
    slot_.addChild(w->removeChild(docked_));
    w->docked_ = false;
    docked_.setTarget(std::nullopt);
  }
  if (own != nullptr && ctx_.activeClipView() == own) ctx_.setActiveClipView(&docked_);  // (own dies at the next frame)
  ClipWindow* next = unpinned();
  if (next == nullptr && !open_.empty()) next = open_.back();
  ctx_.setFloatingClip(next ? next->clip() : doc::ClipRef{});
  if (next != nullptr && own != nullptr) ctx_.setActiveClipView(&next->view());
  if (onChanged) onChanged();
}

void ClipWindows::pinChanged(ClipWindow& w) {
  (void)w;
  // Nothing moves: a pinned window keeps its clip (show() passes it by), an unpinned one is the next to follow.
}

void ClipWindows::geometryChanged(const FloatingWindow& fw) {
  // The following (unpinned) window's place is the setting; a pinned one's is its own.
  if (static_cast<const ClipWindow&>(fw).pinned()) return;
  ViewPrefs p = ctx_.viewPrefs();
  const FloatingWindow::Geometry& g = fw.geometry();
  p.clipWindowX = g.x, p.clipWindowY = g.y, p.clipWindowW = g.w, p.clipWindowH = g.h;
  ctx_.setViewPrefs(p);
}

void ClipWindows::onDocument() {
  if (open_.empty()) return;
  // A window whose clip is gone closes; a renamed clip or track retitles its window.
  std::vector<ClipWindow*> gone;
  for (ClipWindow* w : open_) {
    const doc::ClipRef ref = w->clip();
    const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), ref.track);
    if (t == nullptr || doc::findClipIndex(*t, ref.clip) < 0) gone.push_back(w);
    else retitle(*w);
  }
  for (ClipWindow* w : gone) close(*w);
}

void ClipWindows::onView(uint32_t bits) {
  if (bits & view_change::kPrefs) {
    const bool f = ctx_.viewPrefs().floatingClipEditor;
    if (f != floating_) {
      floating_ = f;
      if (!f) closeAll();
      else if (ctx_.detailVisible() && ctx_.detailMode() == DetailMode::Clip) (void)show(ctx_.detailClip(), false);
    }
  }
  if (bits & view_change::kLayout) {
    // Shift+Tab, the status bar's Clip selector: the clip view asked for while it floats opens its window.
    const bool shown = ctx_.detailVisible() && ctx_.detailMode() == DetailMode::Clip;
    if (shown && !clipShown_ && floating_) (void)show(ctx_.detailClip(), false);
    clipShown_ = shown;
  }
}

void ClipWindows::onPointerDown(Vec2 pos) {
  // The clip view pressed in becomes the one the pianoroll actions act on (before the press is dispatched: a clip box
  // button's action then reaches its own view).
  const auto views = ctx_.clipViews();
  if (views.size() < 2 && open_.empty()) return;
  const Widget* hit = tree_.hitTest(pos);
  if (hit == nullptr) return;
  for (ClipView* v : views)
    if (v == hit || v->isAncestorOf(*hit)) {
      ctx_.setActiveClipView(v);
      for (ClipWindow* w : open_)
        if (&w->view() == v) ctx_.setFloatingClip(w->clip());
      return;
    }
}

ClipWindows* clipWindows(const Shell& shell) {
  auto* h = dynamic_cast<ClipWindowsHost*>(shell.slot(ShellSlot::ClipDetail).find("clip-windows"));
  return h ? h->windows.get() : nullptr;
}

namespace {

bool shownInTree(const Widget& w) noexcept {
  if (w.tree() == nullptr) return false;
  for (const Widget* p = &w; p != nullptr; p = p->parent())
    if (!p->visible()) return false;
  return true;
}

// PR.2: the tethers of the clip windows: to the clip's box in the arrangement, or in its project-patch lane.
void tetherClipWindows(Shell& shell, ClipWindows& windows) {
  TetherLayer& layer = tetherLayer(shell);
  windows.onChanged = [&layer] { layer.update(); };
  Widget* trackArea = &shell.slot(ShellSlot::TrackArea);
  Widget* patchSlot = &shell.slot(ShellSlot::Patch);
  struct Views {
    ArrangementView* arr = nullptr;
    project_patch::ProjectPatchView* patch = nullptr;
  };
  auto views = std::make_shared<Views>();
  layer.addSource([life = windows.life(), w = &windows, trackArea, patchSlot, views, &layer](std::vector<TetherLayer::Spec>& out) {
    const auto alive = life.lock();
    if (!alive || !*alive) return;
    const std::vector<ClipWindow*> open = w->windows();
    if (open.empty()) return;
    // (The views are installed after the clip view: found at the first use.)
    if (views->arr == nullptr) views->arr = dynamic_cast<ArrangementView*>(trackArea->find("arrangement"));
    if (views->patch == nullptr && (views->patch = dynamic_cast<project_patch::ProjectPatchView*>(patchSlot->find("project-patch"))))
      views->patch->onLanesMoved = [&layer] { layer.update(); };
    const bool arrShown = views->arr != nullptr && shownInTree(*views->arr);
    const bool patchShown = views->patch != nullptr && views->patch->shown() && !views->patch->floating() && shownInTree(*views->patch);
    for (const ClipWindow* cw : open) {
      const doc::ClipRef ref = cw->clip();
      const Rect win = cw->rect().toRect();
      const uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cw)) * 2;  // TT.1: its rope's identity
      if (arrShown)
        if (const IRect r = views->arr->clipRect(ref); r.w > 0 && r.h > 0)
          out.push_back({win, r.toRect(), views->arr->lanesViewport().toRect(), key});
      if (patchShown)
        if (const Rect r = views->patch->clipLaneRect(ref); r.x1 > r.x0) out.push_back({win, r, views->patch->visibleRect(), key + 1});
    }
  });
}

}  // namespace

ClipView& installClipView(Shell& shell) {
  ClipView& view = shell.slot(ShellSlot::ClipDetail).add<ClipView>(shell.context());
  auto& host = shell.slot(ShellSlot::ClipDetail).add<ClipWindowsHost>(shell, view);
  tetherClipWindows(shell, *host.windows);
  return view;
}

}  // namespace pq::views
