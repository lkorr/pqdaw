// IS.2: the ground of Strips (ground.h; arrange_strips.cpp made the places): the bands as strips under each other with their
// title rows, the containers round the groups' members, the folded bands' headers and the pinned column of them (CI.1, CI.2), the
// opened groups' capsules, and how bands and capsules grow while blocks are dragged (TX.drag-grow).

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "../common/paint.h"
#include "../common/selected_track.h"
#include "ground.h"
#include "internal.h"
#include "pq/ui/lines.h"
#include "pq/ui/theme.h"
#include "pq/views/browser/preset_menu.h"

namespace pq::views::project_patch {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

class StripsGround final : public Ground {
public:
  using Ground::Ground;
  void paint(ui::PaintContext& ctx) override;
  void paintPinned(ui::PaintContext& ctx) override {
    if (view_.patch().mixerColumn) paintMixerColumn(ctx);  // CI.2
  }
  void paintGroups(ui::PaintContext& ctx) override;
  void paintNames(ui::PaintContext& ctx, std::vector<Rect>& placed) override;
  uint32_t bandAt(Vec2 d) const override;
  uint32_t columnBandAt(Vec2 d) const override;
  LaneRect labelRect(uint32_t band) const override { return bandTitleRect(view_.patch().bands[band]); }
  bool takesHold(uint32_t band, graph::Point2 w) const override {
    const LaneRect tr = labelRect(band);  // (a folded band's lane is right of its header)
    return w.y <= tr.y1 && w.x >= tr.x0 && (!view_.patch().bands[band].folded || w.x <= tr.x1);
  }
  void updateGrow() override;
  void updateColumn(bool force) override;

private:
  // CI.1; CI.2: `dx` further right than its place, `placed`: in a shift layer's pass (the view has the band's shift).
  void paintFoldedHeader(ui::PaintContext& ctx, uint32_t band, bool dim, float dx = 0.0f, bool placed = false);
  void paintMixerColumn(ui::PaintContext& ctx);  // CI.2: this pass's headers
  void shiftColumnNodes();                       // CI.2: the column's mixers into the shift layers (columnShift)
  static LaneRect foldButtonRect(const Band& b) noexcept { return ProjectCanvas::foldButtonRect(b); }
  static LaneRect subLaneButtonRect(const Band& b) noexcept { return ProjectCanvas::subLaneButtonRect(b); }

  std::vector<float> growShift_, growDelta_;    // per band: its shift down, its growth (growing_)
  std::vector<float> growWall_;                 // BR22.B: per band: its blocks' shift right off its left edge (growing_)
  std::vector<float> growMixer_;                // per band: how far its mixer (and Out) follow its blocks right
  std::vector<uint8_t> growTop_;                // per model node: 1 a dragged block the drop places (scratch)
};

// TH.2 (Theme::Style::frame): a capsule's ornament over its frame. Toothed (Cream Board): an inner line and a row of
// teeth hanging under the title strip. Ornate (Mandala Tiles): a tile border — an inner line, teeth along the top and
// bottom inside it, a square stud in each corner. One triangle per tooth (≈ width / 12 units of them).
// TH.3 (Theme::Style::trim Hazard, the mock C): a block of diagonal hazard stripes, `ink` on a dark ground, clipped to
// `r`. One ground quad and one parallelogram (two triangles) per stripe: ≈ width / (2 · stripe) of them.
static void paintHazard(ui::DrawList& dl, const Rect& r, float stripe, ui::Rgba ink, ui::Rgba ground) {
  const float h = r.y1 - r.y0;
  if (r.x1 - r.x0 < 2.0f * stripe || h < 2.0f) return;
  dl.addRectFilled(r, ground);
  dl.pushClip(r);
  for (float x = r.x0 - h; x < r.x1; x += 2.0f * stripe) {
    const ui::Vec2 a{x, r.y1}, b{x + stripe, r.y1}, c{x + stripe + h, r.y0}, d{x + h, r.y0};
    dl.addTriangleFilled(a, b, c, ink);
    dl.addTriangleFilled(a, c, d, ink);
  }
  dl.popClip();
}

static void paintFrameOrnament(ui::DrawList& dl, const Rect& r, float rad, float stripH, float s, float sw, ui::Rgba accent,
                               bool active, ui::Theme::FrameStyle style) {
  const ui::Rgba ink = ui::mulAlpha(accent, active ? 0.9f : 0.4f);
  const float in = std::round(5.0f * s);
  const Rect inner{r.x0 + in, r.y0 + in, r.x1 - in, r.y1 - in};
  if (inner.x1 - inner.x0 < 4.0f * in || inner.y1 - inner.y0 < 4.0f * in) return;
  dl.addRoundedRectStroke(inner, std::max(0.0f, rad - in), ink, sw);
  const float pitch = 12.0f * s, tooth = 5.0f * s;
  auto row = [&](float y, float dir) {  // teeth along y, pointing down (dir 1) or up (-1)
    const float x0 = inner.x0 + std::max(rad, in), x1 = inner.x1 - std::max(rad, in);
    for (float x = x0; x + pitch <= x1 + 0.5f; x += pitch)
      dl.addTriangleFilled({x + 0.15f * pitch, y}, {x + 0.85f * pitch, y}, {x + 0.5f * pitch, y + dir * tooth}, ink);
  };
  if (style == ui::Theme::FrameStyle::Toothed) {
    row(std::min(r.y1 - in, r.y0 + std::max(stripH, in)), 1.0f);
    return;
  }
  row(inner.y0 + std::max(stripH - in, 0.0f), 1.0f);
  row(inner.y1, -1.0f);
  const float stud = std::round(4.0f * s);
  for (const ui::Vec2 c : {ui::Vec2{inner.x0, inner.y0}, ui::Vec2{inner.x1, inner.y0}, ui::Vec2{inner.x0, inner.y1}, ui::Vec2{inner.x1, inner.y1}})
    dl.addRectFilled({c.x - stud, c.y - stud, c.x + stud, c.y + stud}, ink);
}

// ---- painting -------------------------------------------------------------------------------------------------------

// CI.1: a folded band as an arrangement track: a bare lane's row (its lane is paintLanes'), and right of it the header —
// the track colour's title row (fold triangle, automation toggle, name) over the header's surface, as TrackHeader's.
void StripsGround::paintFoldedHeader(ui::PaintContext& ctx, uint32_t bi, bool dim, float shift, bool placed) {
  const ui::Theme& th = *ctx.res.theme;
  const Band& b = view_.patch().bands[bi];
  ui::DrawList& dl = ctx.dl;
  const float s = deviceScale(), us = ctx.scale.factor;
  WorldRect br = bandNow(bi);
  if (placed) br = {b.x0, b.y, b.x1, b.y + br.y1 - br.y0};
  const float dx = br.x0 - b.x0 + shift, dy = br.y0 - b.y;
  const Rgba col = dim ? ui::lerp(th.surface.panel, ui::hex(b.colour), 0.35f) : ui::hex(b.colour);
  const Rgba ink = ui::rgba(18, 18, 18);
  if (!(b.laneH > 0.0f)) {  // a group's row: no lane, the arrangement's empty one
    const ProjectPatch& pp = view_.patch();
    if (b.folded) dl.addRectFilled(snapRect(deviceRect(pp.laneX0 + dx - shift, br.y0, pp.laneX1 - pp.laneX0, b.h)), th.arrangement.lane);
  }
  const Rect h = snapRect(deviceRect(b.headX0 + dx, br.y0, b.headX1 - b.headX0, br.y1 - br.y0));
  const bool picked = view_.trackPicked(b.track);  // BR25.B: marked as its header in the arrangement is
  const auto mark = [&] {
    if (picked) selected_track::bar(dl, th, toIRect(h), ctx.scale);
  };
  dl.addRectFilled(h, picked ? selected_track::body(th, th.surface.panel) : th.surface.panel);
  const float titleH = std::min(h.y1 - h.y0, std::round(metrics::kTitle * s));
  dl.addRectFilled({h.x0, h.y0, h.x1, h.y0 + titleH}, col);
  dl.addRectStroke(h, th.arrangement.separator, std::max(1.0f, std::round(us)));
  const bool buttons = metrics::kTitle * s >= 8.0f;
  const bool toggle = buttons && b.folded && b.laneH > 0.0f && view_.laneSurface() != nullptr;  // (unfolded: in its title strip)
  if (buttons) {
    LaneRect fr = foldButtonRect(b);
    if (!b.folded) fr = {b.headX0 + 5.0f, b.y + 4.0f, b.headX0 + 17.0f, b.y + 16.0f};
    const Rect f = deviceRect(fr.x0 + dx, fr.y0 + dy, fr.x1 - fr.x0, fr.y1 - fr.y0);
    const float cx = (f.x0 + f.x1) * 0.5f, cy = (f.y0 + f.y1) * 0.5f, hr = (f.x1 - f.x0) * 0.3f;
    if (b.folded) dl.addTriangleFilled({cx - hr * 0.6f, cy - hr}, {cx + hr * 0.8f, cy}, {cx - hr * 0.6f, cy + hr}, ink);
    else dl.addTriangleFilled({cx - hr, cy - hr * 0.6f}, {cx + hr, cy - hr * 0.6f}, {cx, cy + hr * 0.8f}, ink);
  }
  if (toggle) {
    const LaneRect ar = subLaneButtonRect(b);
    const Rect a = snapRect(deviceRect(ar.x0 + dx, ar.y0 + dy, ar.x1 - ar.x0, ar.y1 - ar.y0));
    const float lw = std::max(1.0f, std::round(1.25f * us)), w = a.x1 - a.x0, g = a.y1 - a.y0;
    if (b.subH > 0.0f) dl.addRoundedRectFilled(a, 2.0f * us, ui::withAlpha(ink, 70));
    dl.addRoundedRectStroke(a, 2.0f * us, ui::withAlpha(ink, 150), lw);
    const ui::Vec2 pts[3] = {{a.x0 + w * 0.2f, a.y0 + g * 0.72f}, {a.x0 + w * 0.5f, a.y0 + g * 0.32f}, {a.x0 + w * 0.8f, a.y0 + g * 0.55f}};
    ui::smoothPolyline(dl, pts, 3, ink, lw);
  }
  if (ctx.res.uiFonts == nullptr || ctx.res.text == nullptr) return mark();
  // The name stays readable zoomed out: over the header's whole height once the title row is too thin for it.
  const ui::FontId font = ctx.res.uiFonts->small;
  const auto px = static_cast<float>(ctx.res.text->metrics(font).pixelSize);
  const float x = h.x0 + std::round((toggle ? 36.0f : buttons ? 21.0f : 4.0f) * (buttons ? s : us));
  if (h.y1 - h.y0 < px + 2.0f || h.x1 - x < 12.0f * us) return mark();
  if (titleH < px + 2.0f) dl.addRectFilled({h.x0, h.y0, h.x1, h.y0 + px + 2.0f}, col);
  std::string label = b.name;
  if (!b.active) label += "  (deactivated)";
  paint::text(ctx, font, toIRect({x, h.y0, h.x1 - 3.0f * us, h.y0 + std::max(titleH, px + 2.0f)}), label, ink, ui::TextAlign::Left);
  mark();
}

// CI.2: the header column, over the lanes and (at the canvas's right edge) over the blocks it covers: an unfolded band's
// part in the pass of its mixer's layer, right under it; any other in its band's pass.
void StripsGround::paintMixerColumn(ui::PaintContext& ctx) {
  const ProjectPatch& pp = view_.patch();
  const uint8_t layer = paintLayer();
  const float top = static_cast<float>(ctx.clip.y), bottom = static_cast<float>(ctx.clip.bottom());
  for (uint32_t bi = 0; bi < pp.bands.size(); ++bi) {
    const Band& b = pp.bands[bi];
    const uint8_t mixer = !b.folded && b.mixer != kNone ? liftLayerOf(b.mixer) : uint8_t{0};
    const bool placed = mixer >= kShiftLayer0;
    if ((placed ? mixer : bandLifted(bi) ? uint8_t{1} : uint8_t{0}) != layer) continue;
    const WorldRect br = bandNow(bi);
    const Rect r = deviceRect(b.headX0, placed ? b.y : br.y0, b.headX1 - b.headX0, br.y1 - br.y0);
    if (r.y1 < top || r.y0 > bottom) continue;
    const doc::Track* t = view_.bandTrack(bi);
    paintFoldedHeader(ctx, bi, !b.active || (t != nullptr && t->mixer.mute), placed ? 0.0f : columnDx_, placed);
  }
}

void StripsGround::paint(ui::PaintContext& ctx) {
  // TH.1: the band strips and capsules sit on the theme's ground: their text takes the chrome text tokens.
  const ui::Theme& th = *ctx.res.theme;
  const ProjectPatch& pp = view_.patch();
  ui::DrawList& dl = ctx.dl;
  const ui::IRect clip = ui::intersect(ctx.clip, rect());
  const float s = deviceScale();
  const float us = ctx.scale.factor;
  const float bar = std::max(2.0f, std::round(3.0f * us));
  // Group containers first (outer before inner), then the band strips. TX.groups: a scoped canvas (a group's panel)
  // has no bands to draw.
  // TX.block-drag: the lifted pass draws only the parts of what is dragged (a band by its title, opened frames, capsules).
  // TX.drag-grow: a shift layer's pass the parts of its nodes; the strips and containers are drawn where a drag has grown
  // and shifted them (bandNow / containerNow), in the scene's pass.
  const uint8_t layer = paintLayer();
  const bool liftPass = layer != 0;
  for (const Band& b : pp.bands) {
    if (pp.scoped || liftPass) break;
    if (b.kind != doc::TrackKind::Group) continue;
    const WorldRect cr = containerNow(static_cast<uint32_t>(&b - pp.bands.data()));
    const Rect r = snapRect(deviceRect(cr.x0, cr.y0, cr.x1 - cr.x0, cr.y1 - cr.y0));
    if (!overlaps(r, clip)) continue;
    const Rgba col = ui::hex(b.colour);
    dl.addRectFilled(r, ui::lerp(th.circuit.background, col, b.active ? 0.07f : 0.03f));
    dl.addRectStroke(r, ui::mulAlpha(col, b.active ? 0.8f : 0.35f), std::max(1.0f, std::round(us)));
  }
  const bool names = ctx.res.uiFonts != nullptr && ctx.res.text != nullptr;
  const bool autoToggle = !pp.scoped && !view_.embedded() && view_.laneSurface() != nullptr;
  const bool hazardTrim = th.style.trim == ui::Theme::TrimStyle::Hazard;  // SW.U3 (read once per paint)
  for (const Band& b : pp.bands) {
    if (pp.scoped) break;
    if ((bandLifted(static_cast<uint32_t>(&b - pp.bands.data())) ? 1 : 0) != layer) continue;
    const WorldRect br = bandNow(static_cast<uint32_t>(&b - pp.bands.data()));
    const Rect r = snapRect(deviceRect(br.x0, br.y0, br.x1 - br.x0, br.y1 - br.y0));
    if (!overlaps(r, clip)) continue;
    const Rgba col = ui::hex(b.colour);
    const doc::Track* t = view_.bandTrack(static_cast<uint32_t>(&b - pp.bands.data()));
    const bool dim = !b.active || (t != nullptr && t->mixer.mute);
    // M4 review L13: the track's own colour, lighter (a grey blend of a dark colour read as mud): the body a light
    // alpha of it, the title strip a stronger one.
    const float stripH = metrics::kTitle * s;
    if (b.folded && b.headX1 > b.headX0) {
      if (!pp.mixerColumn) paintFoldedHeader(ctx, static_cast<uint32_t>(&b - pp.bands.data()), dim);
      continue;
    }
    dl.addRectFilled(r, ui::lerp(th.circuit.background, col, dim ? 0.05f : 0.15f));
    const bool picked = !pp.mixerColumn && view_.trackPicked(b.track);  // BR25.B (with the column its header there is marked)
    const Rect strip{r.x0, r.y0, r.x1, std::min(r.y1, std::round(r.y0 + stripH))};
    const Rgba ground = ui::lerp(th.circuit.background, col, dim ? 0.05f : 0.30f);
    if (!dim || picked) dl.addRectFilled(strip, picked ? selected_track::body(th, ground) : ground);
    dl.addRectFilled({r.x0, r.y0, r.x0 + bar, r.y1}, dim ? ui::mulAlpha(col, 0.4f) : col);
    if (picked) selected_track::bar(dl, th, toIRect(strip), ctx.scale);
    // The name in the title strip, at every zoom where the strip is readable (the overview's labels).
    if (names) {
      const ui::FontId font = ctx.res.uiFonts->small;
      const auto px = static_cast<float>(ctx.res.text->metrics(font).pixelSize);
      // TMM.13-fix2 (MM review "UI and aesthetic" 3): only where the strip holds the name; thinner (zoomed out) the name
      // is a pill drawn over the band's blocks (paintOverlay), not text running down under its lane window.
      if ((stripH >= px + 2.0f || lod() == Lod::Near) && r.y1 - r.y0 >= px + 2.0f) {
        const float h = std::clamp(stripH, px + 2.0f, r.y1 - r.y0);
        // TL.1: the fold triangle before the name; TL.2: and the automation toggle (with an arrangement to edit in).
        const float fold = std::round((autoToggle ? 28.0f : 14.0f) * s);
        const ui::IRect box{static_cast<int32_t>(r.x0 + bar + 6.0f + fold), static_cast<int32_t>(r.y0),
                            static_cast<int32_t>(std::min(r.x1 - r.x0 - bar - 10.0f - fold, 360.0f * us)), static_cast<int32_t>(h)};
        std::string label = b.name;
        if (!b.active) label += "  (deactivated)";
        int32_t adv = paint::text(ctx, font, box, label, dim ? th.text.disabled : th.text.primary, ui::TextAlign::Left);
        if (!b.linkedNames.empty()) {  // CV.2: what its cables reach that is not shown (the band's menu shows them)
          const auto gap = static_cast<int32_t>(std::round(14.0f * us));
          const ui::IRect more{box.x + adv + gap, box.y, static_cast<int32_t>(r.x1 - 10.0f * us) - box.x - adv - gap, box.h};
          if (more.w > static_cast<int32_t>(40.0f * us))
            adv += gap + paint::text(ctx, font, more, "cabled with " + b.linkedNames + " (not shown)", th.text.disabled, ui::TextAlign::Left);
        }
        // SW.U3 (TH.3 leftover, trim Hazard: the mock C's band headers): a hazard block after the track's name.
        if (hazardTrim && adv > 0 && stripH >= 8.0f) {
          const float x0 = static_cast<float>(box.x + adv) + std::round(10.0f * us), w = std::round(56.0f * s);
          const float inset = std::round(stripH * 0.22f);
          if (x0 + w <= r.x1 - 4.0f * us)
            paintHazard(dl, snapRect({x0, r.y0 + inset, x0 + w, r.y0 + stripH - inset}), std::max(2.0f, 5.0f * s),
                        ui::mulAlpha(th.accent.primary, dim ? 0.45f : 1.0f), ui::lerp(th.circuit.background, ui::rgba(0, 0, 0), 0.5f));
        }
      }
    }
    // SW.U3 (TH.3 leftover): the separator above the master as a hazard strip across the gap over its band.
    if (hazardTrim && b.kind == doc::TrackKind::Master) {
      const float gap = metrics::kBandGap * s;
      paintHazard(dl, snapRect({r.x0, r.y0 - gap * 0.85f, r.x1, r.y0 - gap * 0.15f}), std::max(2.0f, 4.0f * s), th.accent.primary,
                  ui::lerp(th.circuit.background, ui::rgba(0, 0, 0), 0.5f));
    }
    // TL.1: the fold triangle (down: the circuit shown; right: folded to the title strip and the lane).
    if (!pp.scoped && !view_.embedded() && stripH >= 8.0f) {
      const LaneRect fr = ProjectCanvas::foldButtonRect(b);
      const float dyb = br.y0 - b.y;
      const Rect f = deviceRect(fr.x0, fr.y0 + dyb, fr.x1 - fr.x0, fr.y1 - fr.y0);
      const float cx = (f.x0 + f.x1) * 0.5f, cy = (f.y0 + f.y1) * 0.5f, hr = (f.x1 - f.x0) * 0.3f;
      const Rgba ink = dim ? th.text.disabled : th.text.primary;
      if (b.folded) dl.addTriangleFilled({cx - hr * 0.6f, cy - hr}, {cx + hr * 0.8f, cy}, {cx - hr * 0.6f, cy + hr}, ink);
      else dl.addTriangleFilled({cx - hr, cy - hr * 0.6f}, {cx + hr, cy - hr * 0.6f}, {cx, cy + hr * 0.8f}, ink);
      // TL.2: the automation toggle — a small envelope (a ramp with a breakpoint); lit while the sub-lanes show.
      if (autoToggle && b.laneH > 0.0f) {
        const LaneRect ar = ProjectCanvas::subLaneButtonRect(b);
        const Rect a = snapRect(deviceRect(ar.x0, ar.y0 + dyb, ar.x1 - ar.x0, ar.y1 - ar.y0));
        const bool on = b.subH > 0.0f;
        const float lw = std::max(1.0f, std::round(1.25f * us));
        if (on) dl.addRoundedRectFilled(a, 2.0f * us, ui::mulAlpha(th.automation.line, 0.30f));
        dl.addRoundedRectStroke(a, 2.0f * us, ui::mulAlpha(on ? th.automation.line : ink, on ? 0.9f : 0.45f), lw);
        const float w = a.x1 - a.x0, hgt = a.y1 - a.y0;
        const ui::Vec2 p0{a.x0 + w * 0.2f, a.y0 + hgt * 0.72f}, p1{a.x0 + w * 0.5f, a.y0 + hgt * 0.32f}, p2{a.x0 + w * 0.8f, a.y0 + hgt * 0.55f};
        const Rgba lc = on ? th.automation.line : ink;
        const ui::Vec2 pts[3] = {p0, p1, p2};
        ui::smoothPolyline(dl, pts, 3, lc, lw);
        dl.addCircleFilled(p1, std::max(1.5f, 1.6f * us), lc);
      }
    }
  }
}

void StripsGround::paintGroups(ui::PaintContext& ctx) {
  const ui::Theme& th = *ctx.res.theme;
  const ProjectPatch& pp = view_.patch();
  ui::DrawList& dl = ctx.dl;
  const ui::IRect clip = ui::intersect(ctx.clip, rect());
  const float s = deviceScale();
  const float us = ctx.scale.factor;
  const uint8_t layer = paintLayer();
  const bool names = ctx.res.uiFonts != nullptr && ctx.res.text != nullptr;
  // TX.groups: opened groups' capsules (a rounded frame with its title strip; its contents are scene nodes over it).
  // GU.2: nested capsules come after their parent in the model, so each is drawn over the one it sits in. An instrument
  // group (the outermost group fed notes) is drawn as an instrument: the instruments' accent, a heavier frame, and its
  // kind and polyphony in the title strip ("Instrument · 16 voices") where a plain group shows its device count.
  const bool laneStacks = lod() != Lod::Far;
  const ui::Theme::FrameStyle frameStyle = th.style.frame;  // TH.2
  const bool hazard = th.style.trim == ui::Theme::TrimStyle::Hazard;  // TH.3
  for (const Node& n : pp.nodes) {
    if (!n.group || !n.groupOpen || n.folded) continue;
    if (liftLayerOf(static_cast<uint32_t>(&n - pp.nodes.data())) != layer) continue;
    const WorldRect fr = frameNow(static_cast<uint32_t>(&n - pp.nodes.data()));  // TX.drag-grow: grown by a drag
    const Rect r = snapRect(deviceRect(fr.x0, fr.y0, fr.x1 - fr.x0, fr.y1 - fr.y0));
    if (!overlaps(r, clip)) continue;
    const Rgba accent = n.instrument ? th.accent.primary : th.circuit.wireAudio;
    presetSlots_.erase(n.device.value);  // PS.1 (put back below where it is drawn)
    // TMM.13-fix2 (MM review "UI and aesthetic" 9: "a grouped capsule", the user's word): pill-round ends — a short
    // capsule is a true stadium, a tall one keeps a 28-unit radius so its contents stay inside the curve.
    // TH.2: a toothed board or an ornate tile has square-ish corners (Theme::Style::frame, read once above the loop).
    const float rad = frameStyle == ui::Theme::FrameStyle::Rounded ? std::min(std::round(28.0f * s), (r.y1 - r.y0) * 0.5f)
                      : frameStyle == ui::Theme::FrameStyle::Toothed ? std::min(std::round(8.0f * s), (r.y1 - r.y0) * 0.5f)
                                                                     : 0.0f;
    const float stripH = std::round(metrics::kCapsuleTitle * s);
    const float sw = std::max(1.0f, std::round(circuit::strokeWidth(s)));
    const bool sel = view_.selectedGroup() == n.device;
    // A nested capsule's body a step lighter than its parent's, so the levels read apart.
    uint32_t depth = 0;
    for (uint32_t c = n.capsule; c != kNone && c < pp.nodes.size() && depth < 16; c = pp.nodes[c].capsule) ++depth;
    // (TH.2: an ornate tile is the tile colour itself, not a tint of the ground.)
    const float body = frameStyle == ui::Theme::FrameStyle::Ornate ? 0.95f : std::min(0.6f + 0.12f * static_cast<float>(depth), 0.95f);
    dl.addRoundedRectFilled(r, rad, ui::lerp(th.circuit.background, th.circuit.subcircuitFill, n.active ? body : 0.3f));
    if (stripH >= 3.0f)
      dl.addRoundedRectFilled({r.x0, r.y0, r.x1, std::min(r.y1, r.y0 + std::max(stripH, rad))}, rad,
                              ui::lerp(th.circuit.background, accent, n.active ? (n.instrument ? 0.26f : 0.18f) : 0.08f));
    const float frame = n.instrument ? 1.5f * sw : sw;
    dl.addRoundedRectStroke(r, rad, sel ? th.circuit.selected : ui::mulAlpha(accent, n.active ? 0.9f : 0.4f), sel ? 2.0f * sw : frame);
    if (frameStyle != ui::Theme::FrameStyle::Rounded && s * 8.0f >= 3.0f) paintFrameOrnament(dl, r, rad, stripH, s, sw, accent, n.active, frameStyle);
    // TH.3: a hazard block at the title strip's right end, left of the panel button (where the strip has room).
    if (hazard && stripH >= 8.0f && r.x1 - r.x0 >= 260.0f * s) {
      // (clear of the strip's right-end buttons: the panel button and the group's lamp left of it)
      const float right = r.x1 - (std::max(10.0f, std::min(28.0f, n.h * 0.5f) * 0.6f) + 48.0f) * s, inset = std::round(stripH * 0.22f);
      paintHazard(dl, snapRect({right - 60.0f * s, r.y0 + inset, right, r.y0 + stripH - inset}), std::max(2.0f, 5.0f * s),
                  ui::mulAlpha(accent, n.active ? 1.0f : 0.45f), ui::lerp(th.circuit.background, ui::rgba(0, 0, 0), 0.5f));
    }
    // GU.5: the panel-window button at the title strip's right end (a small window glyph; lit while its window is open).
    if (stripH >= 12.0f && !view_.embedded()) {
      const LaneRect br = ProjectPatchView::panelButtonRect(n);
      const float ox = fr.x1 - (n.x + n.w), oy = fr.y0 - n.y;  // TX.drag-grow: at the grown frame's top-right
      const Rect b = snapRect(deviceRect(br.x0 + ox, br.y0 + oy, br.x1 - br.x0, br.y1 - br.y0));
      if (b.x0 > r.x0 + rad) {
        const bool on = view_.panelWindowOpen(n.device);
        const float bw = std::max(1.0f, std::round(us));
        const float inset = std::round((b.y1 - b.y0) * 0.2f);
        const Rect g{b.x0 + inset, b.y0 + inset, b.x1 - inset, b.y1 - inset};
        const ui::Rgba ink = on ? th.circuit.selected : ui::mulAlpha(th.text.primary, 0.85f);
        if (on) dl.addRoundedRectFilled(b, 3.0f * us, ui::mulAlpha(th.circuit.selected, 0.35f));
        dl.addRectStroke(g, ink, bw);
        dl.addRectFilled({g.x0, g.y0, g.x1, g.y0 + std::max(bw, std::round((g.y1 - g.y0) * 0.28f))}, ink);
      }
    }
    if (names && stripH >= 8.0f) {
      const ui::FontId font = ctx.res.uiFonts->small;
      const auto px = static_cast<float>(ctx.res.text->metrics(font).pixelSize);
      if (stripH >= px + 2.0f) {
        // (TH.2: a square-cornered frame keeps the title clear of its inner line.)
        const float tin = frameStyle == ui::Theme::FrameStyle::Rounded ? rad : std::max(rad, std::round(14.0f * s));
        const ui::IRect box{static_cast<int32_t>(r.x0 + tin), static_cast<int32_t>(r.y0), static_cast<int32_t>(r.x1 - r.x0 - 2.0f * tin),
                            static_cast<int32_t>(stripH)};
        int32_t adv = paint::text(ctx, font, box, n.title, th.text.primary, ui::TextAlign::Left);
        const int32_t gap = static_cast<int32_t>(std::round(10.0f * us));
        // PS.1: a built-in module's preset after its name (a click opens the list), clear of the strip's right-end buttons.
        if (adv > 0)
          if (const std::string preset = presetSlotText(view_.context(), n.device); !preset.empty()) {
            const int32_t x = box.x + adv + gap, right = static_cast<int32_t>(r.x1 - 72.0f * s);
            const int32_t want = ctx.res.text->measure(font, preset);
            if (x + want <= right) {
              paint::text(ctx, font, {x, box.y, want + 2, box.h}, preset, preset == "Presets" ? ui::lerp(th.text.disabled, th.text.primary, 0.5f) : accent,
                          ui::TextAlign::Left);
              presetSlots_[n.device.value] = {static_cast<float>(x) - 4.0f * us, r.y0, static_cast<float>(x + want) + 4.0f * us, r.y0 + stripH};
              adv += gap + want;
            }
          }
        const std::string count =
            n.instrument ? std::string("Instrument") + (n.voices == 1 ? " \xC2\xB7 mono" : n.voices > 1 ? " \xC2\xB7 " + std::to_string(n.voices) + " voices" : "")
                         : std::to_string(n.members.size()) + (n.members.size() == 1 ? " device" : " devices");
        if (adv > 0 && adv + gap + 12 < box.w)
          paint::text(ctx, font, {box.x + adv + gap, box.y, box.w - adv - gap, box.h}, count,
                      ui::lerp(th.text.disabled, th.text.primary, 0.85f), ui::TextAlign::Left);  // TMM.13-fix2: was 2.79:1
      }
    }
    // FD.13: the lane stacks of the modules in it, over its body (clipped under its title strip: laneClip).
    if (laneStacks) paintLaneTabs(ctx, static_cast<uint32_t>(&n - pp.nodes.data()));
  }
}

void StripsGround::paintNames(ui::PaintContext& ctx, std::vector<Rect>& placed) {
  const ui::Theme& th = *ctx.res.theme;
  const ProjectPatch& pp = view_.patch();
  ui::DrawList& dl = ctx.dl;
  const ui::IRect clip = ui::intersect(ctx.clip, rect());
  const float us = ctx.scale.factor;
  const uint8_t layer = paintLayer();
  ui::TextSystem& ts = *ctx.res.text;
  const ui::FontId font = ctx.res.uiFonts->small;
  const auto px = static_cast<float>(ts.metrics(font).pixelSize);
  const float pad = std::round(3.0f * us), lh = std::round(px + 4.0f * us);
  // TMM.13-fix2 (MM review "UI and aesthetic" 3): the bands' own titles first, so a block's pill never covers one (the
  // lane windows' "Notes" sat on "Keys", "Pad", "Mod"): it moves into its block's top, or is left out.
  for (const Band& b : pp.bands) {
    if (pp.scoped) break;
    if ((bandLifted(static_cast<uint32_t>(&b - pp.bands.data())) ? 1 : 0) != layer) continue;
    const WorldRect bw = bandNow(static_cast<uint32_t>(&b - pp.bands.data()));
    const Rect br = snapRect(deviceRect(bw.x0, bw.y0, bw.x1 - bw.x0, bw.y1 - bw.y0));
    if (!overlaps(br, clip) || br.y1 - br.y0 < px + 2.0f) continue;
    if (b.folded && b.headX1 > b.headX0) continue;  // CI.1: its header has the name
    const float bar = std::max(2.0f, std::round(3.0f * us));
    const ui::TextRun run = ts.shape(font, b.name);
    const float stripH = metrics::kTitle * deviceScale();
    if (stripH >= px + 2.0f) {  // the strip holds the name (paintUnderlay): keep pills off it
      placed.push_back({br.x0, br.y0, br.x0 + bar + 6.0f + static_cast<float>(run.advance) + 4.0f * us, br.y0 + stripH});
      continue;
    }
    // The band's name as a pill at its top-left corner, over its blocks (they would hide text under them).
    const Rect box{br.x0 + bar + 1.0f, br.y0 + 1.0f, br.x0 + bar + 1.0f + static_cast<float>(run.advance) + 2.0f * pad, br.y0 + 1.0f + lh};
    placed.push_back(box);
    dl.addRoundedRectFilled(box, 2.0f * us, ui::withAlpha(th.surface.sunken, 235));
    // (SW.U2: the chrome's text on the chrome's sunken pill: Cream Board's pill is light)
    ui::TextSystem::drawRun(dl, run, {box.x0 + pad, static_cast<float>(paint::capCentredBaseline(static_cast<int32_t>(box.y0), static_cast<int32_t>(lh), static_cast<uint32_t>(px)))},
                            th.text.primary);
    // SW.U3 (trim Hazard, as paintUnderlay's in the strip): the band header's hazard block after the pill.
    if (th.style.trim == ui::Theme::TrimStyle::Hazard) {
      const float x0 = box.x1 + std::round(4.0f * us), w = std::round(std::max(28.0f * us, 56.0f * deviceScale()));
      if (x0 + w <= br.x1 - 4.0f * us) {
        const Rect hz = snapRect({x0, box.y0 + 1.0f, x0 + w, box.y1 - 1.0f});
        paintHazard(dl, hz, std::max(2.0f, std::round(3.0f * us)), th.accent.primary, ui::withAlpha(th.surface.sunken, 235));
        placed.push_back(hz);
      }
    }
  }
}

// ---- hits -----------------------------------------------------------------------------------------------------------

uint32_t StripsGround::bandAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  const graph::Point2 w = toWorld(d);
  for (uint32_t i = static_cast<uint32_t>(pp.bands.size()); i-- > 0;) {
    const Band& b = pp.bands[i];
    if (w.y >= b.y && w.y <= b.y + b.h && w.x >= b.x0 - 8.0f) return i;
  }
  return kNone;
}

uint32_t StripsGround::columnBandAt(Vec2 d) const {
  const ProjectPatch& pp = view_.patch();
  if (!pp.mixerColumn) return kNone;
  const graph::Point2 w = toWorld(d);
  for (uint32_t i = 0; i < pp.bands.size(); ++i) {
    const Band& b = pp.bands[i];
    if (w.x >= b.headX0 + columnDx_ && w.x <= b.headX1 + columnDx_ && w.y >= b.y && w.y <= b.y + b.h) return i;
  }
  return kNone;
}

// ---- TX.drag-grow: the band and the capsules a drag is in grow live (project_patch_view.h "TX.drag-grow") -----------

void StripsGround::updateGrow() {
  ProjectPatchView& v = view_;
  const ProjectPatch& pp = v.patch();
  const ProjectScene& ps = v.scene();
  const size_t nn = pp.nodes.size(), nb = pp.bands.size();
  for (uint8_t& k : liftModel_)
    if (k > 1) k = 0;
  growing_ = false;
  shiftScene_.clear();
  shiftLayers_.clear();
  shiftOffsets_.clear();
  auto finish = [&] {
    if (!growing_ && liftModel_.size() == nn) shiftColumnNodes();  // CI.2
    setNodeShift(shiftScene_, shiftLayers_, shiftOffsets_);
  };
  if (!liftBuilt_ || dragNode_ >= nn || liftModel_.size() != nn) return finish();
  // Where the drop will put the dragged blocks: finishDeviceMove's / finishMixerMove's / a nudge's rule, on the model as
  // laid out (so the growth never feeds back into it).
  enum class Plan : uint8_t { None, InPlace, Into, Band };
  Plan plan = Plan::None;
  uint32_t into = kNone, toBand = kNone;
  const Node& moved = pp.nodes[dragNode_];
  const uint32_t under = bandAt(last_);
  switch (drag_) {
    case Drag::Nudge: plan = Plan::InPlace; break;
    case Drag::MoveMixer: plan = moved.kind == NodeKind::Mixer && under == moved.band ? Plan::InPlace : Plan::None; break;
    case Drag::MoveDevice: {
      if (v.panelWindowAt(last_) != nullptr) break;  // GU.5: its controls go onto the panel; the blocks stay
      if (drop_.node != kNone) break;                // CD.1: beside a block: not where the drag has them
      const graph::Point2 w = toWorld(last_);
      auto openUnder = [&](uint32_t band) {  // the innermost opened capsule under the pointer (not the block or in it)
        uint32_t found = kNone;
        for (uint32_t i = 0; i < nn; ++i) {
          const Node& c = pp.nodes[i];
          if (i != dragNode_ && c.group && c.groupOpen && (band == kNone || c.band == band) && w.x >= c.x && w.x <= c.x + c.w &&
              w.y >= c.y && w.y <= c.y + c.h && !insideNode(pp, i, dragNode_))
            found = i;
        }
        // MX.11: an editable circuit area holds a drop as a capsule does (finishDeviceMove)
        if (const uint32_t a = areaAt(w, dragNode_); a != kNone && (band == kNone || pp.nodes[a].band == band) && (found == kNone || a > found))
          found = a;
        return found;
      };
      if (v.freeRack()) {
        if (!rect().contains(last_)) break;
        toBand = moved.band;
        if (dragDevices_.size() > 1) {
          plan = Plan::InPlace;
          break;
        }
        into = openUnder(kNone);
        const bool regroup = moved.capsule != kNone ? into != moved.capsule : into != kNone;
        plan = !regroup ? Plan::InPlace : into != kNone ? Plan::Into : Plan::Band;
        break;
      }
      if (under == kNone) break;
      toBand = under;
      if (dragDevices_.size() > 1) {
        plan = under == moved.band ? Plan::InPlace : Plan::Band;
        break;
      }
      if (pp.scoped && !pp.rooted && moved.group) break;
      into = openUnder(under);
      if (moved.capsule != kNone) {
        if (into == moved.capsule) plan = Plan::InPlace;
        else if (under == moved.band) plan = into != kNone ? Plan::Into : Plan::Band;
      } else if (into != kNone && under == moved.band) {
        plan = Plan::Into;
      } else {
        plan = under == moved.band ? Plan::InPlace : Plan::Band;
      }
      break;
    }
    default: break;  // a band by its title: nothing grows
  }
  if (plan == Plan::None) return finish();
  // The blocks the drop places (the dragged selection's tops) and where each goes: its capsule (kNone: its band's level)
  // and its band. Their rects: where the drag has them, the offset rounded as the nudge rounds it.
  const float s = std::max(deviceScale(), 1e-6f);
  float dx = std::round((last_.x - press_.x) / s);
  const float dy = std::round((last_.y - press_.y) / s);
  growTop_.assign(nn, 0);
  thread_local std::vector<uint32_t> tops;
  tops.clear();
  if (dragDevices_.empty()) growTop_[dragNode_] = 1, tops.push_back(dragNode_);
  for (const doc::DeviceId d : dragDevices_)
    if (const uint32_t n = pp.nodeOf(d); n != kNone && n < nn && growTop_[n] == 0) growTop_[n] = 1, tops.push_back(n);
  // BR22.B: top-level blocks stop at the band's left edge (the nudge's rule).
  float liftDx = (last_.x - press_.x) / s;
  if (plan == Plan::InPlace) {
    thread_local std::vector<uint32_t> ids;
    ids.clear();
    for (const uint32_t t : tops) ids.push_back(pp.nodes[t].device.value);
    if (const float held = v.heldAtWall(ids, dx); held != dx) dx = liftDx = std::round(held);
  }
  auto capsuleOf = [&](uint32_t t) { return plan == Plan::InPlace ? pp.nodes[t].capsule : plan == Plan::Into ? into : kNone; };
  auto bandOf = [&](uint32_t t) { return plan == Plan::InPlace ? pp.nodes[t].band : plan == Plan::Into ? pp.nodes[into].band : toBand; };
  thread_local std::vector<uint8_t> affected;
  affected.assign(nb, 0);
  for (const uint32_t t : tops)
    if (bandOf(t) < nb) affected[bandOf(t)] = 1;
  auto rectOf = [&](uint32_t k) -> WorldRect {
    const Node& n = pp.nodes[k];
    if (liftModel_[k] == 1) return {n.x + dx, n.y + dy, n.x + n.w + dx, n.y + n.h + dy};
    if (n.group && n.groupOpen) return growFrame_[k];
    return {n.x, n.y, n.x + n.w, n.y + n.h};
  };
  // Capsules, inner first (a nested one comes after its parent in the model): the layout's growth, from these rects.
  growFrame_.resize(nn);
  for (uint32_t i = static_cast<uint32_t>(nn); i-- > 0;) {
    const Node& c = pp.nodes[i];
    if (!c.group || !c.groupOpen) continue;
    WorldRect r{c.x, c.y, c.x + c.w, c.y + c.h};
    if (liftModel_[i] != 1 && c.band < nb && affected[c.band] != 0) {
      // BR.H: the layout's rule — the frame fits what it holds (with its margins); empty, its slot.
      WorldRect box{1e30f, 1e30f, -1e30f, -1e30f};
      auto add = [&](const WorldRect& q) {
        box.x0 = std::min(box.x0, q.x0), box.x1 = std::max(box.x1, q.x1);
        box.y0 = std::min(box.y0, q.y0), box.y1 = std::max(box.y1, q.y1);
      };
      for (const uint32_t k : c.members)
        if (k < nn && (growTop_[k] == 0 || capsuleOf(k) == i)) add(rectOf(k));
      for (const uint32_t t : tops)  // a block dropped into it
        if (capsuleOf(t) == i && pp.nodes[t].capsule != i) add(rectOf(t));
      r = box.x0 <= box.x1 ? WorldRect{box.x0 - c.fitL, box.y0 - c.fitT, box.x1 + c.fitR, box.y1 + c.fitB}
                           : WorldRect{c.frameX0, c.frameY0, c.frameX1, c.frameY1};
    }
    growFrame_[i] = r;
  }
  // Bands: down to their blocks and right to them (the layout's rule), then the bands under one shift by its growth.
  // BR22.B: what would grow past a band's left edge pushes the band's blocks right instead (the layout's holdWall): the
  // ones not dragged shift, the dragged ones stay that much right of the pointer.
  growWall_.assign(nb, 0.0f);
  for (uint32_t bi = 0; bi < nb; ++bi) {
    const Band& b = pp.bands[bi];
    if (pp.scoped || affected[bi] == 0 || b.folded) continue;
    float left = 1e30f;
    for (const uint32_t d : b.devices)
      if (d < nn && growTop_[d] == 0 && pp.nodes[d].capsule == kNone) left = std::min(left, rectOf(d).x0);
    for (const uint32_t t : tops)
      if (capsuleOf(t) == kNone && bandOf(t) == bi && pp.nodes[t].kind == NodeKind::Device) left = std::min(left, rectOf(t).x0);
    if (left < 1e29f) growWall_[bi] = std::max(0.0f, std::ceil(bandWall(b) - left - 0.01f));
    if (growWall_[bi] > 0.0f)
      for (uint32_t i = 0; i < nn; ++i)
        if (pp.nodes[i].band == bi && pp.nodes[i].group && pp.nodes[i].groupOpen) growFrame_[i].x0 += growWall_[bi], growFrame_[i].x1 += growWall_[bi];
  }
  const float wallNow = dragNode_ < nn && bandOf(dragNode_) < nb ? growWall_[bandOf(dragNode_)] : 0.0f;
  setNodeDrag(liftScene_, {liftDx + wallNow, (last_.y - press_.y) / s});
  growBand_.resize(nb);
  growDelta_.assign(nb, 0.0f);
  growShift_.assign(nb, 0.0f);
  growMixer_.assign(nb, 0.0f);
  auto roundUp4 = [](float x) { return std::ceil(x / 4.0f) * 4.0f; };
  for (uint32_t bi = 0; bi < nb; ++bi) {
    const Band& b = pp.bands[bi];
    growBand_[bi] = {b.x0, b.y, b.x1, b.y + b.h};
    if (pp.scoped || affected[bi] == 0) continue;
    // A mixer the user has not placed sits right of the band's blocks (the layout's placeMixer): it follows them.
    const float wall = growWall_[bi];
    auto placed = [&](uint32_t k) {  // where block k is shown (an opened group's frame has the shift: growFrame_)
      WorldRect q = rectOf(k);
      if (liftModel_[k] == 1 || !(pp.nodes[k].group && pp.nodes[k].groupOpen)) q.x0 += wall, q.x1 += wall;
      return q;
    };
    if (b.mixer < nn && !b.mixerFollows && !pp.mixerColumn && growTop_[b.mixer] == 0) {  // … one the user placed gives way
      const Node& mx = pp.nodes[b.mixer];
      float to = b.mixerPlacedX;
      auto past = [&](uint32_t k) {
        const WorldRect q = placed(k);
        if (mixerGivesWay(to, mx.y, mx.h, q.x0, q.y0, q.y1 - q.y0)) to = std::max(to, q.x1 + metrics::kMixerRoom);
      };
      for (const uint32_t d : b.devices)
        if (growTop_[d] == 0 && pp.nodes[d].capsule == kNone) past(d);
      for (const uint32_t t : tops)
        if (capsuleOf(t) == kNone && bandOf(t) == bi) past(t);
      growMixer_[bi] = to - mx.x;
    }
    if (b.mixer < nn && b.mixerFollows && growTop_[b.mixer] == 0) {
      float right = -1e30f;
      auto reach = [&](uint32_t k) {
        if (k < nn && growTop_[k] == 0 && pp.nodes[k].capsule == kNone) right = std::max(right, placed(k).x1);
      };
      if (b.source != kNone && pp.nodes[b.source].kind != NodeKind::Lane) reach(b.source);
      for (const uint32_t d : b.devices) reach(d);
      for (const uint32_t t : tops)
        if (capsuleOf(t) == kNone && bandOf(t) == bi) right = std::max(right, placed(t).x1);
      growMixer_[bi] = std::max(b.mixerX0, right + metrics::kMixerRoom) - pp.nodes[b.mixer].x;
    }
    const float base = b.y + b.baseH - laneBlock(b);  // TL.1: the circuit's bottom (the lane stays under it)
    float bottom = base - metrics::kBandPad, x1 = b.baseX1;
    auto take = [&](const WorldRect& q, bool down) {
      if (down) bottom = std::max(bottom, q.y1);
      x1 = std::max(x1, q.x1 + 12.0f);
    };
    auto keep = [&](uint32_t k, bool down, float ox) {
      if (k == kNone || k >= nn || growTop_[k] != 0) return;
      WorldRect q = rectOf(k);
      q.x0 += ox, q.x1 += ox;
      take(q, down);
    };
    if (b.source != kNone && pp.nodes[b.source].kind != NodeKind::Lane) keep(b.source, false, 0.0f);
    keep(b.tuning, true, 0.0f);  // BR.tuning-block: an opened tuning block holds the band down too
    for (const uint32_t d : b.devices) keep(d, true, placed(d).x0 - rectOf(d).x0);
    keep(b.mixer, true, growMixer_[bi]);
    keep(b.output, true, growMixer_[bi]);
    for (const uint32_t t : tops)
      if (capsuleOf(t) == kNone && bandOf(t) == bi) take(placed(t), true);
    const float h = b.baseH + std::max(0.0f, roundUp4(bottom + metrics::kBandPad - base));
    growDelta_[bi] = h - b.h;
    growBand_[bi].y1 = b.y + h;
    growBand_[bi].x1 = x1;
  }
  for (uint32_t a = 0; a < nb; ++a) {
    if (growDelta_[a] == 0.0f) continue;
    const float below = pp.bands[a].y + pp.bands[a].h - 0.5f;
    for (uint32_t j = 0; j < nb; ++j)
      if (j != a && pp.bands[j].y >= below) growShift_[j] += growDelta_[a];
  }
  for (uint32_t j = 0; j < nb; ++j) growBand_[j].y0 += growShift_[j], growBand_[j].y1 += growShift_[j];
  // Group containers from those strips (the layout's rule; inner groups first).
  growCont_.resize(nb);
  for (uint32_t i = static_cast<uint32_t>(nb); i-- > 0;) {
    const Band& b = pp.bands[i];
    if (b.kind != doc::TrackKind::Group) {
      growCont_[i] = {b.cx0, b.cy0, b.cx1, b.cy1};
      continue;
    }
    const WorldRect& sb = growBand_[i];
    WorldRect c{sb.x0 - 4.0f, sb.y0 - 4.0f, sb.x1 + 4.0f, sb.y1 + 4.0f};
    if (b.lastMember != kNone)
      for (uint32_t m = i + 1; m <= b.lastMember && m < nb; ++m) {
        const bool grp = pp.bands[m].kind == doc::TrackKind::Group;
        const WorldRect& mb = grp ? growCont_[m] : growBand_[m];
        c.x0 = std::min(c.x0, mb.x0 - 4.0f);
        c.x1 = std::max(c.x1, mb.x1 + 4.0f);
        c.y1 = std::max(c.y1, mb.y1 + 4.0f);
      }
    growCont_[i] = c;
  }
  growing_ = true;
  // What moves without being dragged: everything on a shifted band, a grown capsule's terminals (at its edges). One
  // canvas layer per distinct offset (a few: one per band that grows, two per capsule).
  constexpr uint8_t k0 = circuit::CircuitCanvas::kShiftLayer0;
  auto layerOf = [&](graph::Point2 o) -> uint8_t {
    for (size_t k = 0; k < shiftOffsets_.size(); ++k)
      if (shiftOffsets_[k] == o) return static_cast<uint8_t>(k0 + k);
    if (shiftOffsets_.size() + k0 >= 0xF0) return 0;  // (never: bounded by the bands and capsules)
    shiftOffsets_.push_back(o);
    return static_cast<uint8_t>(k0 + shiftOffsets_.size() - 1);
  };
  for (uint32_t k = 0; k < nn; ++k) {
    if (liftModel_[k] == 1) continue;
    const Node& n = pp.nodes[k];
    graph::Point2 o{0.0f, n.band < nb ? growShift_[n.band] : 0.0f};
    if (n.band < nb && (k == pp.bands[n.band].mixer || k == pp.bands[n.band].output)) o.x = growMixer_[n.band] + columnDx_;
    if (n.band < nb && growWall_[n.band] > 0.0f && (n.kind == NodeKind::Device || n.kind == NodeKind::Terminal || n.kind == NodeKind::Strip)) o.x = growWall_[n.band];
    if (n.kind == NodeKind::Terminal && n.capsule < nn) {
      const Node& c = pp.nodes[n.capsule];
      if (k == c.groupIn) o.x = growFrame_[n.capsule].x0 - c.x;
      else if (k == c.groupOut) o.x = growFrame_[n.capsule].x1 - (c.x + c.w);
    }
    if (n.kind == NodeKind::Strip && n.capsule < nn && pp.nodes[n.capsule].groupOpen) {  // BR22.B: at its frame's bottom right
      const Node& c = pp.nodes[n.capsule];
      o.x = growFrame_[n.capsule].x1 - (c.x + c.w);
      o.y += growFrame_[n.capsule].y1 - (c.y + c.h);
    }
    if (o.x != 0.0f || o.y != 0.0f) liftModel_[k] = layerOf(o);
  }
  for (uint32_t sv = 0; sv < ps.modelNode.size(); ++sv) {
    const uint32_t m = ps.modelNode[sv];
    if (m < nn && liftModel_[m] >= k0) {
      shiftScene_.push_back(sv);
      shiftLayers_.push_back(static_cast<uint8_t>(liftModel_[m] - k0));
    }
  }
  finish();
}

// ---- CI.2: the header column at the canvas's right edge (project_patch_view.h columnShift) ------------------------------

void StripsGround::shiftColumnNodes() {
  const ProjectPatch& pp = view_.patch();
  if (columnDx_ == 0.0f || !pp.mixerColumn) return;
  const float s = std::max(deviceScale(), 1e-6f);
  const ProjectScene& ps = view_.scene();
  auto layerOf = [&](graph::Point2 o) {
    size_t k = 0;
    while (k < shiftOffsets_.size() && !(shiftOffsets_[k] == o)) ++k;
    if (k == shiftOffsets_.size()) shiftOffsets_.push_back(o);
    return static_cast<uint8_t>(k);
  };
  thread_local std::vector<std::pair<uint32_t, uint8_t>> found;  // (scene node, layer): the canvas wants them sorted
  found.clear();
  for (uint32_t bi = 0; bi < pp.bands.size(); ++bi)
    for (const uint32_t n : {pp.bands[bi].mixer, pp.bands[bi].output}) {
      if (n == kNone || pp.nodes[n].folded || n >= ps.sceneNode.size() || ps.sceneNode[n] == kNone || liftModel_[n] == 1) continue;
      const uint8_t k = layerOf({columnDx_, bandLifted(bi) ? (last_.y - press_.y) / s : 0.0f});  // (a dragged band's: with it)
      liftModel_[n] = static_cast<uint8_t>(kShiftLayer0 + k);
      found.emplace_back(ps.sceneNode[n], k);
    }
  std::sort(found.begin(), found.end());
  for (const auto& [n, k] : found) shiftScene_.push_back(n), shiftLayers_.push_back(k);
}

void StripsGround::updateColumn(bool force) {
  const ProjectPatch& pp = view_.patch();
  float dx = 0.0f;
  if (pp.mixerColumn && !pp.bands.empty() && scene() && view_.context().viewPrefs().circuitPinMixers) {
    const float s = deviceScale(), w = static_cast<float>(rect().w);
    const Band& b = pp.bands.front();
    if ((b.headX1 - b.headX0) * s <= kColumnMaxPart * w)
      dx = std::min(0.0f, toWorld({static_cast<float>(rect().right()), 0.0f}).x - b.headX1);
  }
  if (dx == columnDx_ && !force) return;
  const bool moved = dx != columnDx_ || dx != 0.0f;
  columnDx_ = dx;
  if (liftBuilt_ || !moved) return;  // a drag: its next move places them
  shiftScene_.clear();
  shiftLayers_.clear();
  shiftOffsets_.clear();
  liftModel_.assign(dx != 0.0f ? pp.nodes.size() : 0, 0);
  shiftColumnNodes();
  setNodeShift(shiftScene_, shiftLayers_, shiftOffsets_);
  markDirty();
}

}  // namespace

LaneRect ProjectCanvas::foldButtonRect(const Band& b) noexcept {
  if (const LaneRect t = bandTitleRect(b); b.folded) return {t.x0 + 5.0f, t.y0 + 4.0f, t.x0 + 17.0f, t.y0 + 16.0f};  // CI.1
  return {b.x0 + 5.0f, b.y + 4.0f, b.x0 + 17.0f, b.y + 16.0f};
}

LaneRect ProjectCanvas::subLaneButtonRect(const Band& b) noexcept {
  if (const LaneRect t = bandTitleRect(b); b.folded) return {t.x0 + 19.0f, t.y0 + 4.0f, t.x0 + 31.0f, t.y0 + 16.0f};  // CI.1
  return {b.x0 + 19.0f, b.y + 4.0f, b.x0 + 31.0f, b.y + 16.0f};
}

std::unique_ptr<Ground> stripsGround(ProjectCanvas& canvas) { return std::make_unique<StripsGround>(canvas); }

}  // namespace pq::views::project_patch
