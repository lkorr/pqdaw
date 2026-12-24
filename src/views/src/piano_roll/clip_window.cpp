// PR.1: the floating clip editor (pq/views/piano_roll/clip_window.h).

#include "pq/views/piano_roll/clip_window.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include "pq/ui/color.h"
#include "pq/ui/theme.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/audio_clip/sample_window.h"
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
  closeButton().setTooltip("Close: it stays closed until Ctrl+Alt+E or a double-click on a clip opens it");
  closeButton().onClick = [this] { owner_.dismiss(*this); };  // ZW.6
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
  if (e.down && e.key == key::kEscape) {
    owner_.dismiss(*this);
    return true;
  }
  return FloatingWindow::onKey(e);
}

InfoText ClipWindow::info() const {
  return {"Clip Editor", "The MIDI clip's note editor in a window (Preferences \xE2\x86\x92 Display \xE2\x86\x92 Clip Editor: "
                         "Floating); it works as the docked one. Drag the title to move it, an edge or corner to resize "
                         "it. Pin keeps it on its clip; \xC3\x97 or Ctrl+Alt+E closes it, Ctrl+Alt+E opens it again."};
}

void ClipWindow::setColour(Rgba c) {
  if (c == colour_) return;
  colour_ = c;
  markDirty();
}

void ClipWindow::paintOver(PaintContext& ctx) {
  FloatingWindow::paintOver(ctx);
  if (const Theme* th = ctx.res.theme) paintLensEdge(ctx, *th, rect(), colour_);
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
  // ZW.4: the sample window opens: the window that follows the clips gives it its place (a pinned one stays).
  ctx_.setEditorYield(ViewContext::EditorSlot::Notes, [this]() -> std::optional<ViewContext::EditorPlace> {
    std::optional<ViewContext::EditorPlace> at;
    while (ClipWindow* w = unpinned()) {
      if (!at) at = ViewContext::EditorPlace{w->rect(), clipBox ? clipBox(w->clip()).box : IRect{}};
      close(*w);
    }
    return at;
  }, [this] { return unpinned() != nullptr; });
  ctx_.setClipEditorOpener([this](const doc::ClipRef& clip, bool focus) { return show(clip, focus) != nullptr; });
  docSub_ = ctx_.subscribe([this](const doc::StoreEvent&) { onDocument(); });
  viewSub_ = ctx_.observe([this](uint32_t bits) { onView(bits); });
}

ClipWindows::~ClipWindows() {
  *alive_ = false;
  tree_.removeObserver(this);
  ctx_.setClipEditorOpener({});
  ctx_.setEditorYield(ViewContext::EditorSlot::Notes, {});
  ctx_.setFloatingClip({});
}

std::vector<ClipWindow*> ClipWindows::windows() const { return open_; }

ClipWindow* ClipWindows::unpinned() const {
  for (ClipWindow* w : open_)
    if (!w->pinned()) return w;
  return nullptr;
}

FloatingWindow::Geometry ClipWindows::geometryFor(const doc::ClipRef& clip, std::optional<IRect> current) const {
  const float sc = tree_.scale();
  const Widget* bodyW = tree_.find("main/body");
  const Box b = clipBox ? clipBox(clip) : Box{};
  EditorPlacing q;
  q.all = overlay_.rect();
  q.area = bodyW ? bodyW->rect() : q.all;
  q.lanes = b.viewport.empty() ? q.area : b.viewport;
  q.clear = b.box;
  q.pressX = pressX_ >= static_cast<float>(b.box.x) && pressX_ <= static_cast<float>(b.box.right()) ? pressX_ : std::numeric_limits<float>::quiet_NaN();
  q.least = {static_cast<int32_t>(std::lround(ClipWindow::kMinW * sc)), static_cast<int32_t>(std::lround(ClipWindow::kMinH * sc))};
  q.scale = sc;
  q.current = current;
  if (const std::optional<IRect> at = placeEditor(ctx_.viewPrefs(), q))
    return {static_cast<float>(at->x) / sc, static_cast<float>(at->y) / sc, static_cast<float>(at->w) / sc, static_cast<float>(at->h) / sc};
  return firstGeometry();  // (the clip is out of view, or nothing beside it has room)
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
  g.w = std::max(ClipWindow::kMinW, std::min(kEditorWidth, bw - 2.0f * margin));
  g.h = std::max(ClipWindow::kMinH, std::min(kEditorHeight, bh * 0.6f));
  g.x = std::max(0.0f, bx + std::max(0.0f, (bw - g.w) * 0.5f));
  g.y = std::max(by, by + bh - g.h - margin);
  return g;
}

void ClipWindows::retitle(ClipWindow& w) const {
  const doc::ClipRef ref = w.clip();
  const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), ref.track);
  const int32_t i = t ? doc::findClipIndex(*t, ref.clip) : -1;
  if (i < 0) return;
  const doc::ClipSlot& slot = t->clips[static_cast<size_t>(i)];
  const std::string& clip = slot.name();
  if (slot.clip) w.setColour(hex(slot.clip->colour.rgb));
  w.setTitle(t->name + " \xC2\xB7 " + (clip.empty() ? std::string("Clip") : clip));
}

ClipWindow* ClipWindows::show(const doc::ClipRef& clip, bool focus) {
  if (!ctx_.viewPrefs().floatingClipEditor || !ctx_.clipFloats(clip)) return nullptr;
  if (!ctx_.viewPrefs().clipWindowOpen) return nullptr;  // ZW.6: kept closed
  if (const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), clip.track);  // ZW.1: an audio clip floats in the sample window
      t->clips[static_cast<size_t>(doc::findClipIndex(*t, clip.clip))].isAudio())
    return nullptr;
  // ZW.4: one or the other: the sample window closes, and the window that opens takes its place.
  const std::optional<ViewContext::EditorPlace> audio = ctx_.takeEditorPlace(ViewContext::EditorSlot::Audio);
  ClipWindow* w = nullptr;
  for (ClipWindow* o : open_)
    if (sameClip(o->clip(), clip)) w = o;
  if (w == nullptr && (w = unpinned()) != nullptr) {
    w->view().setTarget(clip);
    // On show for another clip: it stays where it is unless it covers this one.
    if (!ctx_.viewPrefs().clipWindowPlaced && !w->rect().empty()) {
      const FloatingWindow::Geometry g = geometryFor(clip, w->rect());
      if (g != w->geometry()) w->setGeometry(g);
      w->placedAt_ = w->geometry();
    }
  }
  if (w == nullptr) {
    // The docked view when it is at home, else a view of the window's own (the docked one is in a pinned window).
    const bool dockedFree = docked_.parent() == &slot_;
    std::unique_ptr<ClipView> view;
    if (dockedFree) view.reset(static_cast<ClipView*>(slot_.removeChild(docked_).release()));
    else view = std::make_unique<ClipView>(ctx_);
    view->setTarget(clip);
    FloatingWindow::Geometry g = geometryFor(clip, audio ? std::optional<IRect>(audio->window) : std::nullopt);
    const float k = kCascade * static_cast<float>(open_.size());
    g.x += k, g.y += k;
    auto win = std::make_unique<ClipWindow>(overlay_.uniqueName("clip-window"), *this, std::move(view), dockedFree);
    w = win.get();
    w->setGeometry(g);
    w->placedAt_ = w->geometry();
    if (audio) w->cameFrom_ = audio->from;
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

void ClipWindows::dismiss(ClipWindow& w) {
  if (w.pinned()) return close(w);  // (its own window)
  if (!ctx_.viewPrefs().clipWindowOpen) return putAway();
  ctx_.setClipWindowOpen(false);  // onView puts it away
}

// The keyboard goes back to the arrangement when it was in the window.
void ClipWindows::putAway() {
  bool keys = false;
  while (ClipWindow* w = unpinned()) {
    keys = keys || (tree_.focus() != nullptr && (w == tree_.focus() || w->isAncestorOf(*tree_.focus())));
    close(*w);
  }
  if (keys) focusArrangement(tree_);
}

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
  auto& w = const_cast<ClipWindow&>(static_cast<const ClipWindow&>(fw));
  const FloatingWindow::Geometry was = std::exchange(w.placedAt_, fw.geometry());
  if (!w.pinned()) keepEditorGeometry(ctx_, was, fw.geometry(), false);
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
    if (!ctx_.viewPrefs().clipWindowOpen) putAway();  // ZW.6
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
    if (shown && !clipShown_ && floating_ && ctx_.clipFloats(ctx_.detailClip())) {
      ctx_.setClipWindowOpen(true);
      (void)show(ctx_.detailClip(), false);
    }
    clipShown_ = shown;
  }
}

void ClipWindows::onPointerDown(Vec2 pos) {
  pressX_ = pos.x;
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

// PR.2, ZW.4: the clip windows' joins to their clips: a lens to the clip's box in the arrangement, or in its project-patch
// lane; a tether to a clip that is out of view.
void tetherClipWindows(Shell& shell, ClipWindows& windows) {
  TetherLayer& layer = tetherLayer(shell);
  // A lens per open window (kept for the next one when it closes), made when a window opens: never during a layout.
  struct Join {
    SampleLens* lens = nullptr;
    const ClipWindow* window = nullptr;
    doc::ClipRef clip{};
  };
  auto joins = std::make_shared<std::vector<Join>>();
  Widget* cables = &shell.slot(ShellSlot::Cables);
  windows.onChanged = [&layer, cables, joins, w = &windows] {
    while (joins->size() < w->windows().size()) joins->push_back({&cables->add<SampleLens>("clip-lens-" + std::to_string(joins->size() + 1)), nullptr, {}});
    layer.update();
  };
  Widget* trackArea = &shell.slot(ShellSlot::TrackArea);
  Widget* patchSlot = &shell.slot(ShellSlot::Patch);
  struct Views {
    ArrangementView* arr = nullptr;
    project_patch::ProjectPatchView* patch = nullptr;
  };
  auto views = std::make_shared<Views>();
  windows.clipBox = [views, trackArea](const doc::ClipRef& ref) -> ClipWindows::Box {
    if (views->arr == nullptr) views->arr = dynamic_cast<ArrangementView*>(trackArea->find("arrangement"));
    if (views->arr == nullptr || !shownInTree(*views->arr)) return {};
    const IRect v = views->arr->lanesViewport();
    return {intersect(views->arr->clipRect(ref), v), v};
  };
  layer.addSource([life = windows.life(), w = &windows, trackArea, patchSlot, views, joins, &layer](std::vector<TetherLayer::Spec>& out) {
    const auto alive = life.lock();
    if (!alive || !*alive) return;
    const std::vector<ClipWindow*> open = w->windows();
    for (Join& j : *joins)
      if (j.window != nullptr && std::find(open.begin(), open.end(), j.window) == open.end()) {
        j.lens->clear();
        j = {j.lens, nullptr, {}};
      }
    if (open.empty()) return;
    // (The views are installed after the clip view: found at the first use.)
    if (views->arr == nullptr) views->arr = dynamic_cast<ArrangementView*>(trackArea->find("arrangement"));
    if (views->patch == nullptr && (views->patch = dynamic_cast<project_patch::ProjectPatchView*>(patchSlot->find("project-patch"))))
      views->patch->onLanesMoved = [&layer] { layer.update(); };
    const bool arrShown = views->arr != nullptr && shownInTree(*views->arr);
    const bool patchShown = views->patch != nullptr && views->patch->shown() && !views->patch->floating() && shownInTree(*views->patch);
    for (ClipWindow* cw : open) {
      const doc::ClipRef ref = cw->clip();
      const Rect win = cw->rect().toRect();
      const uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cw)) * 2;  // TT.1: its rope's identity
      IRect seen{};  // the clip's box as far as it is in view
      auto target = [&](const Rect& r, const Rect& visible, uint64_t k) {
        const Rect v{std::max(r.x0, visible.x0), std::max(r.y0, visible.y0), std::min(r.x1, visible.x1), std::min(r.y1, visible.y1)};
        const auto x0 = static_cast<int32_t>(std::floor(v.x0)), y0 = static_cast<int32_t>(std::floor(v.y0));
        const auto x1 = static_cast<int32_t>(std::ceil(v.x1)), y1 = static_cast<int32_t>(std::ceil(v.y1));
        if (v.x1 - v.x0 >= 1.0f && v.y1 - v.y0 >= 1.0f) seen = seen.empty() ? IRect{x0, y0, x1 - x0, y1 - y0} : seen;
        else out.push_back({win, r, visible, k});  // out of view: which way
      };
      if (arrShown)
        if (const IRect r = views->arr->clipRect(ref); r.w > 0 && r.h > 0) target(r.toRect(), views->arr->lanesViewport().toRect(), key);
      if (patchShown)
        if (const Rect r = views->patch->clipLaneRect(ref); r.x1 > r.x0) target(r, views->patch->visibleRect(), key + 1);
      const auto free = std::find_if(joins->begin(), joins->end(), [&](const Join& j) { return j.window == cw; });
      const auto it = free != joins->end() ? free : std::find_if(joins->begin(), joins->end(), [](const Join& j) { return j.window == nullptr; });
      if (it == joins->end()) continue;  // (opening: onChanged comes back with its lens)
      const IRect to = cw->rect();
      if (seen.empty() || to.empty()) {
        it->lens->clear();
        continue;
      }
      const bool opened = it->window == nullptr, other = !opened && !sameClip(it->clip, ref);
      it->window = cw;
      it->clip = ref;
      // Opened where the sample window was: the join goes on from the clip that one had. Else it grows out of the clip.
      const IRect before = opened ? w->takeCameFrom(*cw) : IRect{};
      if (!before.empty()) it->lens->join(before, to, cw->colour());
      it->lens->join(seen, to, cw->colour(), other || !before.empty());
      if (opened && before.empty()) it->lens->grow([] {});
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
