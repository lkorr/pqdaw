// GL.2: a band block face hosting a ui::UiTree when opened (tree_face.h; factored out of tuning_face.cpp).

#include "tree_face.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "pq/ui/atlas.h"
#include "pq/ui/controls.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/ui/tile_atlas.h"

namespace pq::views::project_patch {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

std::optional<Rect> TreeFace::worldRectOf(const ui::Widget& w) const noexcept {
  if (panel_ == nullptr || layScale_ == 0.0f) return std::nullopt;
  const ui::IRect r = w.rect();
  return Rect{static_cast<float>(r.x) / layScale_, static_cast<float>(r.y) / layScale_, static_cast<float>(r.right()) / layScale_,
              static_cast<float>(r.bottom()) / layScale_};
}

void TreeFace::paintJacks(ui::FacePainter& p, const FaceEnv& env) const {
  const ui::Theme& th = *env.theme;
  for (const FaceJack& j : env.jacks) {
    if (!j.visible) continue;
    const Vec2 c = j.at;  // on the edge itself
    p.disc(c, 3.4f, th.face.jack);
    p.ring(c, 2.75f, 1.1f, th.face.jackRing);
    p.disc(c, 1.25f, j.connected ? th.circuit.wireNotes : ui::mulAlpha(th.face.jackRing, 0.35f));
  }
}

void TreeFace::paintLive(ui::FacePainter& p, const FaceEnv& env) {
  awaiting_ = 0;
  if (parked_) {  // on screen again: its tree catches up at the next update
    parked_ = false;
    if (host_ != nullptr) host_->faceNeedsUpdate(*this);
  }
  if (env.theme == nullptr) return;
  const ui::Theme& th = *env.theme;
  if (open_) paintOpen(p, env);
  else paintClosed(p, th);
  if (env.selected || env.hovered) {
    const float sc = p.transform().scale;
    const Vec2 o = p.transform().origin;
    const float t = std::max(1.0f, std::round((env.selected ? 2.0f : 1.0f) * env.uiScale));
    p.drawList().addRectStroke({std::round(o.x) - t, std::round(o.y) - t, std::round(o.x + size_.x * sc) + t, std::round(o.y + size_.y * sc) + t},
                               env.selected ? th.circuit.selected : th.circuit.hover, t);
  }
}

int32_t TreeFace::hitTest(Vec2 local, float /*pxPerUnit*/) const noexcept {
  if (local.x < 0.0f || local.y < 0.0f || local.x > size_.x || local.y > size_.y) return kNone;
  if (!open_ || layScale_ == 0.0f) return kFrame;  // closed: the block (a double-click opens it)
  const ui::Widget* w = tree_.hitTest(toPanel(local));
  if (w == nullptr || w == panel_ || frameWidget(*w)) return kFrame;
  return 0;
}

bool TreeFace::onPointer(const FacePointer& e) {
  if (!open_ || layScale_ == 0.0f) return false;
  ui::PointerEvent pe;
  pe.mods = e.mods;
  pe.clickCount = e.clicks;
  // A drag reads the pointer's movement in device px (at most 1:1 with the panel's px): a slider laid out at kMinScale
  // and drawn smaller moves as it does at its own scale; zoomed in past kMaxScale it follows the pointer.
  auto dragPos = [&](Vec2 device) {
    const float f = downK_ >= 1.0f ? 1.0f / downK_ : 1.0f;
    return Vec2{downPanel_.x + (device.x - downDevice_.x) * f, downPanel_.y + (device.y - downDevice_.y) * f};
  };
  switch (e.kind) {
    case FacePointer::Kind::Down: {
      pe.type = ui::PointerType::Down;
      pe.button = e.button;
      pe.pos = toPanel(e.local);
      quiet_ = true;
      tree_.update(hostNow());  // due timers first, the layout current for the hit test
      quiet_ = false;
      downPanel_ = pe.pos;
      downDevice_ = e.device;
      downK_ = e.pxPerUnit / layScale_;
      if (!tree_.dispatchPointer(pe)) {
        // Nothing took it (a right press): the release goes to the tree at once, the press is the host's (its menu).
        ui::PointerEvent up = pe;
        up.type = ui::PointerType::Up;
        (void)tree_.dispatchPointer(up);
        pressed_ = false;
        return false;
      }
      pressed_ = tree_.captured() != nullptr;
      return true;
    }
    case FacePointer::Kind::Move:
      pe.type = ui::PointerType::Move;
      pe.pos = pressed_ ? dragPos(e.device) : toPanel(e.local);
      (void)tree_.dispatchPointer(pe);
      return tree_.needsPaint();
    case FacePointer::Kind::Up:
      pe.type = ui::PointerType::Up;
      pe.button = e.button;
      pe.pos = pressed_ ? dragPos(e.device) : toPanel(e.local);
      (void)tree_.dispatchPointer(pe);
      pressed_ = false;
      return true;
    case FacePointer::Kind::Leave:
      pe.type = ui::PointerType::Leave;
      (void)tree_.dispatchPointer(pe);
      return tree_.needsPaint();
    case FacePointer::Kind::Wheel: {
      if (!wheelToTree(toPanel(e.local))) return false;
      pe.type = ui::PointerType::Wheel;
      pe.pos = toPanel(e.local);
      pe.wheel = e.wheel;
      tree_.setNow(hostNow());
      (void)tree_.dispatchPointer(pe);
      return true;
    }
  }
  return false;
}

bool TreeFace::onKey(const ui::KeyEvent& e) {
  if (!open_ || tree_.focus() == nullptr || e.key == ui::key::kTab) return false;
  const ui::KeyResult r = tree_.dispatchKey(e);
  return r == ui::KeyResult::Widget || r == ui::KeyResult::TextSwallowed;
}

ui::Cursor TreeFace::cursor(int32_t part) const noexcept {
  if (!open_ || (part < 0 && !dragging())) return ui::Cursor::Inherit;
  const ui::Cursor c = tree_.cursor();
  return c == ui::Cursor::Arrow ? ui::Cursor::Inherit : c;
}

void TreeFace::describe(int32_t part, std::string& title, std::string& body) const {
  if (open_ && part >= 0) {
    const ui::InfoText t = ui::infoFor(tree_.hovered());
    title.assign(t.title);
    body.assign(t.body);
    if (!title.empty()) return;
  }
  describeBlock(title, body);
}

bool TreeFace::setHoveredPart(int32_t part) noexcept {
  bool changed = Face::setHoveredPart(part);
  if (open_ && part == kNone && !pressed_) {
    ui::PointerEvent pe;
    pe.type = ui::PointerType::Leave;
    (void)tree_.dispatchPointer(pe);
    changed = changed || tree_.needsPaint();
  }
  return changed;
}

void TreeFace::attach(FaceHost* host) {
  host_ = host;
  if (host_ != nullptr && panel_ != nullptr && layScale_ > 0.0f) startClocks();
}

bool TreeFace::update(double now) {
  if (!open_ || parked_) return false;
  // Two repaints asked for and neither painted: off screen (scrolled away, the view hidden). Park until painted.
  if (awaiting_ >= 2) {
    parked_ = true;
    return false;
  }
  quiet_ = true;
  tree_.update(now);
  quiet_ = false;
  const bool dirty = tree_.needsPaint();
  if (dirty) ++awaiting_;
  return dirty;
}

bool TreeFace::movedRects(std::vector<ui::Rect>& out) {
  if (!open_ || layScale_ <= 0.0f || tree_.damage().full()) return false;
  ui::IRect rs[ui::Damage::kMaxRects];
  int64_t area = 0;
  const uint32_t n = tree_.damageRects(rs, area);
  if (n == 0) return false;
  const float k = 1.0f / layScale_;  // panel px -> world units
  for (uint32_t i = 0; i < n; ++i)
    out.push_back({static_cast<float>(rs[i].x) * k, static_cast<float>(rs[i].y) * k, static_cast<float>(rs[i].right()) * k,
                   static_cast<float>(rs[i].bottom()) * k});
  return true;
}

double TreeFace::nextWake() const noexcept {
  if (!open_ || parked_) return std::numeric_limits<double>::infinity();
  if (tree_.framesRequested()) return -std::numeric_limits<double>::infinity();
  return tree_.nextWakeTime();
}

bool TreeFace::needsPrepare(float pxPerUnit) const noexcept {
  if (!open_) return false;
  if (clampScale(pxPerUnit) != layScale_) return true;
  const ui::PaintResources* hr = hostResources();  // a theme reload, another text system: fonts again
  return hr != nullptr && (from_.text != hr->text || from_.theme != hr->theme || from_.tiles != hr->tiles);
}

ui::IRect TreeFace::toHost(const ui::IRect& r) const noexcept {
  const float k = layScale_ > 0.0f ? lastScale_ / layScale_ : 1.0f;
  const float x0 = std::round(lastOrigin_.x + static_cast<float>(r.x) * k), y0 = std::round(lastOrigin_.y + static_cast<float>(r.y) * k);
  const float x1 = std::round(lastOrigin_.x + static_cast<float>(r.right()) * k), y1 = std::round(lastOrigin_.y + static_cast<float>(r.bottom()) * k);
  return {static_cast<int32_t>(x0), static_cast<int32_t>(y0), static_cast<int32_t>(x1 - x0), static_cast<int32_t>(y1 - y0)};
}

const ui::PaintResources* TreeFace::hostResources() const noexcept {
  const ui::Widget* w = hostWidget();
  return w != nullptr && w->tree() != nullptr ? w->tree()->resources() : nullptr;
}

double TreeFace::hostNow() const noexcept {
  const ui::Widget* w = hostWidget();
  return w != nullptr && w->tree() != nullptr ? w->tree()->now() : 0.0;
}

bool TreeFace::layoutAt(float s) {
  s = clampScale(s);
  const ui::PaintResources* hr = hostResources();
  const bool sameRes = hr == nullptr || (from_.text == hr->text && from_.theme == hr->theme && from_.tiles == hr->tiles);
  if (s == layScale_ && sameRes) return false;
  if (hr != nullptr) from_ = *hr;
  res_ = hr != nullptr ? *hr : ui::PaintResources{};
  res_.uiFonts = nullptr;
  ui::UiScale us;
  us.factor = s;  // not UiScale's window range: a canvas zooms past it (fonts stay within the text system's sizes)
  if (res_.text != nullptr && res_.theme != nullptr) {
    // Faces 0 and 1 are the UI's regular and semibold faces (pq/ui/scene_textures.h loads them first, in that order).
    if (auto f = ui::resolveThemeFonts(*res_.text, 0, 1, *res_.theme, us)) {
      fonts_ = *f;
      res_.uiFonts = &fonts_;
    } else {
      res_.text = nullptr;  // no glyphs rather than a font that does not exist
    }
  }
  tree_.setResources(&res_);
  if (ui::Widget* w = hostWidget(); w != nullptr && w->tree() != nullptr) tree_.setClipboard(&w->tree()->clipboard());
  quiet_ = true;
  tree_.setViewport(static_cast<uint32_t>(std::ceil(size_.x * s)), static_cast<uint32_t>(std::ceil(size_.y * s)), us);
  tree_.layoutNow();
  quiet_ = false;
  const bool first = layScale_ == 0.0f;
  layScale_ = s;
  recValid_ = false;
  if (first && host_ != nullptr && panel_ != nullptr) startClocks();
  return true;
}

void TreeFace::record() {
  rec_.reset(tree_.width(), tree_.height());
  quiet_ = true;
  tree_.paint(rec_, res_, hostNow());
  quiet_ = false;
  recValid_ = true;
  recTiles_ = false;
  for (const ui::DrawCmd& c : rec_.commands()) recTiles_ = recTiles_ || c.texture >= ui::kFirstTileTexture;
  recEvictions_ = res_.text != nullptr && res_.text->atlas() ? res_.text->atlas()->evictions() : 0;
}

void TreeFace::paintOpen(ui::FacePainter& p, const FaceEnv& env) {
  const float sc = p.transform().scale;
  if (layScale_ == 0.0f) (void)layoutAt(sc);  // the first paint lays out at once (later scales: prepare, settled)
  lastOrigin_ = p.transform().origin;
  lastScale_ = sc;
  if (layScale_ == 0.0f) return;
  const ui::Atlas* glyphs = res_.text != nullptr && res_.text->atlas() ? res_.text->atlas().get() : nullptr;
  // Re-record only when the panel changed (or what the recording samples may have moved: an evicted glyph page). SW.P6:
  // an animating panel (frames requested) or one sampling tiles re-records once per host frame, not once per damage
  // rect of it (nothing of the tree runs between the rects).
  const bool sameFrame = env.frame != 0 && env.frame == recFrame_;
  if (!recValid_ || tree_.needsPaint() || (!sameFrame && (tree_.framesRequested() || recTiles_)) ||
      (glyphs != nullptr && glyphs->evictions() != recEvictions_)) {
    quiet_ = true;
    tree_.layoutNow();
    quiet_ = false;
    record();
    recFrame_ = env.frame;
  }
  ui::DrawList& dl = p.drawList();
  dl.appendTransformed(rec_, lastOrigin_, sc / layScale_);
  for (const ui::DrawCmd& c : rec_.commands()) {  // the pages the recording samples stay resident this frame
    if (ui::isAtlasPageTexture(c.texture) && res_.text != nullptr && res_.text->atlas()) res_.text->atlas()->touch(c.texture - 1);
    else if (c.texture >= ui::kFirstTileTexture && res_.tiles != nullptr) res_.tiles->touch(c.texture - ui::kFirstTileTexture);
  }
  // The plate's edge over the recording (its corners: the canvas's background shows through).
  outline(p, env.theme->face.frame, 1.0f);
}

void TreeFace::outline(ui::FacePainter& p, Rgba col, float t) const {
  const float W = size_.x, H = size_.y, r = kCorner, h = t * 0.5f;
  constexpr float kPi = 3.14159265f;
  p.line({r, h}, {W - r, h}, t, col);
  p.line({r, H - h}, {W - r, H - h}, t, col);
  p.line({h, r}, {h, H - r}, t, col);
  p.line({W - h, r}, {W - h, H - r}, t, col);
  p.arc({r, r}, r - h, kPi, 1.5f * kPi, t, col);
  p.arc({W - r, r}, r - h, -0.5f * kPi, 0.0f, t, col);
  p.arc({W - r, H - r}, r - h, 0.0f, 0.5f * kPi, t, col);
  p.arc({r, H - r}, r - h, 0.5f * kPi, kPi, t, col);
}

float TreeFace::paintPlate(ui::FacePainter& p, const ui::Theme& th, std::string_view word) const {
  const float W = size_.x, H = size_.y;
  p.roundedRect({0.0f, 0.0f, W, H}, kCorner, th.face.body);
  const Vec2 sheen[2] = {{1.5f, 1.0f}, {W - 1.5f, 1.0f}};
  p.fillUnder(sheen, H * 0.5f, ui::rgba(255, 255, 255, 14), ui::rgba(255, 255, 255, 0));
  outline(p, th.face.frame, 1.0f);
  if (const doc::Track* t = doc::findTrackPtr(*ctx_.doc(), track_)) p.roundedRect({3.0f, 3.0f, W - 3.0f, 5.5f}, 1.2f, ui::hex(t->colour.rgb));
  // The letters: the UI's semibold face, stacked and spaced, a faint glow behind the column.
  const ui::PaintResources* res = hostResources();
  ui::FacePainter q = p.at(p.transform());
  q.setText(res != nullptr ? res->text : nullptr, 1);
  constexpr float kTop = 12.0f, kPitch = 8.0f, kPx = 6.5f;
  q.beginGlow();
  q.glow({W * 0.5f, kTop + kPitch * (static_cast<float>(word.size()) - 1.0f) * 0.5f}, 16.0f, ui::mulAlpha(th.face.glow, 0.35f));
  q.endGlow();
  for (size_t i = 0; i < word.size(); ++i) q.text({W * 0.5f, kTop + kPitch * static_cast<float>(i)}, word.substr(i, 1), kPx, th.face.value);
  const float ly = kTop + kPitch * static_cast<float>(word.size()) + 3.0f;
  p.line({4.0f, ly - 5.0f}, {W - 4.0f, ly - 5.0f}, 0.8f, ui::mulAlpha(th.face.ink, 0.45f));
  return ly;
}

}  // namespace pq::views::project_patch
