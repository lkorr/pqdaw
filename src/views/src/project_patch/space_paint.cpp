// SS.1: the songs around the open one, drawn (space_layer.h). A folder: its outline as a group track's, in the song's own grey, its name in the strip
// over what is in it. A song: a small island in its folder with its name; a Live Set the same in grey; the open one is the song itself with
// a line of light round it. All of it is part of the picture: it scales with it, and what gets too small to read or see is left out.
//
// Cost: space_layer.h. The names are the title face at the ground's own sizes (ground_islands.cpp has the same few), so they share its glyphs.

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

#include "../common/paint.h"
#include "ground.h"
#include "internal.h"
#include "pq/ui/lines.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "space_layer.h"

namespace pq::views::project_patch {

using graph::Point2;
using library::SongItem;
using library::SongKind;
using library::SongMap;
using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr std::array<uint32_t, 12> kNamePx{8, 10, 12, 14, 17, 20, 24, 29, 35, 42, 50, 64};
constexpr float kNameShapes = 64.0f;                    // larger ones are drawn as shapes
constexpr float kNameMin = 4.0f, kNameFull = 6.0f;      // logical px: none under that, all of it from that
constexpr float kNameTall = 0.14f, kNameGone = 0.26f;   // … of the canvas's height: paler from that, none from that
constexpr float kReadable = 9.0f;                       // a name under it is said beside the pointer too
constexpr float kClose = 200.0f;                        // an island higher than that (logical px): its outline without corners
constexpr float kPlain = 14.0f, kBox = 6.0f, kSeen = 1.2f;  // an island lower than that: a rounded box; a filled one; nothing
constexpr double kAlone = 0.25, kAloneBare = 0.12;      // of the canvas: a smaller song is drawn by its picture; without one as its ground alone
constexpr float kSameShape = 0.03f;                     // its picture is of its shape
constexpr float kOnLine = 10.0f, kOnLineMost = 26.0f;   // logical px: the letters of a name in the upper line of an island
constexpr float kNear = 0.45f, kNearer = 0.75f;         // of the canvas's height: an island's name paler from that, none from that
constexpr uint64_t kLarge = 6'000'000;                  // bytes of a song's file: the window stands still for half a second or more as it opens
constexpr float kGroundFill = 0.05f;                    // a folder's ground on what is under it
constexpr float kGone = 0.45f;                          // how much there is of what is not connected

size_t sizeStep(float size) noexcept {
  size_t i = 0;
  while (i + 1 < kNamePx.size() && static_cast<float>(kNamePx[i]) < size) ++i;
  return i;
}

bool over(const Rect& a, const Rect& b, float room) noexcept {
  return a.x1 + room >= b.x0 && a.x0 - room <= b.x1 && a.y1 + room >= b.y0 && a.y0 - room <= b.y1;
}

// The triangles of a fill, its points at o + k * p (kx, ky: a shape stretched into a box).
void paintMesh(ui::DrawList& dl, const IslandMesh& m, Vec2 o, float kx, float ky, Rgba col) {
  if (m.indices.empty() || ui::alphaOf(col) == 0) return;
  const ui::DrawList::PrimSpan p = dl.primReserveSpan(static_cast<uint32_t>(m.indices.size()), static_cast<uint32_t>(m.points.size()));
  const Vec2 uv = dl.whiteUv();
  for (size_t i = 0; i < m.points.size(); ++i) p.v[i] = {{o.x + m.points[i].x * kx, o.y + m.points[i].y * ky}, uv, col};
  for (size_t i = 0; i < m.indices.size(); ++i) p.i[i] = p.base + m.indices[i];
}

void paintGlyphs(ui::DrawList& dl, const ui::TextRun& run, float x, float y, float k, Rgba col) {
  const ui::TextureId before = dl.texture();
  for (size_t i = 0; i < run.glyphs.size();) {
    size_t to = i;
    while (to < run.glyphs.size() && run.glyphs[to].page == run.glyphs[i].page) ++to;
    dl.setTexture(ui::atlasPageTexture(run.glyphs[i].page));
    const auto n = static_cast<uint32_t>(to - i);
    const ui::DrawList::PrimSpan p = dl.primReserveSpan(6 * n, 4 * n);
    for (uint32_t g = 0; g < n; ++g) {
      const ui::GlyphQuad& q = run.glyphs[i + g];
      const float x0 = x + k * static_cast<float>(q.x0), y0 = y + k * static_cast<float>(q.y0);
      const float x1 = x0 + k * static_cast<float>(q.w), y1 = y0 + k * static_cast<float>(q.h);
      ui::Vertex* v = p.v + 4 * g;
      v[0] = {{x0, y0}, q.uv0, col};
      v[1] = {{x1, y0}, {q.uv1.x, q.uv0.y}, col};
      v[2] = {{x1, y1}, q.uv1, col};
      v[3] = {{x0, y1}, {q.uv0.x, q.uv1.y}, col};
      const uint32_t b = p.base + 4 * g;
      const uint32_t ix[] = {b, b + 1, b + 2, b, b + 2, b + 3};
      std::copy(std::begin(ix), std::end(ix), p.i + 6 * g);
    }
    i = to;
  }
  dl.setTexture(before);
}

}  // namespace

struct SpaceLayer::Paint {
  ui::PaintContext& ctx;
  const ui::Theme& th;
  Rect clip;
  double x0, y0, k;  // device px: x0 + k * world
  float us, high;    // of the canvas
  float alpha;
  Vec2 at(double x, double y) const noexcept { return {static_cast<float>(x0 + k * x), static_cast<float>(y0 + k * y)}; }
  Rect at(const SpaceRect& r) const noexcept {
    const Vec2 a = at(r.x0, r.y0), b = at(r.x1, r.y1);
    return {a.x, a.y, b.x, b.y};
  }
  Rgba tint(Rgba c, float a) const noexcept { return ui::mulAlpha(c, a * alpha); }
};

float SpaceLayer::shade() {
  if (out()) return 1.0f;
  const double song = view_.levelZoom(ProjectPatchView::Level{}), z = view_.canvas().view().zoom;
  const float much = song > 0.0 ? static_cast<float>(std::clamp((kLevelEnter - z / song) / (kLevelEnter - kLevelLeave), 0.0, 1.0)) : 0.0f;
  return arrival_ ? std::max(much, arrival_->much) : much;  // (what lay round the island goes with it)
}

bool SpaceLayer::alone() {
  if (!out() || !refresh()) return false;
  const ui::IRect r = view_.canvas().rect();
  const double k = view_.canvas().view().zoom * px();
  const SpaceRect& s = geo_.song();
  const SongPictureHead* h = open_ != kNone ? pictured(open_) : nullptr;
  const double less = h != nullptr && std::fabs(h->aspect() * s.h() / s.w() - 1.0) < kSameShape ? kAlone : kAloneBare;
  return s.w() * k < less * r.w && s.h() * k < less * r.h;
}

const SongPictureHead* SpaceLayer::pictured(uint32_t i) const {
  const ui::UiTree* const t = view_.tree();
  return t != nullptr && t->resources() != nullptr && t->resources()->images != nullptr ? space_.pictures().head(i) : nullptr;
}

bool SpaceLayer::paintOwn(ui::PaintContext& ctx) {
  const SongPictureHead* h = open_ != kNone ? pictured(open_) : nullptr;
  const SpaceRect& s = geo_.song();
  if (h == nullptr || std::fabs(h->aspect() * s.h() / s.w() - 1.0) >= kSameShape) return false;
  const ProjectCanvas& c = view_.canvas();
  const View& v = c.view();
  const double k = v.zoom * px();
  Paint p{ctx, *ctx.res.theme, ui::intersect(ctx.clip, c.rect()).toRect(), c.rect().x - v.x * k, c.rect().y - v.y * k, k, ctx.scale.factor, static_cast<float>(c.rect().h), 1.0f};
  const Rect d = p.at(s);
  const SongPictures::Shown pic = space_.pictures().shown(open_, (d.x1 - d.x0) * static_cast<float>(h->levels[0].w) / (h->island.x1 - h->island.x0), *ctx.res.images);
  if (pic.texture == 0) return false;
  paintPicture(p, pic, d, 1.0f);
  return true;
}

void SpaceLayer::paint(ui::PaintContext& ctx) {
  const float much = shade();
  const ProjectCanvas& c = view_.canvas();
  const ui::IRect clip = ui::intersect(ctx.clip, c.rect());
  if (much <= 0.0f && std::exchange(looked_, false)) space_.pictures().rest();
  if (much <= 0.0f || clip.empty() || !refresh()) return;
  seen_.clear();
  const View& v = c.view();
  const double k = v.zoom * px();
  Paint p{ctx, *ctx.res.theme, clip.toRect(), c.rect().x - v.x * k, c.rect().y - v.y * k, k, ctx.scale.factor, static_cast<float>(c.rect().h),
          much * (space_.state() == SongSpace::State::Missing ? kGone : 1.0f)};
  paintFolder(p, geo_.root());
  sawPictures();
}

void SpaceLayer::paintFolder(Paint& p, uint32_t i) {
  const SpaceRect r = rectNow(i);
  const Rect d = p.at(r);
  const float high = std::min(d.x1 - d.x0, d.y1 - d.y0) / p.us;
  if (r.empty() || high < kSeen || !over(d, p.clip, 4.0f * p.us)) return;
  const Level l{Level::Kind::Folder, i};
  const bool lit = hover_ == l;
  const Rgba line = ui::lerp(p.th.circuit.background, p.th.text.primary, 0.8f);
  if (high < kPlain) {
    p.ctx.dl.addRoundedRectFilled(d, 0.3f * high * p.us, p.tint(line, lit ? 0.35f : 0.2f));
    return;
  }
  const SpaceFrame f = frameNow(i);
  const std::shared_ptr<const SpaceGeo::Shape>& now = geo_.shape(i);
  const std::shared_ptr<const SpaceGeo::Shape>* was = glide_.on && i < glide_.shapes.size() && glide_.shapes[i] != nullptr && glide_.shapes[i] != now ? &glide_.shapes[i] : nullptr;
  if (was != nullptr) paintOutline(p, **was, f, 1.0f - glide_.at, lit);  // the one into the other
  paintOutline(p, *now, f, was != nullptr ? glide_.at : 1.0f, lit);

  // Its name, and by date the headings.
  const auto name = [&](const SpaceGeo::Shape& s, float a) {
    const float size = static_cast<float>(f.k * p.k) * s.nameSize;
    const float seen = std::clamp((size / p.us - kNameMin) / (kNameFull - kNameMin), 0.0f, 1.0f) * std::clamp((kNameGone - size / p.high) / (kNameGone - kNameTall), 0.0f, 1.0f);
    if (seen * a <= 0.0f) return;
    const Vec2 at = p.at(f.ox + f.k * s.nameX, f.oy + f.k * s.nameY);
    (void)text(p, map()[i].name, at.x, at.y, size, p.tint(p.th.text.primary, seen * a));
  };
  if (was != nullptr) name(**was, 1.0f - glide_.at);
  name(*now, was != nullptr ? glide_.at : 1.0f);
  const float letters = static_cast<float>(f.k * p.k) * SongMap::kHeadingH, seen = std::clamp((letters / p.us - kNameMin) / (kNameFull - kNameMin), 0.0f, 1.0f);
  if (seen > 0.0f)
    for (const library::SongHeading& h : map()[i].headings) {
      const Vec2 at = p.at(f.ox + f.k * h.x, f.oy + f.k * h.y);
      (void)text(p, h.text, at.x, at.y, letters, p.tint(p.th.text.secondary, seen * (was != nullptr ? glide_.at : 1.0f)));
    }
  if (map()[i].songs == 0 && map()[i].items.empty()) {
    const Vec2 at = p.at(r.cx(), r.y0 + 0.62 * r.h());
    (void)text(p, "empty", at.x, at.y, 0.7f * static_cast<float>(f.k * p.k) * now->nameSize, p.tint(p.th.text.disabled, 1.0f), true);
  }

  for (const uint32_t c : map()[i].items) {
    if (!map()[c].shown || c == open_ || (mode_ == Mode::Drag && c == item_)) continue;
    if (map()[c].kind == SongKind::Folder) paintFolder(p, c);
    else paintSong(p, c, 1.0f);
  }
  // Held with the open song in it, whose blocks are drawn over all of this: on top of its neighbours, but under those.
  if (mode_ == Mode::Drag && on_ == i && item_ != open_ && contains(item_, open_)) paintFolder(p, item_);
}

void SpaceLayer::paintOutline(Paint& p, const SpaceGeo::Shape& s, const SpaceFrame& f, float alpha, bool lit) {
  const IslandOutline& o = s.outline;
  if (o.empty() || alpha <= 0.0f) return;
  static constexpr std::array<float, IslandOutline::kMaxLines> kLine{0.95f, 0.42f, 0.22f, 0.12f};  // as an island's in the song
  const float k = static_cast<float>(f.k * p.k);
  const Vec2 at = p.at(f.ox, f.oy);
  const Rgba col = ui::lerp(p.th.circuit.background, p.th.text.primary, 0.8f);
  const float high = std::min(o.bounds.x1 - o.bounds.x0, o.bounds.y1 - o.bounds.y0) * k / p.us;
  paintMesh(p.ctx.dl, s.fill, at, k, k, p.tint(col, (lit ? 0.11f : kGroundFill) * alpha));
  for (uint32_t i = o.lines; i-- > 0;) {
    const float apart = i == 0 ? 1.0f : std::clamp((high - 60.0f) / 80.0f, 0.0f, 1.0f);  // (the fainter ones only of a large one)
    if (apart <= 0.0f) continue;
    const std::span<const Point2> l = o.line(i);
    pts_.clear();
    const float least = 0.36f * p.us * p.us;  // points nearer than that to the last: left out
    for (size_t q = 0; q < l.size(); ++q) {
      const Vec2 v{at.x + l[q].x * k, at.y + l[q].y * k};
      if (!pts_.empty() && q + 1 < l.size() && (v.x - pts_.back().x) * (v.x - pts_.back().x) + (v.y - pts_.back().y) * (v.y - pts_.back().y) < least) continue;
      pts_.push_back(v);
    }
    const float w = i == 0 ? std::clamp(3.4f * k, 1.0f * p.us, 2.4f * p.us) * (lit ? 1.6f : 1.0f) : p.us;
    stroke(p, pts_, p.tint(col, kLine[i] * apart * alpha), w);
  }
}

// The stretches of a closed line that are in sight.
void SpaceLayer::stroke(Paint& p, std::span<const Vec2> l, Rgba col, float w) {
  if (l.size() < 3 || ui::alphaOf(col) == 0) return;
  const float room = 2.0f * w + 2.0f;
  const auto seen = [&](size_t i) {
    const Vec2 a = l[i], b = l[i + 1];
    return over({std::min(a.x, b.x), std::min(a.y, b.y), std::max(a.x, b.x), std::max(a.y, b.y)}, p.clip, room);
  };
  for (size_t i = 0; i + 1 < l.size();) {
    if (!seen(i)) {
      ++i;
      continue;
    }
    size_t to = i + 1;
    while (to + 1 < l.size() && seen(to)) ++to;
    const size_t a = i > 0 ? i - 1 : i, b = std::min(to + 1, l.size() - 1);  // (its joins as in the whole line)
    ui::smoothPolyline(p.ctx.dl, l.subspan(a, b - a + 1), col, w);
    i = to + 1;
  }
}

void SpaceLayer::paintSong(Paint& p, uint32_t i, float alpha) {
  if (glide_.on && (i >= glide_.rects.size() || glide_.rects[i].empty())) alpha *= glide_.at;  // (it was not there)
  paintIsland(p, i, rectNow(i), alpha);
}

// What it wants of the pictures, with the open song's; nothing of them is read or drawn in here.
void SpaceLayer::sawPictures() {
  const ui::IRect r = view_.canvas().rect();
  if (open_ != kNone && (out() || arrival_)) {
    const SongPictureHead* h = space_.pictures().head(open_);
    const auto w = static_cast<float>(geo_.song().w() * view_.canvas().view().zoom * px());
    seen_.push_back({open_, h != nullptr ? w * static_cast<float>(h->levels[0].w) / (h->island.x1 - h->island.x0) : w});
  }
  more();
  const ViewPrefs& prefs = view_.context().viewPrefs();
  // In the canvas's shape, and no smaller than kLeast: a small window can be a large one next.
  constexpr double kLeast = 1600.0;
  const double by = std::max(1.0, kLeast / std::max(r.w, r.h));
  space_.pictures().look(map(), seen_, {prefs.theme, prefs.themeParts, prefs.islandOrder},
                         {static_cast<uint32_t>(std::lround(r.w * by)), static_cast<uint32_t>(std::lround(r.h * by)), static_cast<float>(px() * by), static_cast<float>(px())});
  looked_ = true;
}

void SpaceLayer::more() {
  if (!space_.pictures().coming()) return;
  again_ = true;
  view_.requestFrame();
}

void SpaceLayer::paintPicture(Paint& p, const SongPictures::Shown& pic, const Rect& d, float alpha) {
  const SongPictureHead& h = *pic.head;
  const float kx = (d.x1 - d.x0) / (h.island.x1 - h.island.x0), ky = (d.y1 - d.y0) / (h.island.y1 - h.island.y0);
  const Rect all{d.x0 - h.island.x0 * kx, d.y0 - h.island.y0 * ky, d.x0 + (static_cast<float>(h.levels[0].w) - h.island.x0) * kx, d.y0 + (static_cast<float>(h.levels[0].h) - h.island.y0) * ky};
  const auto a = static_cast<uint32_t>(std::lround(255.0f * std::clamp(alpha * p.alpha, 0.0f, 1.0f)));
  if (a == 0) return;
  const ui::BlendMode before = p.ctx.dl.blend();
  p.ctx.dl.setBlend(ui::BlendMode::Premultiplied);
  p.ctx.dl.addImage(pic.texture, all, {pic.uv.x0, pic.uv.y0}, {pic.uv.x1, pic.uv.y1}, ui::rgba(a, a, a, a));
  p.ctx.dl.setBlend(before);
}

// The line round a song's island, as it lies in `d`: its Master's, or a plain one.
void SpaceLayer::outlineOf(uint32_t i, const Rect& d, bool close, std::vector<Vec2>& to) const {
  const SongPictureHead* h = pictured(i);
  to.clear();
  for (const Point2 q : h != nullptr && h->outline.size() > 2 ? h->outline : SpaceGeo::songShape(map()[i].key, close).line) to.push_back({d.x0 + q.x * (d.x1 - d.x0), d.y0 + q.y * (d.y1 - d.y0)});
}

float SpaceLayer::nameSize(std::string_view name, float w, float h, float us) {
  return std::min({std::clamp(0.13f * h, kOnLine * us, kOnLineMost * us), 0.3f * h, 0.92f * w / std::max(nameEms(name), 0.1f)});
}

void SpaceLayer::paintName(Paint& p, uint32_t i, const Rect& d, std::span<const Vec2> line, float alpha) {
  const std::string& name = map()[i].name;
  const float w = d.x1 - d.x0, h = d.y1 - d.y0, size = nameSize(name, w, h, p.us);
  alpha *= std::clamp((size / p.us - kNameMin) / (kNameFull - kNameMin), 0.0f, 1.0f) * std::clamp((kNearer - h / p.high) / (kNearer - kNear), 0.0f, 1.0f);
  if (alpha <= 0.0f || line.empty()) return;
  const float wide = size * nameEms(name), x = d.x0 + std::min(0.08f * w, 0.5f * std::max(0.0f, w - wide));
  float y = d.y1;
  for (size_t q = 0; q + 1 < line.size(); ++q)
    if (std::max(line[q].x, line[q + 1].x) >= x && std::min(line[q].x, line[q + 1].x) <= x + wide) y = std::min({y, line[q].y, line[q + 1].y});
  const float by = 0.4f * size;
  p.ctx.dl.addRoundedRectFilled({x - by, y - 0.68f * size, x + wide + by, y + 0.68f * size}, 0.4f * size, p.tint(p.th.circuit.background, 0.88f * alpha));
  (void)text(p, name, x, y, size, p.tint(map()[i].kind == SongKind::LiveSet ? p.th.text.secondary : p.th.text.primary, alpha));
}

// A song from outside: its picture with its name in the upper line; while there is none, a plain island with its name.
void SpaceLayer::paintIsland(Paint& p, uint32_t i, const SpaceRect& r, float alpha) {
  const Rect d = p.at(r);
  const float w = d.x1 - d.x0, h = d.y1 - d.y0, high = h / p.us;
  if (r.empty() || high < kSeen || !over(d, p.clip, 3.0f * p.us)) return;
  SongPictures::Shown pic;
  float much = 0.0f;  // of its picture
  if (map()[i].kind != SongKind::Folder) {
    const SongPictureHead* const head = pictured(i);
    const float wide = head != nullptr ? w * static_cast<float>(head->levels[0].w) / (head->island.x1 - head->island.x0) : w;
    if (p.ctx.res.images != nullptr) seen_.push_back({i, wide});
    if (head != nullptr && high > kBox) pic = space_.pictures().shown(i, wide, *p.ctx.res.images);
    if (pic.texture != 0) much = pic.much * std::clamp((high - kBox) / (kPlain - kBox), 0.0f, 1.0f);  // (a few pixels high: a box is easier to see)
  }
  if (much > 0.0f) {
    const bool lit = hover_ == Level{Level::Kind::Away, i} && !(flight_ && flight_->item == i), broken = whyNot(i) != nullptr;
    const bool als = map()[i].kind == SongKind::LiveSet;  // (paler: it is not one of ours yet)
    paintPicture(p, pic, d, (als ? 0.7f : 1.0f) * much * alpha);
    outlineOf(i, d, high >= kClose, pts_);
    // Small, its own line is less than a pixel wide.
    const float thin = std::clamp((90.0f - high) / 60.0f, 0.0f, 0.7f);
    if (lit || broken || thin > 0.0f)
      stroke(p, pts_, p.tint(broken ? p.th.code.error : als ? ui::lerp(p.th.circuit.background, p.th.text.primary, lit ? 0.9f : 0.5f) : ui::lerp(p.th.circuit.wireAudio, p.th.text.primary, lit ? 0.5f : 0.15f), (lit || broken ? 1.0f : thin) * much * alpha),
             (lit || broken ? 2.2f : 1.0f) * p.us);
    paintName(p, i, d, pts_, much * alpha);
    if (much >= 1.0f) return;
    alpha *= 1.0f - much;
  }
  const SongItem& it = map()[i];
  const bool lit = hover_ == Level{Level::Kind::Away, i} && !(flight_ && flight_->item == i);  // (not in the place it is handed over in)
  const bool set = it.kind == SongKind::LiveSet;
  const Rgba col = whyNot(i) != nullptr ? p.th.code.error  // SS.3: it did not open
                   : set                ? ui::lerp(p.th.circuit.background, p.th.text.primary, 0.5f)
                                        : ui::lerp(p.th.circuit.wireAudio, p.th.text.primary, 0.15f);
  const Rgba fill = p.tint(col, (set ? 0.13f : 0.17f) * (lit ? 2.0f : 1.0f) * alpha), line = p.tint(col, (set ? 0.62f : 0.9f) * alpha);
  if (high < kPlain) {
    p.ctx.dl.addRoundedRectFilled(d, 0.3f * h, high < kBox ? p.tint(col, (set ? 0.35f : 0.6f) * alpha) : fill);
    if (high >= kBox) p.ctx.dl.addRoundedRectStroke(d, 0.3f * h, line, std::max(1.0f, std::round(0.8f * p.us)));
    return;
  }
  const SpaceGeo::SongShape& s = SpaceGeo::songShape(it.key, high >= kClose);
  paintMesh(p.ctx.dl, s.fill, {d.x0, d.y0}, w, h, fill);
  pts_.clear();
  for (const Point2 q : s.line) pts_.push_back({d.x0 + q.x * w, d.y0 + q.y * h});
  stroke(p, pts_, line, std::clamp(0.022f * h, p.us, 2.4f * p.us) * (lit ? 1.7f : 1.0f));
  paintLabel(p, i, r, p.tint(set ? p.th.text.secondary : p.th.text.primary, alpha));
}

// Under the name of the song waited for: after a second, for how long. Of a large one from the start: the window can show nothing while it is laid out.
std::string SpaceLayer::word() const {
  if (!waiting()) return {};
  const SongItem& it = map()[flight_->item];
  if (it.kind == SongKind::LiveSet) return "Importing\xE2\x80\xA6";
  if (flight_->waited > 0) return "Loading\xE2\x80\xA6 " + std::to_string(flight_->waited) + " s";
  return it.key.size >= kLarge ? "Opening\xE2\x80\xA6" : std::string();
}

// The song waited for (SS.3): round its island how far it is.
void SpaceLayer::paintRing(Paint& p) {
  const uint32_t i = flight_ ? flight_->item : arrival_->item;
  const float part = flight_ ? flight_->ring : 1.0f;
  const SpaceRect r = flight_ ? rectNow(i) : SpaceRect{arrival_->at.x0, arrival_->at.y0, arrival_->at.x1, arrival_->at.y1};
  const Rect d = p.at(r);
  const float h = d.y1 - d.y0;
  if (r.empty() || h / p.us < kPlain || !over(d, p.clip, 6.0f * p.us)) return;
  std::vector<Vec2> line;
  outlineOf(i, d, h / p.us >= kClose, line);
  const auto at = [&](size_t q) { return line[q]; };
  float all = 0.0f;
  for (size_t q = 1; q < line.size(); ++q) all += std::hypot(at(q).x - at(q - 1).x, at(q).y - at(q - 1).y);
  pts_.clear();
  float left = part * all;
  for (size_t q = 0; q < line.size() && left > 0.0f; ++q) {
    const Vec2 v = at(q);
    if (!pts_.empty()) {
      const Vec2 u = pts_.back();
      const float step = std::hypot(v.x - u.x, v.y - u.y);
      if (step > left) {
        pts_.push_back({u.x + (v.x - u.x) * left / step, u.y + (v.y - u.y) * left / step});
        break;
      }
      left -= step;
    }
    pts_.push_back(v);
  }
  stroke(p, pts_, p.tint(p.th.accent.primary, 0.22f), 6.0f * p.us);
  stroke(p, pts_, p.tint(p.th.accent.primary, 1.0f), std::clamp(0.022f * h, 1.6f * p.us, 3.0f * p.us));
  const std::string said = word();
  if (said.empty()) return;
  if (pictured(i) != nullptr) {  // over its picture
    const float letters = std::clamp(0.05f * h, 14.0f * p.us, 26.0f * p.us), wide = letters * nameEms(said), x = 0.5f * (d.x0 + d.x1), y = 0.5f * (d.y0 + d.y1);
    p.ctx.dl.addRoundedRectFilled({x - 0.5f * wide - letters, y - 1.1f * letters, x + 0.5f * wide + letters, y + 1.1f * letters}, 0.6f * letters, p.tint(p.th.circuit.background, 0.85f));
    (void)text(p, said, x, y, letters, p.tint(p.th.text.primary, 1.0f), true);
    return;
  }
  const SongLabel& l = labelOf(i);
  const float size = map()[i].now.h > 0.0f ? l.size * h / map()[i].now.h : 0.0f;
  const float letters = std::clamp(0.3f * size, 14.0f * p.us, 26.0f * p.us);
  (void)text(p, said, 0.5f * (d.x0 + d.x1),
             0.5f * (d.y0 + d.y1) + 0.5f * SongLabel::kLine * size * static_cast<float>(l.count) + 1.4f * letters, letters, p.tint(p.th.text.secondary, 1.0f), true);
}

// The island this song has come as, over the song, which was fitted into its place (stand()).
void SpaceLayer::paintArrival(ui::PaintContext& ctx) {
  const ProjectCanvas& c = view_.canvas();
  const ui::IRect clip = ui::intersect(ctx.clip, c.rect());
  if (clip.empty() || arrival_->item >= map().items().size()) return;
  Paint p{ctx, *ctx.res.theme, clip.toRect(), static_cast<double>(c.rect().x), static_cast<double>(c.rect().y), px(), ctx.scale.factor, static_cast<float>(c.rect().h), arrival_->much};
  const SpaceRect r{arrival_->at.x0, arrival_->at.y0, arrival_->at.x1, arrival_->at.y1};
  float clear = 1.0f;  // of the folders' grounds under it (paintOutline)
  for (uint32_t f = map()[arrival_->item].parent; f != kNone; f = map()[f].parent) clear *= 1.0f - kGroundFill;
  const Rect d = p.at(r);
  // A picture lies on the song line by line: there the ground under it goes sooner, or everything would get darker and light again.
  const bool same = pictured(arrival_->item) != nullptr;
  ctx.dl.addRectFilled({d.x0 - p.us, d.y0 - p.us, d.x1 + p.us, d.y1 + p.us},
                       p.tint(ui::lerp(p.th.circuit.background, ui::lerp(p.th.circuit.background, p.th.text.primary, 0.8f), 1.0f - clear), same ? arrival_->much * arrival_->much : 1.0f));
  paintIsland(p, arrival_->item, r, 1.0f);
  paintRing(p);
  more();
}

const SongLabel& SpaceLayer::labelOf(uint32_t i) {
  if (labelsOf_ != map().version() || labels_.size() != map().items().size()) {
    labels_.assign(map().items().size(), {});
    labelsOf_ = map().version();
  }
  SongLabel& l = labels_[i];
  if (l.count == 0) l = labelFor(map()[i].name, map()[i].now.w, map()[i].now.h);
  return l;
}

void SpaceLayer::paintLabel(Paint& p, uint32_t i, const SpaceRect& r, Rgba col) {
  const SongLabel& l = labelOf(i);
  const float box = map()[i].now.h;
  if (l.count == 0 || !(box > 0.0f)) return;
  const float size = l.size * static_cast<float>(std::min(r.h() * p.k / box, r.w() * p.k / map()[i].now.w));
  const float seen = std::clamp((size / p.us - kNameMin) / (kNameFull - kNameMin), 0.0f, 1.0f);
  if (seen <= 0.0f) return;
  const Vec2 mid = p.at(r.cx(), r.cy());
  const float step = SongLabel::kLine * size, y0 = mid.y - 0.5f * step * static_cast<float>(l.count - 1);
  for (uint32_t k = 0; k < l.count; ++k) (void)text(p, l.lines[k], mid.x, y0 + step * static_cast<float>(k), size, ui::mulAlpha(col, seen), true);
}

void SpaceLayer::paintOver(ui::PaintContext& ctx) {
  const ProjectCanvas& c = view_.canvas();
  const ui::IRect clip = ui::intersect(ctx.clip, c.rect());
  if (arrival_) return paintArrival(ctx);
  if (!out() || clip.empty() || !refresh()) return;
  const View& v = c.view();
  const double k = v.zoom * px();
  Paint p{ctx, *ctx.res.theme, clip.toRect(), c.rect().x - v.x * k, c.rect().y - v.y * k, k, ctx.scale.factor, static_cast<float>(c.rect().h), 1.0f};

  // The open song: a line of light round it, and while it is small its name.
  const Rect d = p.at(geo_.song());
  const float high = std::min(d.x1 - d.x0, d.y1 - d.y0) / p.us;
  if (high >= kSeen && over(d, p.clip, 6.0f * p.us)) {
    const Rgba light = p.th.accent.primary;
    const ProjectPatch& pp = view_.patch();
    if (high < kPlain || pp.master >= pp.islands.size() || pp.islands[pp.master].outline.empty()) {
      ctx.dl.addRoundedRectStroke({d.x0 - p.us, d.y0 - p.us, d.x1 + p.us, d.y1 + p.us}, 0.3f * high * p.us, light, 1.5f * p.us);
    } else {
      const std::span<const Point2> l = c.islandNow(pp.master).outline.line(0);
      pts_.clear();
      for (size_t q = 0; q < l.size(); ++q) {
        const Vec2 at = p.at(l[q].x, l[q].y);
        if (!pts_.empty() && q + 1 < l.size() && std::hypot(at.x - pts_.back().x, at.y - pts_.back().y) < 1.5f * p.us) continue;
        pts_.push_back(at);
      }
      stroke(p, pts_, ui::mulAlpha(light, 0.22f), 6.0f * p.us);
      stroke(p, pts_, light, (hover_ && !beyond(*hover_) ? 2.6f : 1.6f) * p.us);
      if (open_ != kNone) paintName(p, open_, d, pts_, 1.0f);
    }
  }
  if (mode_ == Mode::Drag && item_ < geo_.size() && !contains(item_, open_)) {  // held, over all
    const Rect at = p.at(rectNow(item_));
    const float by = 3.0f * p.us, round = 0.25f * (at.y1 - at.y0);
    ctx.dl.addRoundedRectFilled({at.x0 - by, at.y0 - by, at.x1 + by, at.y1 + by}, round, ui::mulAlpha(p.th.circuit.background, 0.75f));
    if (map()[item_].kind == SongKind::Folder) paintFolder(p, item_);
    else paintSong(p, item_, 1.0f);
  }
  if (flight_ && flight_->step >= Flight::Step::Flying && flight_->item < geo_.size()) paintRing(p);
  if (flight_ && flight_->step == Flight::Step::Asking) ctx.dl.addRectFilled(p.clip, ui::mulAlpha(p.th.circuit.background, 0.6f));  // under the card
  else if (tag_ && mode_ == Mode::None) paintTag(p);
  more();
}

// What the pointer is on, where its own name cannot be read.
void SpaceLayer::paintTag(Paint& p) {
  if (p.ctx.res.text == nullptr || p.ctx.res.uiFonts == nullptr) return;
  const Level& l = *tag_;
  const bool song = !beyond(l);
  if (!song && l.id >= geo_.size()) return;
  const Rect d = p.at(song ? geo_.song() : rectNow(l.id));
  std::string name = nameOf(l);
  float size = 0.0f;
  bool cut = false;
  if (l.kind == Level::Kind::Folder) {
    size = static_cast<float>(frameNow(l.id).k * p.k) * geo_.shape(l.id)->nameSize;
  } else if (const uint32_t i = song ? open_ : l.id; i != kNone && (song || pictured(i) != nullptr)) {
    size = nameSize(map()[i].name, d.x1 - d.x0, d.y1 - d.y0, p.us);
  } else if (i != kNone) {
    const SongLabel& at = labelOf(i);
    size = at.size * (d.y1 - d.y0) / std::max(map()[i].now.h, 1.0f);
    cut = at.cut;
  }
  if (size >= kReadable * p.us && !cut) return;
  ui::TextSystem& ts = *p.ctx.res.text;
  const ui::FontId font = p.ctx.res.uiFonts->title;
  const auto px = static_cast<float>(ts.metrics(font).pixelSize);
  const ui::TextRun run = ts.shapeTruncated(font, name, static_cast<int32_t>(420.0f * p.us));
  const float pad = std::round(6.0f * p.us), w = static_cast<float>(run.advance) + 2.0f * pad, h = std::round(px + 7.0f * p.us);
  const ui::IRect in = view_.canvas().rect();
  const float x = std::round(std::clamp(0.5f * (d.x0 + d.x1) - 0.5f * w, static_cast<float>(in.x) + 2.0f, std::max(static_cast<float>(in.x) + 2.0f, static_cast<float>(in.right()) - w - 2.0f)));
  float y = std::round(d.y0 - h - 4.0f * p.us);
  if (y < static_cast<float>(in.y) + 2.0f) y = std::min(std::round(d.y1 + 4.0f * p.us), static_cast<float>(in.bottom()) - h - 2.0f);
  p.ctx.dl.addRoundedRectFilled({x, y, x + w, y + h}, 4.0f * p.us, ui::withAlpha(p.th.surface.raised, 245));
  p.ctx.dl.addRoundedRectStroke({x, y, x + w, y + h}, 4.0f * p.us, p.th.surface.divider, std::max(1.0f, std::round(p.us)));
  ui::TextSystem::drawRun(p.ctx.dl, run, {x + pad, static_cast<float>(paint::capCentredBaseline(static_cast<int32_t>(y), static_cast<int32_t>(h), static_cast<uint32_t>(px)))}, p.th.text.primary);
}

// `size` px high letters with the middle of the capitals at y; from x, or round it. How wide it is.
float SpaceLayer::text(Paint& p, std::string_view s, float x, float y, float size, Rgba col, bool middle) {
  if (p.ctx.res.text == nullptr || p.ctx.res.uiFonts == nullptr || ui::alphaOf(col) == 0) return 0.0f;
  if (y + size < p.clip.y0 || y - size > p.clip.y1) return 0.0f;
  const float about = 1.2f * size * nameEms(s) + size;
  if (x + about < p.clip.x0 || x - (middle ? about : 0.0f) > p.clip.x1) return 0.0f;
  ui::TextSystem& ts = *p.ctx.res.text;
  if (size > kNameShapes) {
    const ui::TextOutline* shapes = nullptr;
    for (const auto& [of, o] : large_)
      if (of == s) shapes = &o;
    if (shapes == nullptr) {
      if (large_.size() >= 32) large_.erase(large_.begin());  // (a window holds a few that large)
      shapes = &large_.emplace_back(std::string(s), ts.outline(p.ctx.res.uiFonts->title, s)).second;
    }
    const float w = size * shapes->advance;
    ui::drawOutline(p.ctx.dl, *shapes, {middle ? x - 0.5f * w : x, y + 0.364f * size}, size, col);
    return w;
  }
  const size_t i = sizeStep(size);
  const Result<ui::FontId> font = ts.font(ts.faceOf(p.ctx.res.uiFonts->title), kNamePx[i]);
  if (!font) return 0.0f;
  const float k = size / static_cast<float>(kNamePx[i]);
  const ui::TextRun run = ts.shape(*font, s);
  const float w = static_cast<float>(run.advance) * k;
  paintGlyphs(p.ctx.dl, run, middle ? x - 0.5f * w : x, y + 0.364f * size, k, col);
  return w;
}

}  // namespace pq::views::project_patch
