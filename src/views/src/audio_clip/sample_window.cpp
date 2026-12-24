// ZW.1 / ZW.2: the sample window and the lens that joins it to its clip (pq/views/audio_clip/sample_window.h).

#include "pq/views/audio_clip/sample_window.h"

#include <algorithm>
#include <cmath>

#include "../common/paint.h"
#include "pq/ui/color.h"
#include "pq/ui/lines.h"
#include "pq/ui/theme.h"
#include "pq/views/audio_clip/clip_edits.h"
#include "pq/views/shell/shell.h"

namespace pq::views {

using namespace pq::ui;

namespace {

constexpr float kGap = 34.0f, kMargin = 8.0f;  // logical px: from the highlight (the lens shows there), from the panels' edges

bool sameClips(std::span<const doc::ClipRef> a, std::span<const doc::ClipRef> b) noexcept {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                    [](const doc::ClipRef& x, const doc::ClipRef& y) { return x.track == y.track && x.clip == y.clip; });
}

bool overlap(const IRect& a, const IRect& b) noexcept { return !intersect(a, b).empty(); }

// Holds the shell's SampleWindows in the clip slot (invisible: the slot's placeholder logic ignores it).
class SampleWindowsHost : public Widget {
public:
  SampleWindowsHost(Shell& shell, AudioClipView& docked) : Widget("sample-windows"), windows(std::make_unique<SampleWindows>(shell, docked)) {
    setVisible(false);
    setHittable(false);
  }
  std::unique_ptr<SampleWindows> windows;
};

}  // namespace

std::optional<IRect> sampleWindowPlace(const IRect& area, const IRect& clear, float pressX, ISize size, ISize least, int32_t gap) {
  if (area.empty() || clear.empty()) return std::nullopt;
  const int32_t w = std::min(size.w, area.w);
  if (w < least.w) return std::nullopt;
  const float cx = std::isfinite(pressX) ? pressX : static_cast<float>(clear.x) + 0.5f * static_cast<float>(clear.w);
  const int32_t x = std::clamp(static_cast<int32_t>(std::lround(cx)) - w / 2, area.x, area.right() - w);
  const int32_t under = std::max(area.y, clear.bottom() + gap), over = std::min(area.bottom(), clear.y - gap);
  if (const int32_t h = std::min(size.h, area.bottom() - under); h >= least.h) return IRect{x, under, w, h};
  if (const int32_t h = std::min(size.h, over - area.y); h >= least.h) return IRect{x, over - h, w, h};
  const int32_t right = std::max(area.x, clear.right() + gap), left = std::min(area.right(), clear.x - gap);
  const int32_t rw = area.right() - right, lw = left - area.x, h = std::min(size.h, area.h);
  const int32_t sw = std::min(size.w, std::max(rw, lw));
  if (sw < least.w || h < least.h) return std::nullopt;
  const int32_t y = std::clamp(clear.y, area.y, area.bottom() - h);
  return IRect{rw >= lw ? right : left - sw, y, sw, h};
}

std::optional<IRect> placeEditor(const ViewPrefs& p, const EditorPlacing& q) {
  const float sc = q.scale;
  auto dev = [sc](float v) { return static_cast<int32_t>(std::lround(v * sc)); };
  const bool sized = p.clipWindowW > 0.0f && p.clipWindowH > 0.0f;
  ISize size = q.size;
  if (!q.compact) size = {std::max(q.least.w, dev(sized ? p.clipWindowW : kEditorWidth)), std::max(q.least.h, dev(sized ? p.clipWindowH : kEditorHeight))};
  const int32_t m = dev(kMargin);
  const IRect area{q.area.x + m, q.area.y + m, std::max(0, q.area.w - 2 * m), std::max(0, q.area.h - 2 * m)};
  // Over the lanes, clear of the track headers, where they are wide enough; else anywhere in the body.
  const IRect lanes = intersect(area, IRect{q.lanes.x, area.y, q.lanes.w, area.h});
  if (!q.compact && !sized && lanes.w >= dev(SampleWindow::kSnugW)) size.w = std::min(size.w, lanes.w);
  if (p.clipWindowPlaced) {  // where the user put it, inside the window, whatever is under it
    const int32_t w = std::min(size.w, q.all.w), h = std::min(size.h, q.all.h);
    return IRect{std::clamp(dev(p.clipWindowX), q.all.x, q.all.right() - w), std::clamp(dev(p.clipWindowY), q.all.y, q.all.bottom() - h), w, h};
  }
  if (q.current) {  // it goes on from there, at the size it has when that will do
    const bool keep = !q.compact && q.current->w >= q.least.w && q.current->h >= q.least.h;
    const IRect cur = keep ? *q.current : IRect{q.current->x, q.current->y, size.w, size.h};
    if (intersect(cur, area) == cur && !overlap(cur, q.clear)) return cur;
  }
  std::optional<IRect> at;
  if (lanes.w >= size.w) at = sampleWindowPlace(lanes, q.clear, q.pressX, size, q.least, dev(kGap));
  if (!at) at = sampleWindowPlace(area, q.clear, q.pressX, size, q.least, dev(kGap));
  return at;
}

void keepEditorGeometry(ViewContext& ctx, const FloatingWindow::Geometry& was, const FloatingWindow::Geometry& g, bool compact) {
  ViewPrefs p = ctx.viewPrefs();
  const bool sized = std::abs(g.w - was.w) >= 0.5f || std::abs(g.h - was.h) >= 0.5f;
  if (!sized) p.clipWindowPlaced = true;  // moved: it opens there from now on
  if (p.clipWindowPlaced) p.clipWindowX = g.x, p.clipWindowY = g.y;
  if (sized && !compact) p.clipWindowW = g.w, p.clipWindowH = g.h;
  ctx.setViewPrefs(p);
}

// --- SampleLens ------------------------------------------------------------------------------------------------------

SampleLens::SampleLens(std::string name) : Widget(std::move(name)) { setHittable(false); }

SampleLens::Join SampleLens::joinOf(const Rect& a, const Rect& b) noexcept {
  Join j;
  if (!(a.x1 > a.x0) || !(a.y1 > a.y0) || !(b.x1 > b.x0) || !(b.y1 > b.y0)) return j;
  if (b.y0 < a.y0) j.faces |= 1;
  if (b.x1 > a.x1) j.faces |= 2;
  if (b.y1 > a.y1) j.faces |= 4;
  if (b.x0 < a.x0) j.faces |= 8;
  if (j.faces != 0) j.corners = 15;
  return j;
}

void SampleLens::damage() {
  if (tree() == nullptr || from_.empty() || to_.empty()) return;
  Rect a = from_.toRect();
  const Rect b = to_.toRect();
  if (gliding_) a = {std::min(a.x0, glideFrom_.x0), std::min(a.y0, glideFrom_.y0), std::max(a.x1, glideFrom_.x1), std::max(a.y1, glideFrom_.y1)};
  tree()->damage().add({std::min(a.x0, b.x0) - 3.0f, std::min(a.y0, b.y0) - 3.0f, std::max(a.x1, b.x1) + 3.0f, std::max(a.y1, b.y1) + 3.0f});
}

void SampleLens::join(const IRect& from, const IRect& to, Rgba colour, bool glide) {
  if (from == from_ && to == to_ && colour == colour_) return;
  damage();
  if (glide && animated_ && tree() != nullptr && from != from_ && !from_.empty() && !to_.empty() && !from.empty() && !to.empty()) {
    glideFrom_ = shownFrom();
    glideAt_ = -1.0;
    glided_ = 0.0f;
    gliding_ = true;
    requestFrame();
  }
  from_ = from, to_ = to, colour_ = colour;
  if (from_.empty() || to_.empty()) {
    done_ = nullptr;
    grown_ = glided_ = 1.0f;
    gliding_ = false;
  }
  damage();
}

void SampleLens::grow(std::function<void()> done) {
  if (!animated_ || tree() == nullptr || from_.empty() || to_.empty()) {
    grown_ = 1.0f;
    done_ = nullptr;
    if (done) done();
    return;
  }
  done_ = std::move(done);
  growFrom_ = -1.0;
  grown_ = 0.0f;
  damage();
  requestFrame();
}

void SampleLens::onFrame(double now) {
  if (gliding_) {
    if (glideAt_ < 0.0) glideAt_ = now;
    const double u = std::clamp((now - glideAt_) / kGrowSeconds, 0.0, 1.0);
    glided_ = static_cast<float>(1.0 - (1.0 - u) * (1.0 - u) * (1.0 - u));
    damage();  // (with where it came from: the last frame clears it)
    if (u < 1.0) requestFrame();
    else gliding_ = false;
  }
  if (!done_) return;
  if (growFrom_ < 0.0) growFrom_ = now;
  const double t = std::clamp((now - growFrom_) / kGrowSeconds, 0.0, 1.0);
  grown_ = static_cast<float>(1.0 - (1.0 - t) * (1.0 - t) * (1.0 - t));  // fast, then settling
  damage();
  if (t < 1.0) {
    requestFrame();
    return;
  }
  const std::function<void()> done = std::exchange(done_, nullptr);
  done();
}

Rect SampleLens::shownTo() const noexcept {
  const Rect a = from_.toRect(), b = to_.toRect();
  auto at = [this](float u, float v) { return u + (v - u) * grown_; };
  return {at(a.x0, b.x0), at(a.y0, b.y0), at(a.x1, b.x1), at(a.y1, b.y1)};
}

Rect SampleLens::shownFrom() const noexcept {
  const Rect b = from_.toRect();
  if (!gliding_) return b;
  const Rect& a = glideFrom_;
  auto at = [this](float u, float v) { return u + (v - u) * glided_; };
  return {at(a.x0, b.x0), at(a.y0, b.y0), at(a.x1, b.x1), at(a.y1, b.y1)};
}

void SampleLens::paint(PaintContext& ctx) {
  if (from_.empty() || to_.empty()) return;
  const Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  const Rect a = shownFrom(), b = shownTo();
  const Join j = joinOf(a, b);
  const Vec2 A[4] = {{a.x0, a.y0}, {a.x1, a.y0}, {a.x1, a.y1}, {a.x0, a.y1}}, B[4] = {{b.x0, b.y0}, {b.x1, b.y0}, {b.x1, b.y1}, {b.x0, b.y1}};
  // The faces, strongest at the clip and thinning towards the window; the sides a shade darker than the ones above and
  // below, which gives them their depth. Faint: what lies behind them is worked on (user, 2026-12-24).
  for (uint32_t i = 0; i < 4; ++i) {
    if (!(j.faces & (1u << i))) continue;
    const uint32_t k = (i + 1) % 4;
    const Rgba c = i % 2 == 0 ? colour_ : lerp(colour_, th->surface.background, 0.35f);
    const Vec2 pts[4] = {A[i], A[k], B[k], B[i]};
    const Rgba cols[4] = {withAlpha(c, 29), withAlpha(c, 29), withAlpha(c, 10), withAlpha(c, 10)};
    ctx.dl.addConvexPolyFilled(pts, cols);
  }
  const Rgba line = withAlpha(lerp(colour_, th->text.primary, 0.35f), 200);
  // Nearer the text's colour than the clip's: a line over a face or over the clip itself would vanish in its own colour.
  const Rgba corner = withAlpha(lerp(colour_, th->text.primary, 0.65f), 170);
  const float w = std::max(1.0f, ctx.scale.exact(1.0f));
  for (uint32_t i = 0; i < 4; ++i)
    if (j.corners & (1u << i)) {
      const Vec2 seg[2] = {A[i], B[i]};
      smoothPolyline(ctx.dl, seg, 2, corner, w);
    }
  ctx.dl.addRectStroke(a, line, w);
  if (growing()) ctx.dl.addRectStroke(b, line, w);
}

// --- SampleWindow ----------------------------------------------------------------------------------------------------

SampleWindow::SampleWindow(std::string name, std::unique_ptr<AudioClipView> view) : FloatingWindow(std::move(name), "Sample", kMinW, kMinH) {
  closeButton().setTooltip("Close: it stays closed until Shift+E or a double-click on a clip opens it");
  view_ = &static_cast<AudioClipView&>(addChild(std::move(view)));
}

void SampleWindow::setNote(std::string note) {
  if (note == note_) return;
  note_ = std::move(note);
  markDirty();
}

void SampleWindow::setEmpty(bool on) {
  if (on == empty_) return;
  empty_ = on;
  markDirty();
}

void SampleWindow::setColour(Rgba c) {
  if (c == colour_) return;
  colour_ = c;
  markDirty();
}

bool SampleWindow::onPointer(const PointerEvent& e) {
  if (e.type == PointerType::Down && e.button == PointerButton::Left && e.clickCount >= 2 && e.pos.y < static_cast<float>(body().y)) {
    if (onHome) onHome();
    return true;
  }
  return FloatingWindow::onPointer(e);
}

// Esc cancels a drag in the panel (AudioClipView::onKey) and goes on to the arrangement; it does not close the window.
bool SampleWindow::onKey(const KeyEvent& e) {
  if (e.down && e.key == key::kEscape) return false;
  return FloatingWindow::onKey(e);
}

InfoText SampleWindow::info() const {
  return {"Sample Editor", "The selected audio clip, magnified: transpose, warp, fades, loop and warp markers. Drag the title "
                           "to move it: it then always opens there (double-click the title: under the clip again). Drag an "
                           "edge to resize it. Several clips selected: the settings of all of them at once. It stays "
                           "open until you close it: \xC3\x97 or Shift+E, which opens it again too. "
                           "Preferences \xE2\x86\x92 Display \xE2\x86\x92 Sample Editor: Docked puts it back at the bottom."};
}

void SampleWindow::arrangeBody(LayoutPass& pass, const IRect& body) {
  // The edges stay the window's (resize), the panel fills the rest.
  const int32_t e = pass.px(kEdge);
  pass.place(*view_, {body.x + e, body.y + 1, std::max(0, body.w - 2 * e), std::max(0, body.h - e - 1)});
}

void SampleWindow::paint(PaintContext& ctx) {
  FloatingWindow::paint(ctx);
  const Theme* th = ctx.res.theme;
  if (th == nullptr || ctx.res.uiFonts == nullptr) return;
  const IRect r = rect();
  if (empty_) paint::text(ctx, ctx.res.uiFonts->body, body(), "Click a sample to edit it here", th->text.secondary, TextAlign::Center, 0, 0);
  if (note_.empty()) return;
  const int32_t right = closeButton().rect().x - ctx.scale.px(10.0f), left = r.x + r.w * 2 / 5;
  if (right > left)
    paint::text(ctx, ctx.res.uiFonts->small, {left, r.y, right - left, ctx.scale.px(kTitleH)}, note_, th->text.secondary, TextAlign::Right, 0, 0);
}

void SampleWindow::paintOver(PaintContext& ctx) {
  FloatingWindow::paintOver(ctx);
  if (const Theme* th = ctx.res.theme) paintLensEdge(ctx, *th, rect(), colour_);
}

void paintLensEdge(PaintContext& ctx, const Theme& th, const IRect& window, Rgba colour) {
  ctx.dl.addRoundedRectStroke(window.toRect(), ctx.scale.exact(th.radius.menu), withAlpha(lerp(colour, th.text.primary, 0.35f), 200),
                              std::max(1.0f, ctx.scale.exact(1.0f)));
}

// --- SampleWindows ---------------------------------------------------------------------------------------------------

namespace {
SampleLens& lensOf(Shell& shell) {
  Widget& slot = shell.slot(ShellSlot::Cables);
  if (auto* l = dynamic_cast<SampleLens*>(slot.find("sample-lens"))) return *l;
  return slot.add<SampleLens>();
}
}  // namespace

SampleWindows::SampleWindows(Shell& shell, AudioClipView& docked)
    : tree_(shell.tree()), overlay_(shell.overlay()), ctx_(shell.context()), docked_(docked), slot_(shell.slot(ShellSlot::ClipDetail)),
      lens_(lensOf(shell)) {
  ctx_.setSampleZoom(this);
  // The piano roll's window opens: this one gives it its place, closed until the next press on a clip.
  ctx_.setEditorYield(ViewContext::EditorSlot::Audio, [this]() -> std::optional<ViewContext::EditorPlace> {
    if (win_ == nullptr) return std::nullopt;
    std::optional<ViewContext::EditorPlace> at;
    if (shown()) at = ViewContext::EditorPlace{win_->rect(), lens_.from()};
    close();
    closed_ = true;
    return at;
  }, [this] { return up(); });
}

SampleWindows::~SampleWindows() {
  *alive_ = false;
  if (ctx_.sampleZoom() == this) ctx_.setSampleZoom(nullptr);
  ctx_.setEditorYield(ViewContext::EditorSlot::Audio, {});
}

void SampleWindows::show(const Target& t) {
  if (!ctx_.viewPrefs().clipWindowOpen) {  // ZW.6: kept closed
    const Widget* keys = win_ != nullptr ? tree_.focus() : nullptr;
    const bool ours = keys != nullptr && (keys == win_ || win_->isAncestorOf(*keys));
    hide();
    if (ours) focusArrangement(tree_);
    return;
  }
  const bool same = sameClips(t.clips, clips_) && t.highlight == highlight_ && t.group == group_;
  const bool pressed = t.serial != serial_;
  serial_ = t.serial;
  const bool stays = t.stays && t.group && group_;  // ZW.7: edited in the window, or undone
  if (!same && win_ != nullptr && placed_ && !t.clips.empty() && (win_->view().picking() || stays)) {  // pressed in the window itself: it stays as it is
    clips_.assign(t.clips.begin(), t.clips.end());
    highlight_ = t.highlight;
    group_ = t.group;
    win_->view().showClips(clips_, highlight_, group_, stays);
    if (!win_->view().picking() && !t.kept) win_->view().followSelection();
  } else if (!same) {
    glide_ = up();  // on show: it changes over
    clips_.assign(t.clips.begin(), t.clips.end());
    highlight_ = t.highlight;
    group_ = t.group;
    closed_ = placed_ = moved_ = wasHidden_ = filled_ = false;
    ctx_.setSampleDocked(false);
  } else if (pressed) {
    closed_ = false;
  }
  const bool wanted = wanted_;
  if (wanted) {
    closed_ = false;
    ctx_.setSampleDocked(false);
  }
  if (closed_ || ctx_.sampleDocked()) return;
  if (win_ == nullptr && t.kept && !wanted) return;  // nothing audio is selected: only one that is up stays
  const bool held = t.pressed || t.hidden;
  if (t.hidden) wasHidden_ = true;
  if (held && (!up() || !placed_)) return up() ? void() : conceal();  // it opens at the release
  wanted_ = false;  // (once: no room for it docks the panel)
  if (t.region.empty() && !placed_ && !up() && !wanted) return conceal();  // out of view: a window not there yet waits
  const bool dragged = !held && std::exchange(wasHidden_, false);
  if (!placed_ || win_ == nullptr) place(t, true);
  else if (!held && !moved_ && !ctx_.viewPrefs().clipWindowPlaced && !win_->moving() && !win_->resizing() && (dragged || overlap(win_->rect(), t.clear))) place(t, false);
  if (win_ == nullptr) return;
  const Rgba c = colour();
  if (!clips_.empty()) win_->setColour(c);
  win_->setEmpty(clips_.empty());
  retitle();
  if (t.region.empty()) {
    lens_.clear();
    glide_ = false;
    return reveal();
  }
  // (A window just opened or moved has its rect after the next layout, which brings us here again.)
  const FloatingWindow::Geometry& g = win_->geometry();
  const float sc = tree_.scale();
  const IRect asked{static_cast<int32_t>(std::lround(g.x * sc)), static_cast<int32_t>(std::lround(g.y * sc)),
                    static_cast<int32_t>(std::lround(g.w * sc)), static_cast<int32_t>(std::lround(g.h * sc))};
  lens_.join(t.region, win_->rect().empty() ? asked : win_->rect(), c, std::exchange(glide_, false) || dragged);
  if (!lens_.growing()) reveal();
}

void SampleWindows::hide() {
  if (clips_.empty() && win_ == nullptr) return;
  clips_.clear();
  highlight_.reset();
  group_.reset();
  serial_ = 0;
  closed_ = placed_ = moved_ = wasHidden_ = filled_ = focusNext_ = glide_ = wanted_ = false;
  close();
  ctx_.setSampleDocked(false);
}

void SampleWindows::focus() {
  focusNext_ = true;
  if (shown()) reveal();
}

void SampleWindows::reveal() {
  if (win_ == nullptr) return;
  win_->setVisible(true);
  if (!focusNext_) return;
  focusNext_ = false;
  tree_.layoutNow();
  if (Widget* w = win_->view().find(win_->view().grouped() ? "group/tile-1" : win_->view().several() ? "audio-box/props/clip/transpose" : "sample")) tree_.setFocus(w);
}

void SampleWindows::conceal() {
  lens_.clear();
  glide_ = false;
  if (win_) win_->setVisible(false);
}

Rgba SampleWindows::colour() const {
  const doc::AudioClip* c = clips_.empty() ? nullptr : clip_edits::findAudioClip(*ctx_.doc(), clips_.front());
  return c ? hex(c->colour.rgb) : Rgba{};
}

void SampleWindows::retitle() {
  if (clips_.empty()) {
    win_->setTitle("Sample");
    win_->setNote({});
    return;
  }
  if (group_ && !win_->view().groupClips().empty()) {
    const AudioClipView& v = win_->view();
    const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), v.groupClips().front().track);
    const std::string track = t ? t->name : std::string();
    if (const doc::AudioClip* c = v.active() ? clip_edits::findAudioClip(*ctx_.doc(), *v.active()) : nullptr) {
      win_->setTitle(track + " \xC2\xB7 " + (c->name.empty() ? std::string("Clip") : c->name));
      win_->setNote("Edits this clip \xC2\xB7 All: every clip shown");
    } else if (const size_t n = v.chosen().size(); n > 0) {  // ZW.7
      win_->setTitle(track + " \xC2\xB7 " + std::to_string(n) + " of " + std::to_string(v.groupClips().size()) + " clips");
      win_->setNote("Edits these " + std::to_string(n) + " \xC2\xB7 All: every clip shown");
    } else {
      win_->setTitle(track + " \xC2\xB7 " + std::to_string(v.groupClips().size()) + " clips");
      win_->setNote("Every change applies to all of them \xC2\xB7 click one to edit it alone");
    }
    return;
  }
  if (clips_.size() > 1) {
    win_->setTitle(std::to_string(clips_.size()) + " audio clips");
    win_->setNote("Every change applies to all of them");
    return;
  }
  const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), clips_.front().track);
  const doc::AudioClip* c = clip_edits::findAudioClip(*ctx_.doc(), clips_.front());
  if (t == nullptr || c == nullptr) return;
  win_->setTitle(t->name + " \xC2\xB7 " + (c->name.empty() ? std::string("Clip") : c->name));
  win_->setNote((highlight_ ? std::string("Edits apply to the whole clip \xC2\xB7 ") : std::string()) + win_->view().fileLine());
}

void SampleWindows::place(const Target& t, bool grow) {
  const bool compact = clips_.size() > 1 && !group_, live = up();  // live: it changes over, in place where it can
  std::optional<IRect> current;
  if (live && !rehome_) current = win_->rect();
  std::optional<ViewContext::EditorPlace> notes;  // the piano roll's window was there: this one takes its place
  if (!live && (notes = ctx_.takeEditorPlace(ViewContext::EditorSlot::Notes)) && !rehome_) current = notes->window;
  rehome_ = false;
  if (win_ == nullptr) open();
  if (!filled_) win_->view().showClips(clips_, highlight_, group_);
  filled_ = true;
  const float sc = tree_.scale();
  auto dev = [sc](float v) { return static_cast<int32_t>(std::lround(v * sc)); };
  const Widget* bodyW = tree_.find("main/body");
  EditorPlacing q;
  q.all = overlay_.rect();
  q.area = bodyW ? bodyW->rect() : q.all;
  q.lanes = t.lanes;
  q.clear = t.clear;
  q.pressX = t.pressX;
  q.least = {dev(SampleWindow::kMinW), dev(SampleWindow::kMinH)};
  q.scale = sc;
  q.current = current;
  if (compact) {
    q.compact = true;
    q.size = {dev(win_->view().cardsWidth() + 2.0f * FloatingWindow::kEdge), dev(SampleWindow::kCompactH)};
    q.least.h = q.size.h;
  }
  std::optional<IRect> at = placeEditor(ctx_.viewPrefs(), q);
  if (!at && live && current) {  // nowhere clear of it: it stays up where it is
    at = IRect{current->x, current->y, compact ? q.size.w : std::max(current->w, q.least.w), compact ? q.size.h : std::max(current->h, q.least.h)};
  } else if (!at && q.clear.empty()) {  // ZW.6: nothing in view to be by: over the lower part of the panels
    const ViewPrefs& p = ctx_.viewPrefs();
    const int32_t m = dev(kMargin);
    if (!compact) q.size = {std::max(q.least.w, dev(p.clipWindowW > 0.0f ? p.clipWindowW : kEditorWidth)), std::max(q.least.h, dev(p.clipWindowH > 0.0f ? p.clipWindowH : kEditorHeight))};
    const int32_t w = std::min(q.size.w, q.area.w - 2 * m), h = std::min(q.size.h, q.area.h - 2 * m);
    at = IRect{q.area.x + (q.area.w - w) / 2, q.area.bottom() - m - h, w, h};
  }
  if (!at) return dock();
  win_->setMinHeight(compact ? SampleWindow::kCompactH : SampleWindow::kMinH);
  win_->setGeometry({static_cast<float>(at->x) / sc, static_cast<float>(at->y) / sc, static_cast<float>(at->w) / sc, static_cast<float>(at->h) / sc});
  placedAt_ = win_->geometry();
  placed_ = true;
  overlay_.raise(*win_);
  if (!grow || live) return;
  if (notes) {  // the join goes on from the clip it had
    if (!notes->from.empty()) {
      lens_.join(notes->from, *at, colour());
      glide_ = true;
    }
    return;
  }
  win_->setVisible(false);
  lens_.join(t.region, *at, colour());
  lens_.grow([this, alive = std::weak_ptr<bool>(alive_)] {
    if (const auto a = alive.lock(); a && *a) reveal();
  });
}

void SampleWindows::open() {
  std::unique_ptr<AudioClipView> view(static_cast<AudioClipView*>(slot_.removeChild(docked_).release()));
  auto win = std::make_unique<SampleWindow>(overlay_.uniqueName("sample-window"), std::move(view));
  win_ = win.get();
  win_->setVisible(false);
  win_->onGeometry = [this](FloatingWindow& w) { geometryChanged(w); };
  win_->closeButton().onClick = [this] {  // ZW.6: the arrangement's next sync, at once, closes it
    ctx_.setClipWindowOpen(false);
    hide();
  };
  win_->onHome = [this] {
    ViewPrefs p = ctx_.viewPrefs();
    p.clipWindowPlaced = moved_ = placed_ = false;
    rehome_ = true;
    ctx_.setViewPrefs(p);
    if (win_) win_->invalidateArrange();  // (the arrangement places it after the layout)
  };
  OverlayOptions o = FloatingWindow::floatingOptions({}, tree_.scale());
  o.onClosed = [this, alive = std::weak_ptr<bool>(alive_)] {
    if (const auto a = alive.lock(); a && *a) onClosed();
  };
  overlay_.open(std::move(win), std::move(o));
}

void SampleWindows::close() {
  if (win_ == nullptr) return;
  closing_ = true;
  overlay_.close(*win_);
  closing_ = false;
}

void SampleWindows::onClosed() {
  if (win_ == nullptr) return;
  // The panel goes home (alive throughout), on the detail clip again.
  slot_.addChild(win_->removeChild(docked_));
  win_ = nullptr;
  docked_.clearClips();
  lens_.clear();
  placed_ = moved_ = filled_ = false;
  if (!closing_) closed_ = true;
}

// Nothing around the highlight has room for it: the docked panel, for as long as this selection lasts.
void SampleWindows::dock() {
  close();
  ctx_.setSampleDocked(true);
  ctx_.setDetailMode(DetailMode::Clip);
}

void SampleWindows::geometryChanged(const FloatingWindow& w) {
  moved_ = true;
  const FloatingWindow::Geometry was = std::exchange(placedAt_, w.geometry());
  keepEditorGeometry(ctx_, was, w.geometry(), clips_.size() > 1 && !group_);
}

void focusArrangement(UiTree& tree) {
  if (Widget* w = tree.find("main/body/top/track-area/arrangement")) tree.setFocus(w);
}

SampleWindows* sampleWindows(const Shell& shell) {
  auto* h = dynamic_cast<SampleWindowsHost*>(shell.slot(ShellSlot::ClipDetail).find("sample-windows"));
  return h ? h->windows.get() : nullptr;
}

AudioClipView& installAudioClipView(Shell& shell) {
  AudioClipView& view = shell.slot(ShellSlot::ClipDetail).add<AudioClipView>(shell.context());
  shell.slot(ShellSlot::ClipDetail).add<SampleWindowsHost>(shell, view);
  return view;
}

}  // namespace pq::views
