// IS.4: the ground of Islands (ground.h): the outlines the model has (ProjectPatch::islands), each filled lighter than what is
// around it, with its fainter lines further out and its name. The names are part of the picture: they scale with it.
//
// Cost: what is drawn of an island is made once per octave of the zoom (its lines thinned out to a quarter of a pixel, its fill
// as triangles), for the islands in sight only, and kept until the scene changes. A paint writes the stretches and triangles
// inside its clip; an area wholly inside an island (a meter on a mixer) is one rect per island around it. Nothing runs by itself.
// IS.7b: while something is held on its own ground the islands around it are made anew each frame, as they will be (island_live.h).

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

#include "ground.h"
#include "internal.h"
#include "island_live.h"
#include "pq/ui/lines.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"

namespace pq::views::project_patch {

using graph::Point2;
using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

struct Style {
  float width, fill;          // of the main line (world units), of its inside (alpha)
  std::array<float, 4> line;  // alpha of each line
};
constexpr Style styleOf(Island::Look look) {
  using enum Island::Look;
  switch (look) {
    case Track: return {3.0f, 0.13f, {0.95f, 0.42f, 0.22f, 0.12f}};
    case Instrument: return {2.4f, 0.15f, {0.95f, 0.42f, 0.22f, 0.12f}};
    case Effects: return {2.4f, 0.12f, {0.95f, 0.42f, 0.22f, 0.12f}};
    case Nested: return {2.0f, 0.10f, {0.85f, 0.42f, 0.22f, 0.12f}};
    case Group: return {3.4f, 0.09f, {0.95f, 0.42f, 0.22f, 0.12f}};
    case Master: return {4.0f, 0.05f, {0.95f, 0.42f, 0.22f, 0.12f}};
  }
  return {};
}
constexpr float kChipText = 10.0f;  // the Audio In chip's letters (world units)
constexpr float kOuterFill = 0.022f, kOuterWidth = 1.3f;
// The sizes the names are rasterised at; drawn a little smaller than the next one, so that they grow evenly with the zoom. Larger
// ones are drawn as shapes: the letters of all sizes together take less than one page of the glyph atlas.
constexpr std::array<uint32_t, 12> kNamePx{8, 10, 12, 14, 17, 20, 24, 29, 35, 42, 50, 64};
constexpr float kNameShapes = 64.0f;
constexpr float kNameMin = 3.0f, kNameFull = 5.0f, kTagSize = 0.55f;  // logical px: none under that, all of it from that; of a name's size
constexpr float kNameTall = 0.14f, kNameGone = 0.26f;                 // … of the canvas's height: paler from that, none from that

// `in` without the points that lie within `off` of the line through those left (Douglas and Peucker).
void thin(std::span<const Point2> in, float off, std::vector<Point2>& out, std::vector<std::pair<uint32_t, uint32_t>>& todo,
          std::vector<uint8_t>& keep) {
  const auto n = static_cast<uint32_t>(in.size());
  if (n < 4) {
    out.insert(out.end(), in.begin(), in.end());
    return;
  }
  keep.assign(n, 0);
  keep[0] = keep[n - 1] = keep[n / 2] = 1;  // (closed: from one point to itself says nothing)
  todo.assign({{0, n / 2}, {n / 2, n - 1}});
  while (!todo.empty()) {
    const auto [a, b] = todo.back();
    todo.pop_back();
    const Point2 p = in[a], q = in[b];
    const float dx = q.x - p.x, dy = q.y - p.y, l2 = dx * dx + dy * dy;
    float worst = off * off;
    uint32_t at = 0;
    for (uint32_t i = a + 1; i < b; ++i) {
      const float t = l2 > 0.0f ? std::clamp(((in[i].x - p.x) * dx + (in[i].y - p.y) * dy) / l2, 0.0f, 1.0f) : 0.0f;
      const float ex = in[i].x - p.x - t * dx, ey = in[i].y - p.y - t * dy, d = ex * ex + ey * ey;
      if (d > worst) worst = d, at = i;
    }
    if (at == 0) continue;
    keep[at] = 1;
    todo.push_back({a, at});
    todo.push_back({at, b});
  }
  for (uint32_t i = 0; i < n; ++i)
    if (keep[i] != 0) out.push_back(in[i]);
}

class IslandsGround final : public Ground {
public:
  using Ground::Ground;

  void paint(ui::PaintContext& ctx) override {
    inside_.clear();
    const uint8_t layer = paintLayer();
    if (layer > 1) return;
    refresh();
    const ProjectPatch& pp = view_.patch();
    if (pp.master < pp.islands.size() && layer == 0) paintIsland(ctx, pp.master);
    for (uint32_t b = 0; b < pp.bands.size(); ++b)  // (a group before those in it)
      if (b != pp.master && c_.bandCarried(b) == (layer == 1)) paintIsland(ctx, b);
  }
  void paintPinned(ui::PaintContext&) override {}
  void paintLights(ui::PaintContext& ctx) override {
    const ProjectPatch& pp = view_.patch();
    refresh();
    ctx.dl.setBlend(ui::BlendMode::Additive);
    for (uint32_t b = 0; b < pp.bands.size() && b < pp.islands.size(); ++b)
      if (const float l = c_.lightOf(b); l > 0.0f) paintLight(ctx, b, l);
    ctx.dl.setBlend(ui::BlendMode::Alpha);
  }
  void paintGroups(ui::PaintContext& ctx) override {
    refresh();
    const ProjectPatch& pp = view_.patch();
    const uint8_t layer = paintLayer();
    const bool stacks = lod() != Lod::Far;
    for (uint32_t r = static_cast<uint32_t>(pp.bands.size()); r < pp.regions.size() && r < pp.islands.size(); ++r) {
      const uint32_t n = pp.regions[r].node;
      if (liftLayerOf(n) != layer) continue;
      if (!inSight(ctx, island(r))) continue;
      paintIsland(ctx, r);
      if (stacks) paintLaneTabs(ctx, n);
    }
    // Over all of them: a name may stand on its island's line.
    for (uint32_t r = 0; r < pp.regions.size() && r < pp.islands.size(); ++r)
      if ((r < pp.bands.size() ? static_cast<uint8_t>(c_.bandCarried(r) ? 1 : 0) : liftLayerOf(pp.regions[r].node)) == layer) paintName(ctx, r);
  }
  // Half as strong as the ground it stands on, in its own shape.
  bool paintVeil(ui::PaintContext& ctx, uint32_t node) override {
    const ProjectPatch& pp = view_.patch();
    const Node& n = pp.nodes[node];
    refresh();
    const uint32_t in = n.capsule != kNone && n.capsule < regionOf_.size() && regionOf_[n.capsule] != kNone ? regionOf_[n.capsule] : n.band;
    const Rgba col = ui::mulAlpha(groundIn(*ctx.res.theme, in, ctx.scale.factor), 0.55f);
    const std::vector<uint32_t>& at = view_.scene().sceneNode;
    const Face* f = node < at.size() && at[node] != kNone ? c_.madeFaceOn(at[node]) : nullptr;
    const FaceShape s = f != nullptr ? f->shape() : FaceShape{false, {0.0f, 0.0f}, 2.0f};
    const float k = n.scale * deviceScale();
    const Rect r = deviceRect(n.x, n.y, n.w, n.h);
    if (!s.round) {
      ctx.dl.addRoundedRectFilled(r, s.radius * k, col);
      return true;
    }
    std::array<Vec2, 64> p;
    const float rx = s.radius * k, ry = s.radiusY() * k;
    for (size_t i = 0; i < p.size(); ++i) {
      const float a = 6.2831853f * static_cast<float>(i) / static_cast<float>(p.size());
      p[i] = {r.x0 + s.centre.x * k + rx * std::cos(a), r.y0 + s.centre.y * k + ry * std::sin(a)};
    }
    ctx.dl.addConvexPolyFilled(p, col);
    return true;
  }
  // One chip: where the track records from ("Audio In": nothing said of it), its letters as large as the chip is.
  bool paintAudioIn(ui::PaintContext& ctx, uint32_t node, bool hot) override {
    const Node& n = view_.patch().nodes[node];
    const ui::Theme& th = *ctx.res.theme;
    const float s = deviceScale(), us = ctx.scale.factor;
    const Rect r = deviceRect(n.x + kAudioInRing, n.y, n.w - kAudioInRing, n.h);
    const Rgba audio = th.circuit.wireAudio;
    ctx.dl.addRoundedRectFilled(r, 0.5f * (r.y1 - r.y0), ui::lerp(th.circuit.background, audio, hot ? 0.40f : 0.20f));
    ctx.dl.addRoundedRectStroke(r, 0.5f * (r.y1 - r.y0), ui::mulAlpha(audio, hot ? 1.0f : 0.7f), std::max(1.0f, std::round(us)));
    const std::string_view say = n.inputs.empty() || n.inputs[0].label.empty() ? kAudioInLabel : std::string_view(n.inputs[0].label);
    float size = kChipText * s;
    const float w = wide(ctx, say, size), room = (r.x1 - r.x0) - 6.0f * s;
    if (w > room) size *= room / w;
    (void)text(ctx, say, 0.5f * (r.x0 + r.x1 - std::min(w, room)), 0.5f * (r.y0 + r.y1), size, th.circuit.symbolText);
    return true;
  }
  void paintNames(ui::PaintContext& ctx, std::vector<Rect>& placed) override {  // (drawn with the ground: the blocks' keep off them)
    for (const Island& is : view_.patch().islands)
      if (is.nameSize * deviceScale() >= kNameMin * ctx.scale.factor) placed.push_back(nameRect(is));
  }

  uint32_t bandAt(Vec2 d) const override { return holding(toWorld(d)); }
  uint32_t bandNear(Point2 w) const override {
    if (const uint32_t b = holding(w); b != kNone) return b;
    const ProjectPatch& pp = view_.patch();
    uint32_t best = kNone;
    float at = 0.0f;
    for (uint32_t b = 0; b < pp.bands.size(); ++b) {
      const Band& bd = pp.bands[b];
      const float dx = std::max({bd.x0 - w.x, w.x - bd.x1, 0.0f}), dy = std::max({bd.y - w.y, w.y - bd.y - bd.h, 0.0f});
      if (const float dist = dx * dx + dy * dy; best == kNone || dist < at) best = b, at = dist;
    }
    return best;
  }
  uint32_t columnBandAt(Vec2) const override { return kNone; }
  LaneRect labelRect(uint32_t band) const override {
    const ProjectPatch& pp = view_.patch();
    if (band >= pp.islands.size()) return {};
    const Island& is = pp.islands[band];
    return {is.nameX, is.nameY - 0.6f * is.nameSize, is.nameX + nameEms(is.name) * is.nameSize, is.nameY + 0.6f * is.nameSize};
  }
  bool takesHold(uint32_t band, Point2 w) const override {
    const LaneRect r = labelRect(band);
    return w.x >= r.x0 && w.x <= r.x1 && w.y >= r.y0 && w.y <= r.y1;
  }

  // What is held on its own ground takes the lines round it along; the others make room when it is let go.
  void updateGrow() override {
    Ground::clearGrow();
    if (c_.heldOnGround()) held_ = stale_ = true;
    else dropLive();
  }
  void clearGrow() override {
    Ground::clearGrow();
    dropLive();
  }
  const Island& islandNow(uint32_t region) const override { return island(region); }
  void updateColumn(bool) override {}

private:
  struct Shown {
    bool made = false;
    std::array<uint32_t, IslandOutline::kMaxLines + 1> starts{};
    uint32_t lines = 0;
    std::array<float, IslandOutline::kMaxLines> apart{};  // from each line to the one inside it, about (world units)
    std::vector<Point2> points;
    std::array<IslandMesh, IslandOutline::kMaxLines> fill;
  };

  // The island drawn at its own zoom step: made again with another scene or octave.
  void refresh() {
    refreshShown();
    if (!std::exchange(stale_, false)) return;
    for (const uint32_t r : live_.regions()) shown_[r].made = false;
    live_.make(view_.patch(), liftModel_, liftBand_, c_.nodeDragOffset());
    for (const uint32_t r : live_.regions()) shown_[r].made = false;
  }
  void dropLive() {
    for (const uint32_t r : live_.regions())
      if (r < shown_.size()) shown_[r].made = false;
    live_.clear();
    held_ = stale_ = false;
  }
  const Island& island(uint32_t r) const {
    const Island* live = live_.of(r);
    return live != nullptr ? *live : view_.patch().islands[r];
  }
  void refreshShown() {
    const int step = static_cast<int>(std::ceil(std::log2(std::max(1e-4f, deviceScale()))));
    if (of_ == scene() && step == step_ && shown_.size() == view_.patch().islands.size()) return;
    if (of_ != scene()) large_.clear(), live_.clear(), stale_ = held_;  // (another model: made again from that)
    of_ = scene(), step_ = step;
    shown_.resize(view_.patch().islands.size());
    for (Shown& s : shown_) s.made = false;
    regionOf_.assign(view_.patch().nodes.size(), kNone);
    for (uint32_t r = 0; r < view_.patch().regions.size(); ++r)
      if (const uint32_t n = view_.patch().regions[r].node; n < regionOf_.size()) regionOf_[n] = r;
  }
  const Shown& shownOf(uint32_t r) {
    Shown& s = shown_[r];
    if (s.made) return s;
    s.made = true;
    const IslandOutline& o = island(r).outline;
    const float off = 0.25f / std::exp2(static_cast<float>(step_));
    s.points.clear();
    s.lines = o.lines;
    float left = 0.0f;
    for (uint32_t i = 0; i < o.lines; ++i) {
      float x = 1e30f;
      for (const Point2 p : o.line(i)) x = std::min(x, p.x);
      s.apart[i] = i > 0 ? left - x : 0.0f, left = x;
      s.starts[i] = static_cast<uint32_t>(s.points.size());
      thin(o.line(i), off, s.points, todo_, keep_);
      s.starts[i + 1] = static_cast<uint32_t>(s.points.size());
      s.fill[i].clear();
      build_.fill(std::span(s.points).subspan(s.starts[i], s.starts[i + 1] - s.starts[i]), s.fill[i]);
    }
    return s;
  }

  uint32_t holding(Point2 w) const {
    const ProjectPatch& pp = view_.patch();
    uint32_t best = kNone;
    for (uint32_t b = 0; b < pp.bands.size() && b < pp.islands.size(); ++b)
      if (b != pp.master && (best == kNone || pp.bands[b].depth >= pp.bands[best].depth) && pp.islands[b].outline.contains(w)) best = b;
    if (best == kNone && pp.master < pp.islands.size() && pp.islands[pp.master].outline.contains(w)) best = pp.master;
    return best;
  }

  struct Look {
    Rgba line, name;
    bool dim = false, picked = false, lit = false;  // `lit`: what is dragged goes there (IS.7a)
  };
  Look lookOf(const ui::Theme& th, uint32_t r) const {
    const ProjectPatch& pp = view_.patch();
    const Island& is = pp.islands[r];
    const Band& b = pp.bands[pp.regions[r].band];
    Look l;
    const doc::Track* t = view_.bandTrack(pp.regions[r].band);
    l.dim = !b.active || (t != nullptr && t->mixer.mute);
    if (r < pp.bands.size()) {
      l.line = l.name = ui::hex(b.colour);
      if (is.look == Island::Look::Master) l.line = ui::lerp(th.circuit.background, th.text.primary, 0.8f), l.name = th.text.primary;
      l.picked = view_.trackPicked(b.track);
    } else {
      const Node& n = pp.nodes[pp.regions[r].node];
      l.line = l.name = is.look == Island::Look::Instrument ? th.accent.primary : is.look == Island::Look::Effects ? th.circuit.wireAudio
                                                                                : ui::lerp(n.instrument ? th.accent.primary : th.circuit.wireAudio, th.text.primary, 0.45f);
      l.dim = l.dim || !n.active;
      l.picked = view_.selectedGroup() == n.device;
    }
    l.lit = r == c_.islandDrop().region || r == c_.stepRegion();  // (NV.1: a click goes there)
    if (l.lit) l.dim = false;
    return l;
  }

  static float fadeOf(const Look& l) noexcept { return l.dim ? 0.45f : 1.0f; }
  // How much of line `i` there is: the outer ones come out as they get apart from each other on the screen, and as the island
  // gets `high` enough for them (`px`: logical px a world unit).
  static float apartOf(const Shown& sh, uint32_t i, float high, float px) noexcept {
    return i == 0 ? 1.0f : std::clamp((high - 18.0f) / 40.0f, 0.0f, 1.0f) * std::clamp((sh.apart[i] * px - 1.2f) / 2.6f, 0.0f, 1.0f);
  }
  static Rgba fillOf(const Island& is, const Look& l, uint32_t i, float apart) noexcept {
    return ui::mulAlpha(l.line, (i == 0 ? styleOf(is.look).fill * (l.lit ? 2.2f : l.picked ? 1.5f : 1.0f) : kOuterFill * apart) * fadeOf(l));
  }
  // The colour of the ground inside region `r`'s island: the fills of all around it over each other. Once per paint pass each.
  Rgba groundIn(const ui::Theme& th, uint32_t r, float us) {
    const ProjectPatch& pp = view_.patch();
    if (r >= pp.islands.size()) return th.circuit.background;
    if (inside_.size() != pp.islands.size()) inside_.assign(pp.islands.size(), Rgba{});
    if (ui::alphaOf(inside_[r]) != 0) return inside_[r];
    const Region& g = pp.regions[r];
    Rgba c = groundIn(th, r == pp.master ? kNone : g.parent != kNone ? g.parent : pp.master, us);
    const Island& is = island(r);
    const Shown& sh = shownOf(r);
    const Look look = lookOf(th, r);
    const IslandRect& ob = is.outline.outerBounds;
    const float px = deviceScale() / us, high = std::min(ob.x1 - ob.x0, ob.y1 - ob.y0) * px;
    for (uint32_t i = sh.lines; i-- > 0;) {
      const Rgba fill = fillOf(is, look, i, apartOf(sh, i, high, px));
      c = ui::lerp(c, ui::withAlpha(fill, 255), static_cast<float>(ui::alphaOf(fill)) / 255.0f);
    }
    return inside_[r] = c;
  }
  static float lineRoom(float us) noexcept { return 4.0f * us + 2.0f; }  // what a line may take outside its points
  Rect boundsOf(const Island& is) const {
    const IslandRect& ob = is.outline.outerBounds;
    return deviceRect(ob.x0, ob.y0, ob.x1 - ob.x0, ob.y1 - ob.y0);
  }
  bool inSight(const ui::PaintContext& ctx, const Island& is) const {
    if (is.outline.empty()) return false;
    const Rect clip = ui::intersect(ctx.clip, rect()).toRect(), b = boundsOf(is);
    const float room = lineRoom(ctx.scale.factor);
    return clip.x1 > clip.x0 && b.x1 + room >= clip.x0 && b.x0 - room <= clip.x1 && b.y1 + room >= clip.y0 && b.y0 - room <= clip.y1;
  }
  void paintIsland(ui::PaintContext& ctx, uint32_t r) {
    const Island& is = island(r);
    if (!inSight(ctx, is)) return;
    const float s = deviceScale(), us = ctx.scale.factor, room = lineRoom(us);
    const Rect clip = ui::intersect(ctx.clip, rect()).toRect(), bounds = boundsOf(is);
    const Shown& sh = shownOf(r);
    const Style st = styleOf(is.look);
    const Look look = lookOf(*ctx.res.theme, r);
    const Rect origin = deviceRect(0.0f, 0.0f, 0.0f, 0.0f);
    const float fade = fadeOf(look);
    // Its lines get thinner with it, down to a pixel, then paler; one that is only a few of them high has none.
    const float high = std::min(bounds.x1 - bounds.x0, bounds.y1 - bounds.y0) / us;
    const float drawn = std::clamp((high - 4.0f) / 12.0f, 0.0f, 1.0f);
    const float thinnest = std::max(1.0f, 0.6f * us);
    const Rect hole = holeOf(ctx, is);
    pts_.resize(sh.points.size());
    for (size_t i = 0; i < pts_.size(); ++i) pts_[i] = {origin.x0 + sh.points[i].x * s, origin.y0 + sh.points[i].y * s};
    for (uint32_t i = sh.lines; i-- > 0;) {  // from the outermost in
      const std::span<const Vec2> line = std::span<const Vec2>(pts_).subspan(sh.starts[i], sh.starts[i + 1] - sh.starts[i]);
      if (line.size() < 4) continue;
      const float apart = apartOf(sh, i, high, s / us);
      if (apart <= 0.0f) continue;
      const Rgba fill = fillOf(is, look, i, apart);
      const bool crossed = touches(line, clip, room);
      if (crossed) paintFill(ctx.dl, sh.fill[i], {origin.x0, origin.y0}, s, clip, fill);
      else if (inside(line, {0.5f * (clip.x0 + clip.x1), 0.5f * (clip.y0 + clip.y1)})) ctx.dl.addRectFilled(clip, fill);
      else continue;
      if (!crossed) continue;
      const float w = std::min((i == 0 ? st.width : kOuterWidth) * is.grow * s, (i == 0 ? 3.0f : 1.3f) * us);
      const float pale = std::min(1.0f, std::sqrt(w / thinnest)) * (i == 0 ? drawn : 1.0f);
      if (pale <= 0.02f) continue;
      paintLine(ctx.dl, line, clip, room, hole, ui::mulAlpha(look.line, st.line[i] * apart * fade * pale), std::max(w, thinnest) * (i > 0 ? 1.0f : look.lit ? 2.2f : look.picked ? 1.5f : 1.0f));
    }
  }

  // PL.1: an island that sounds: its line brighter with a glow to both sides of it; the ground of a track (not of what holds tracks:
  // those say it themselves) lighter too as long as it is small, where it is the larger mark. Close up the line alone does it.
  void paintLight(ui::PaintContext& ctx, uint32_t r, float l) {
    const Island& is = island(r);
    if (is.outline.empty()) return;
    const ProjectPatch& pp = view_.patch();
    const float s = deviceScale(), us = ctx.scale.factor;
    const Rect clip = ctx.clip.toRect(), bounds = boundsOf(is);
    const float high = std::min(bounds.x1 - bounds.x0, bounds.y1 - bounds.y0) / us;
    const float reach = std::clamp(0.30f * high, 5.0f, 16.0f) * us * (0.7f + 0.3f * l), room = reach + lineRoom(us);
    if (bounds.x1 + room < clip.x0 || bounds.x0 - room > clip.x1 || bounds.y1 + room < clip.y0 || bounds.y0 - room > clip.y1) return;
    const Shown& sh = shownOf(r);
    const std::span<const Point2> line = std::span<const Point2>(sh.points).subspan(sh.starts[0], sh.starts[1] - sh.starts[0]);
    if (line.size() < 4) return;
    const bool holds = is.look == Island::Look::Group || is.look == Island::Look::Master;
    const float much = l * (r == pp.master ? 0.55f : 1.0f);
    const Look look = lookOf(*ctx.res.theme, r);
    const Rgba col = ui::lerp(look.line, ui::rgba(255, 255, 255), 0.12f + 0.25f * l);
    const Rect o = deviceRect(0.0f, 0.0f, 0.0f, 0.0f), hole = holeOf(ctx, is);
    pts_.resize(line.size());
    for (size_t i = 0; i < pts_.size(); ++i) pts_[i] = {o.x0 + line[i].x * s, o.y0 + line[i].y * s};
    if (const float fill = holds ? 0.0f : 0.20f * much * std::clamp(1.0f - (high - 60.0f) / 240.0f, 0.0f, 1.0f); fill > 0.004f)
      paintFill(ctx.dl, sh.fill[0], {o.x0, o.y0}, s, clip, ui::mulAlpha(col, fill));
    if (!touches(pts_, clip, room)) return;
    paintGlow(ctx.dl, pts_, clip, reach, ui::mulAlpha(col, 0.42f * much));
    paintLine(ctx.dl, pts_, clip, room, hole, ui::mulAlpha(col, 0.75f * much), std::max(1.0f, 0.6f * us) * (1.0f + 0.8f * l));
  }
  // A band of light along the closed line `l`, `reach` to either side, falling off to nothing.
  void paintGlow(ui::DrawList& dl, std::span<const Vec2> l, const Rect& clip, float reach, Rgba col) {
    static constexpr std::array<std::pair<float, float>, 5> kAcross{{{-1.0f, 0.0f}, {-0.38f, 0.30f}, {0.0f, 1.0f}, {0.38f, 0.30f}, {1.0f, 0.0f}}};
    const size_t n = l.size() - 1;  // (its last point is its first)
    side_.resize(n);
    for (size_t i = 0; i < n; ++i) {
      const Vec2 a = l[(i + n - 1) % n], p = l[i], b = l[(i + 1) % n];
      Vec2 u{p.x - a.x, p.y - a.y}, v{b.x - p.x, b.y - p.y};
      const float lu = std::max(1e-4f, std::hypot(u.x, u.y)), lv = std::max(1e-4f, std::hypot(v.x, v.y));
      Vec2 m{-(u.y / lu + v.y / lv), u.x / lu + v.x / lv};  // both edges' normals: along the corner's middle
      const float lm = std::hypot(m.x, m.y);
      const float k = lm > 1e-3f ? std::min(1.6f, 2.0f / lm) / lm : 0.0f;  // (as far out as the edges are, a sharp corner cut short)
      const float turn = std::atan2(u.x * v.y - u.y * v.x, u.x * v.x + u.y * v.y), radius = std::min(lu, lv) / std::max(1e-4f, std::fabs(turn));
      side_[i] = {{m.x * k, m.y * k}, turn > 0.0f ? radius : 1e9f, turn < 0.0f ? radius : 1e9f};
    }
    // Beyond the middle of a bend the band would cross itself and be there twice.
    const auto within = [&](size_t i, float d) {
      const Side &a = side_[(i + n - 1) % n], &p = side_[i], &b = side_[(i + 1) % n];
      const float most = d > 0.0f ? std::min({a.left, p.left, b.left}) : std::min({a.right, p.right, b.right});
      return d * std::min(1.0f, most / reach);
    };
    const Vec2 uv = dl.whiteUv();
    std::array<Rgba, kAcross.size()> c;
    for (size_t k = 0; k < c.size(); ++k) c[k] = ui::mulAlpha(col, kAcross[k].second);
    for (size_t i = 0; i < n; ++i) {
      const size_t j = (i + 1) % n;
      if (!near(l[i], l[j], clip, 2.0f * reach)) continue;
      const ui::DrawList::PrimSpan p = dl.primReserveSpan(static_cast<uint32_t>(6 * (kAcross.size() - 1)), static_cast<uint32_t>(2 * kAcross.size()));
      for (uint32_t k = 0; k < kAcross.size(); ++k) {
        const float d = reach * kAcross[k].first, di = within(i, d), dj = within(j, d);
        p.v[2 * k] = {{l[i].x + side_[i].v.x * di, l[i].y + side_[i].v.y * di}, uv, c[k]};
        p.v[2 * k + 1] = {{l[j].x + side_[j].v.x * dj, l[j].y + side_[j].v.y * dj}, uv, c[k]};
      }
      uint32_t* ix = p.i;
      for (uint32_t k = 0; k + 1 < kAcross.size(); ++k)
        for (const uint32_t t : {0u, 1u, 3u, 0u, 3u, 2u}) *ix++ = p.base + 2 * k + t;
    }
  }

  static bool near(Vec2 a, Vec2 b, const Rect& c, float room) noexcept {
    return std::max(a.x, b.x) >= c.x0 - room && std::min(a.x, b.x) <= c.x1 + room && std::max(a.y, b.y) >= c.y0 - room &&
           std::min(a.y, b.y) <= c.y1 + room;
  }
  static bool touches(std::span<const Vec2> l, const Rect& c, float room) noexcept {
    for (size_t i = 0; i + 1 < l.size(); ++i)
      if (near(l[i], l[i + 1], c, room)) return true;
    return false;
  }
  static bool inside(std::span<const Vec2> l, Vec2 p) noexcept {
    bool in = false;
    for (size_t i = 0; i + 1 < l.size(); ++i) {
      const Vec2 a = l[i], b = l[i + 1];
      if ((a.y > p.y) != (b.y > p.y) && p.x < a.x + (b.x - a.x) * ((p.y - a.y) / (b.y - a.y))) in = !in;
    }
    return in;
  }
  // The stretches of it in sight, each with a point more at either end (its joins as in the whole line), without what lies in
  // `hole` (its name).
  void paintLine(ui::DrawList& dl, std::span<const Vec2> l, const Rect& clip, float room, const Rect& hole, Rgba col, float w) {
    if (hole.x1 > hole.x0 && touches(l, hole, 0.0f)) {
      auto flush = [&] {
        if (piece_.size() > 1) paintLine(dl, piece_, clip, room, Rect{}, col, w);
        piece_.clear();
      };
      std::vector<Vec2>& piece = piece_;
      piece.clear();
      for (size_t i = 0; i + 1 < l.size(); ++i) {
        const Vec2 a = l[i], b = l[i + 1];
        if (piece.empty()) piece.push_back(a);
        float t0 = 0.0f, t1 = 1.0f;  // the part of it inside
        for (const auto& [p, d, lo, hi] : {std::array{a.x, b.x - a.x, hole.x0, hole.x1}, std::array{a.y, b.y - a.y, hole.y0, hole.y1}}) {
          if (std::fabs(d) < 1e-6f) {
            if (p < lo || p > hi) t1 = -1.0f;
            continue;
          }
          const float u = (lo - p) / d, v = (hi - p) / d;
          t0 = std::max(t0, std::min(u, v)), t1 = std::min(t1, std::max(u, v));
        }
        if (t0 >= t1) {
          piece.push_back(b);
          continue;
        }
        if (t0 > 0.0f) piece.push_back({a.x + t0 * (b.x - a.x), a.y + t0 * (b.y - a.y)});
        flush();
        if (t1 < 1.0f) piece.push_back({a.x + t1 * (b.x - a.x), a.y + t1 * (b.y - a.y)}), piece.push_back(b);
      }
      flush();
      return;
    }
    for (size_t i = 0; i + 1 < l.size();) {
      if (!near(l[i], l[i + 1], clip, room)) {
        ++i;
        continue;
      }
      size_t to = i + 1;
      while (to + 1 < l.size() && near(l[to], l[to + 1], clip, room)) ++to;
      const size_t a = i > 0 ? i - 1 : i, b = std::min(to + 1, l.size() - 1);
      ui::smoothPolyline(dl, l.subspan(a, b - a + 1), col, w);
      i = to + 1;
    }
  }
  static void paintFill(ui::DrawList& dl, const IslandMesh& m, Vec2 o, float s, const Rect& clip, Rgba col) {
    if (m.indices.empty()) return;
    const Vec2 uv = dl.whiteUv();
    thread_local std::vector<uint32_t> seen;
    seen.clear();
    for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
      const Point2 a = m.points[m.indices[i]], b = m.points[m.indices[i + 1]], c = m.points[m.indices[i + 2]];
      if (o.x + s * std::max({a.x, b.x, c.x}) < clip.x0 || o.x + s * std::min({a.x, b.x, c.x}) > clip.x1 ||
          o.y + s * std::max({a.y, b.y, c.y}) < clip.y0 || o.y + s * std::min({a.y, b.y, c.y}) > clip.y1)
        continue;
      seen.push_back(static_cast<uint32_t>(i));
    }
    if (seen.empty()) return;
    if (3 * seen.size() >= m.points.size()) {  // most of it: its points shared
      const ui::DrawList::PrimSpan p = dl.primReserveSpan(static_cast<uint32_t>(3 * seen.size()), static_cast<uint32_t>(m.points.size()));
      for (size_t i = 0; i < m.points.size(); ++i) p.v[i] = {{o.x + m.points[i].x * s, o.y + m.points[i].y * s}, uv, col};
      uint32_t* ix = p.i;
      for (const uint32_t t : seen)
        for (uint32_t k = 0; k < 3; ++k) *ix++ = p.base + m.indices[t + k];
      return;
    }
    const ui::DrawList::PrimSpan p = dl.primReserveSpan(static_cast<uint32_t>(3 * seen.size()), static_cast<uint32_t>(3 * seen.size()));
    uint32_t v = 0;
    for (const uint32_t t : seen)
      for (uint32_t k = 0; k < 3; ++k, ++v) {
        const Point2 q = m.points[m.indices[t + k]];
        p.v[v] = {{o.x + q.x * s, o.y + q.y * s}, uv, col};
        p.i[v] = p.base + v;
      }
  }

  // ---- names
  // What the lines leave out for the name that stands on them: at every size, also where it is too small to read. (Where one is
  // so far in that the letters are gone, the line closes.)
  Rect holeOf(ui::PaintContext& ctx, const Island& is) {
    using enum Island::Look;
    const float size = is.nameSize * deviceScale(), least = kNameFull * ctx.scale.factor, seen = seenOf(std::max(size, least), ctx.scale.factor);
    if (seen <= 0.0f || size < 0.5f || is.look == Group || is.look == Master || ctx.res.text == nullptr || ctx.res.uiFonts == nullptr) return {};
    const Rect at = nameRect(is);
    float w = size < least ? size * nameEms(is.name) : wide(ctx, is.name, size);  // (no letters made for what is not seen)
    if (!is.tag.empty() && kTagSize * size >= kNameFull * ctx.scale.factor) w += 0.45f * size + wide(ctx, is.tag, kTagSize * size);
    const float mid = at.x0 + 0.5f * w, half = seen * (0.5f * w + 0.3f * size);
    return {mid - half, at.y0, mid + half, at.y1};
  }
  // How much a name shows, by the size of its letters alone: nothing where it is too small to read, nor where one is so far in
  // that it would be a letter or two over the whole window.
  float seenOf(float size, float us) const noexcept {
    const float tall = size / static_cast<float>(std::max(1, rect().h));
    return std::clamp((size / us - kNameMin) / (kNameFull - kNameMin), 0.0f, 1.0f) * std::clamp((kNameGone - tall) / (kNameGone - kNameTall), 0.0f, 1.0f);
  }
  static size_t sizeStep(float size) noexcept {
    size_t i = 0;
    while (i + 1 < kNamePx.size() && static_cast<float>(kNamePx[i]) < size) ++i;
    return i;
  }
  // `s` as shapes: a few at a time (one window holds few names that large), kept until the scene changes.
  const ui::TextOutline& shapesOf(ui::PaintContext& ctx, std::string_view s) {
    for (const auto& [of, shapes] : large_)
      if (of == s) return shapes;
    return large_.emplace_back(std::string(s), ctx.res.text->outline(ctx.res.uiFonts->title, s)).second;
  }
  float wide(ui::PaintContext& ctx, std::string_view s, float size) {
    if (size > kNameShapes) return size * shapesOf(ctx, s).advance;
    const size_t i = sizeStep(size);
    const Result<ui::FontId> font = ctx.res.text->font(ctx.res.text->faceOf(ctx.res.uiFonts->title), kNamePx[i]);
    return font ? static_cast<float>(ctx.res.text->shape(*font, s).advance) * size / static_cast<float>(kNamePx[i]) : 0.0f;
  }
  Rect nameRect(const Island& is) const {
    const float w = 0.62f * is.nameSize * static_cast<float>(is.name.size()) + (is.tag.empty() ? 0.0f : 0.62f * kTagSize * is.nameSize * static_cast<float>(is.tag.size() + 1));
    return deviceRect(is.nameX, is.nameY - 0.65f * is.nameSize, w, 1.3f * is.nameSize);
  }
  void paintName(ui::PaintContext& ctx, uint32_t r) {
    const Island& is = view_.patch().islands[r];
    const uint32_t node = view_.patch().regions[r].node;
    const float size = is.nameSize * deviceScale();
    const float us = ctx.scale.factor, seen = seenOf(size, us);
    if (seen <= 0.0f || ctx.res.text == nullptr || ctx.res.uiFonts == nullptr) return;
    const Rect at = nameRect(is), clip = ctx.clip.toRect();
    if (at.x1 < clip.x0 || at.x0 > clip.x1 || at.y1 < clip.y0 || at.y0 > clip.y1) return;
    const ui::Theme& th = *ctx.res.theme;
    const float y = 0.5f * (at.y0 + at.y1);
    if (c_.renamingAt(node, node == kNone ? r : kNone)) return;  // (typed there now)
    const float x = at.x0 + text(ctx, is.name, at.x0, y, size, ui::mulAlpha(lookOf(th, r).name, seen));
    if (!is.tag.empty() && kTagSize * size >= kNameFull * us)
      (void)text(ctx, is.tag, x + 0.45f * size, y + 0.12f * size, kTagSize * size, ui::mulAlpha(th.text.primary, 0.8f * seen));
  }
  // One run `size` px high with the middle of its capitals at y; how far it goes.
  float text(ui::PaintContext& ctx, std::string_view s, float x, float y, float size, Rgba col) {
    if (size > kNameShapes) {
      const ui::TextOutline& shapes = shapesOf(ctx, s);
      ui::drawOutline(ctx.dl, shapes, {x, y + 0.364f * size}, size, col);
      return size * shapes.advance;
    }
    const size_t i = sizeStep(size);
    const Result<ui::FontId> font = ctx.res.text->font(ctx.res.text->faceOf(ctx.res.uiFonts->title), kNamePx[i]);
    if (!font) return 0.0f;
    const float k = size / static_cast<float>(kNamePx[i]);
    const ui::TextRun run = ctx.res.text->shape(*font, s);
    glyphs(ctx.dl, run, x, y + 0.364f * size, k, col);
    return static_cast<float>(run.advance) * k;
  }
  static void glyphs(ui::DrawList& dl, const ui::TextRun& run, float x, float y, float k, Rgba col) {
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

  std::vector<uint32_t> regionOf_;                   // by node: the island an opened group is
  std::vector<Rgba> inside_;                         // groundIn, of this pass (alpha 0: not asked yet)
  std::shared_ptr<const circuit::CircuitScene> of_;  // what shown_ was made for
  int step_ = 0;
  std::vector<Shown> shown_;  // by region
  std::vector<std::pair<std::string, ui::TextOutline>> large_;
  IslandBuilder build_;
  LiveIslands live_;
  bool held_ = false, stale_ = false;  // something is held on its ground; it was moved since live_ was made
  std::vector<Vec2> pts_, piece_;
  struct Side {
    Vec2 v;                 // from the point to the line's left, as long as the edges need for a distance of 1
    float left, right;      // how far the light may go there: a bend's own radius on its inner side
  };
  std::vector<Side> side_;  // PL.1: scratch, one for each point of a line
  std::vector<std::pair<uint32_t, uint32_t>> todo_;
  std::vector<uint8_t> keep_;
};

}  // namespace

std::unique_ptr<Ground> islandsGround(ProjectCanvas& canvas) { return std::make_unique<IslandsGround>(canvas); }

}  // namespace pq::views::project_patch
