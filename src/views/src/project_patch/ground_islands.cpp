// IS.4: the ground of Islands (ground.h): the outlines the model has (ProjectPatch::islands), each filled lighter than what is
// around it, with its fainter lines further out and its name. The names are part of the picture: they scale with it.
//
// Cost: what is drawn of an island is made once per octave of the zoom (its lines thinned out to a quarter of a pixel, its fill
// as triangles), for the islands in sight only, and kept until the scene changes. A paint writes the stretches and triangles
// inside its clip; an area wholly inside an island (a meter on a mixer) is one rect per island around it, found by the boxes of the
// line's runs (Shown::runs): its points are put on the screen only where a line crosses the clip. Nothing runs by itself.
// IS.7b: while something is held on its own ground the islands around it are made anew each frame, as they will be (island_live.h).

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "ground.h"
#include "internal.h"
#include "island_live.h"
#include "pq/ui/lines.h"
#include "pq/ui/renderer.h"
#include "pq/ui/text.h"
#include "pq/ui/texture_pool.h"
#include "pq/ui/theme.h"
#include "pq/views/project_patch/island_ripple.h"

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
// PL.3: the lines that run out of what sounds: how many are on their way, how far apart at least and at most (logical px), how thick,
// the seconds from one to the next, how bright one is as it leaves the loudest.
constexpr float kRipples = 3.2f, kRippleLeast = 5.5f, kRippleMost = 26.0f, kRippleWidth = 1.3f, kRippleAlpha = 0.6f;
constexpr double kRippleTime = 0.5;
static_assert(kRipples * static_cast<float>(kRippleTime) < ProjectCanvas::kLightPast);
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

struct Box {
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
  void add(Point2 p) noexcept { x0 = std::min(x0, p.x), y0 = std::min(y0, p.y), x1 = std::max(x1, p.x), y1 = std::max(y1, p.y); }
};
constexpr size_t kRun = 16;  // stretches of a line, triangles of a fill, under one box

class IslandsGround final : public Ground {
public:
  using Ground::Ground;
  ~IslandsGround() override { freeRows(); }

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
      if (c_.lightGoing(b)) paintLight(ctx, b, c_.lightOf(b));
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
      if ((r < pp.bands.size() ? static_cast<uint8_t>(c_.bandCarried(r) || (pp.bands[r].source != kNone && liftLayerOf(pp.bands[r].source) == 1) ? 1 : 0)
                               : liftLayerOf(pp.regions[r].node)) == layer) paintName(ctx, r);  // (IS.16: with its row)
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
    std::array<std::vector<Box>, IslandOutline::kMaxLines> runs, fillRuns;  // of each line, of each fill: a box for kRun of it (world units)
    RippleField ripple;  // PL.3: made when it first sounds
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
    s.ripple.clear();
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
      const std::span<const Point2> line = std::span<const Point2>(s.points).subspan(s.starts[i], s.starts[i + 1] - s.starts[i]);
      build_.fill(line, s.fill[i]);
      s.runs[i].clear(), s.fillRuns[i].clear();
      for (size_t a = 0; a + 1 < line.size(); a += kRun) {
        Box& b = s.runs[i].emplace_back();
        for (const Point2 p : line.subspan(a, std::min(kRun + 1, line.size() - a))) b.add(p);
      }
      const IslandMesh& m = s.fill[i];
      for (size_t a = 0; a < m.indices.size(); a += 3 * kRun) {
        Box& b = s.fillRuns[i].emplace_back();
        for (const uint32_t k : std::span<const uint32_t>(m.indices).subspan(a, std::min(3 * kRun, m.indices.size() - a))) b.add(m.points[k]);
      }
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
    std::optional<Rect> hole;
    for (uint32_t i = sh.lines; i-- > 0;) {  // from the outermost in
      const std::span<const Point2> world = std::span<const Point2>(sh.points).subspan(sh.starts[i], sh.starts[i + 1] - sh.starts[i]);
      if (world.size() < 4) continue;
      const float apart = apartOf(sh, i, high, s / us);
      if (apart <= 0.0f) continue;
      const Rgba fill = fillOf(is, look, i, apart);
      const Vec2 o{origin.x0, origin.y0};
      if (!crosses(world, sh.runs[i], o, s, clip, room)) {
        if (inside(world, sh.runs[i], o, s, {0.5f * (clip.x0 + clip.x1), 0.5f * (clip.y0 + clip.y1)})) ctx.dl.addRectFilled(clip, fill);
        continue;
      }
      paintFill(ctx.dl, sh.fill[i], sh.fillRuns[i], o, s, clip, fill);
      counts().outlinePoints += world.size();
      pts_.resize(world.size());
      for (size_t k = 0; k < pts_.size(); ++k) pts_[k] = {o.x + world[k].x * s, o.y + world[k].y * s};
      const std::span<const Vec2> line = pts_;
      const float w = std::min((i == 0 ? st.width : kOuterWidth) * is.grow * s, (i == 0 ? 3.0f : 1.3f) * us);
      const float pale = std::min(1.0f, std::sqrt(w / thinnest)) * (i == 0 ? drawn : 1.0f);
      if (pale <= 0.02f) continue;
      if (!hole) hole = holeOf(ctx, is);
      paintLine(ctx.dl, line, clip, room, *hole, ui::mulAlpha(look.line, st.line[i] * apart * fade * pale), std::max(w, thinnest) * (i > 0 ? 1.0f : look.lit ? 2.2f : look.picked ? 1.5f : 1.0f));
    }
  }

  // PL.1, PL.3: an island that sounds: contour lines run out of it and fade on their way, each as bright as the island was when it left;
  // its own line a little brighter. The ground of a track (not of what holds tracks: those say it themselves) is lighter as long as it is
  // small, where there is no room for the lines.
  void paintLight(ui::PaintContext& ctx, uint32_t r, float l) {
    const Island& is = island(r);
    if (is.outline.empty()) return;
    const ProjectPatch& pp = view_.patch();
    const float s = deviceScale(), us = ctx.scale.factor;
    const Rect clip = ctx.clip.toRect(), bounds = boundsOf(is);
    const float high = std::min(bounds.x1 - bounds.x0, bounds.y1 - bounds.y0) / us;
    const Shown& sh = shownOf(r);
    // As far apart as its standing lines, but to be told apart.
    const float space = std::clamp((sh.lines > 1 ? sh.apart[1] : 18.0f * is.grow) * s, kRippleLeast * us, kRippleMost * us);
    const float reach = std::min(kRipples * space, 0.6f * high * us), room = reach + lineRoom(us);
    if (bounds.x1 + room < clip.x0 || bounds.x0 - room > clip.x1 || bounds.y1 + room < clip.y0 || bounds.y0 - room > clip.y1) return;
    const std::span<const Point2> line = std::span<const Point2>(sh.points).subspan(sh.starts[0], sh.starts[1] - sh.starts[0]);
    if (line.size() < 4) return;
    const bool holds = is.look == Island::Look::Group || is.look == Island::Look::Master;
    const Look look = lookOf(*ctx.res.theme, r);
    const Rgba col = ui::lerp(look.line, ui::rgba(255, 255, 255), 0.15f);
    const Rect o = deviceRect(0.0f, 0.0f, 0.0f, 0.0f), hole = holeOf(ctx, is);
    if (reach > 1.2f * space) paintRipples(ctx, r, line, {o.x0, o.y0}, s, hole, reach, space, col);
    if (l <= 0.0f) return;
    if (const float fill = holds ? 0.0f : 0.16f * l * std::clamp(1.0f - (high - 30.0f) / 120.0f, 0.0f, 1.0f); fill > 0.004f)
      paintFill(ctx.dl, sh.fill[0], sh.fillRuns[0], {o.x0, o.y0}, s, clip, ui::mulAlpha(col, fill));
    if (!crosses(line, sh.runs[0], {o.x0, o.y0}, s, clip, room)) return;
    counts().outlinePoints += line.size();
    pts_.resize(line.size());
    for (size_t i = 0; i < pts_.size(); ++i) pts_[i] = {o.x0 + line[i].x * s, o.y0 + line[i].y * s};
    paintLine(ctx.dl, pts_, clip, room, hole, ui::mulAlpha(col, (r == pp.master ? 0.25f : 0.45f) * l), std::max(1.0f, 0.6f * us) * (1.0f + 0.5f * l));
  }
  void paintRipples(ui::PaintContext& ctx, uint32_t r, std::span<const Point2> line, Vec2 o, float s, const Rect& hole, float reach, float space, Rgba col) {
    if (c_.tree() == nullptr || !rows(ctx)) return;
    RippleField& f = shown_[r].ripple;
    if (const float need = reach / s; f.reach < need || f.reach > 3.0f * need) ripples_.build(line, 1.4f * need, 0.26f * need, f);
    // The field reaches further than the lines do at this zoom: what lies past them is dark, and left out.
    const auto [points, corners] = f.within(reach / s);
    if (corners == 0) return;
    const double now = c_.tree()->now();
    const float spaces = reach / space;
    if (rowAt_[r] != now) {  // (the canvas may be in several parts, under windows)
      rowAt_[r] = now;
      std::array<float, kRippleTexels> light;
      for (uint32_t i = 0; i < kRippleTexels; ++i)
        light[i] = c_.lightBefore(r, now, static_cast<float>(kRippleTime) * spaces * (static_cast<float>(i) + 0.5f) / static_cast<float>(kRippleTexels));
      std::array<uint8_t, size_t{4} * kRippleTexels> row;
      rippleRow(row, light, spaces, static_cast<float>(now / kRippleTime - std::floor(now / kRippleTime)), kRippleWidth * ctx.scale.factor / space);
      (void)rowsPool_->update(rows_, {0, r, kRippleTexels, 1}, row);
    }
    const Rgba on = ui::mulAlpha(col, kRippleAlpha), off = ui::withAlpha(col, 0);
    const float by = s / reach, v = (static_cast<float>(r) + 0.5f) / static_cast<float>(rowAt_.size()), edge = 0.2f * reach;
    const ui::TextureId was = ctx.dl.texture();
    ctx.dl.setTexture(rows_);
    counts().rippleVertices += points, counts().rippleIndices += corners;
    const ui::DrawList::PrimSpan p = ctx.dl.primReserveSpan(corners, points);
    for (size_t i = 0; i < points; ++i) {
      const Vec2 at{o.x + f.at[i].x * s, o.y + f.at[i].y * s};
      const bool name = at.x > hole.x0 - edge && at.x < hole.x1 + edge && at.y > hole.y0 - edge && at.y < hole.y1 + edge;
      p.v[i] = {at, {f.away[i] * by, v}, name ? off : on};
    }
    for (size_t i = 0; i < corners; ++i) p.i[i] = p.base + f.indices[i];
    ctx.dl.setTexture(was);
  }
  // The texture the lines' light is in: a row for each track and group.
  bool rows(ui::PaintContext& ctx) {
    if (ctx.res.images == nullptr) return false;
    const size_t n = view_.patch().bands.size();
    if (rowsPool_.get() == ctx.res.images && rows_ != 0 && rowAt_.size() >= n) return true;
    freeRows();
    const uint32_t h = std::bit_ceil(std::max(16u, static_cast<uint32_t>(n)));
    const auto id = ctx.res.images->create(kRippleTexels, h, ui::TextureFilter::Linear);
    if (!id.ok()) return false;
    rows_ = *id, rowsPool_ = ctx.res.images->share();
    rowAt_.assign(h, -1.0);
    return true;
  }
  void freeRows() noexcept {
    if (rows_ != 0 && rowsPool_ != nullptr) rowsPool_->destroy(rows_);
    rows_ = 0, rowsPool_.reset(), rowAt_.clear();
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
  // The same of a line in world units, `o` its origin and `s` its scale on the screen: only the runs whose boxes come near.
  static bool crosses(std::span<const Point2> l, std::span<const Box> runs, Vec2 o, float s, const Rect& c, float room) noexcept {
    const auto at = [&](Point2 p) { return Vec2{o.x + p.x * s, o.y + p.y * s}; };
    for (size_t r = 0; r < runs.size(); ++r) {
      if (!near(at({runs[r].x0, runs[r].y0}), at({runs[r].x1, runs[r].y1}), c, room)) continue;
      for (size_t i = r * kRun; i + 1 < l.size() && i < (r + 1) * kRun; ++i)
        if (near(at(l[i]), at(l[i + 1]), c, room)) return true;
    }
    return false;
  }
  // Whether `p` is inside it: only the runs at its height.
  static bool inside(std::span<const Point2> l, std::span<const Box> runs, Vec2 o, float s, Vec2 p) noexcept {
    bool in = false;
    for (size_t r = 0; r < runs.size(); ++r) {
      if (o.y + runs[r].y0 * s > p.y || o.y + runs[r].y1 * s <= p.y) continue;
      for (size_t i = r * kRun; i + 1 < l.size() && i < (r + 1) * kRun; ++i) {
        const Vec2 a{o.x + l[i].x * s, o.y + l[i].y * s}, b{o.x + l[i + 1].x * s, o.y + l[i + 1].y * s};
        if ((a.y > p.y) != (b.y > p.y) && p.x < a.x + (b.x - a.x) * ((p.y - a.y) / (b.y - a.y))) in = !in;
      }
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
  static void paintFill(ui::DrawList& dl, const IslandMesh& m, std::span<const Box> runs, Vec2 o, float s, const Rect& clip, Rgba col) {
    if (m.indices.empty()) return;
    const Vec2 uv = dl.whiteUv();
    thread_local std::vector<uint32_t> seen;
    seen.clear();
    for (size_t i = 0; i + 2 < m.indices.size(); i += 3) {
      if (const Box& r = runs[i / (3 * kRun)]; i % (3 * kRun) == 0 && (o.x + s * r.x1 < clip.x0 || o.x + s * r.x0 > clip.x1 ||
                                                                      o.y + s * r.y1 < clip.y0 || o.y + s * r.y0 > clip.y1)) {
        i += 3 * (kRun - 1);  // (none of these)
        continue;
      }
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
    const float end = at.x0 + 1.4f * size * static_cast<float>(is.name.size() + is.tag.size() + 1);  // (no letter is wider)
    if (end < clip.x0 || at.x0 > clip.x1 || at.y1 < clip.y0 || at.y0 > clip.y1) return;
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
  RippleBuilder ripples_;  // PL.3
  ui::TextureId rows_ = 0;
  std::shared_ptr<ui::TexturePool> rowsPool_;
  std::vector<double> rowAt_;  // when each row was written
  std::vector<std::pair<uint32_t, uint32_t>> todo_;
  std::vector<uint8_t> keep_;
};

}  // namespace

std::unique_ptr<Ground> islandsGround(ProjectCanvas& canvas) { return std::make_unique<IslandsGround>(canvas); }

}  // namespace pq::views::project_patch
