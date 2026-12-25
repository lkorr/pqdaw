// IS.8d: what is wrong with a block, or plays in its place, seen from afar too: the "!" at a port where audio stops, at an input
// that takes no notes, at one a refused cable ends on (BR.K, BR20.A, FD.9) and over a plugin that is not there or plays wrong; the snowflake on a
// block a render plays for. Which blocks have one is read once per model (readWarnings), so a paint and a move go through those few
// alone, at every zoom. As large as ever close up; further out they get smaller with the picture, no smaller than can be seen.

#include <algorithm>
#include <cmath>

#include "../common/paint.h"
#include "internal.h"
#include "pq/ui/theme.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

using ui::Rect;

void ProjectCanvas::readWarnings() {
  const ProjectPatch& pp = view_.patch();
  warnPorts_.clear();
  warnPlugins_.clear();
  frozenBlocks_.clear();
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if (!shownNode(n)) continue;
    const auto marked = [](const Port& p) { return p.deadEnd || p.notesRefused || p.refused; };
    if (std::any_of(n.inputs.begin(), n.inputs.end(), marked) || std::any_of(n.outputs.begin(), n.outputs.end(), marked)) warnPorts_.push_back(i);
    if (n.kind != NodeKind::Device) continue;
    if (n.frozen && !(n.group && n.groupOpen)) frozenBlocks_.push_back(i);  // (an opened group's: its blocks say it)
    if (!n.pluginFace && !n.editor) continue;
    const auto kind = view_.context().pluginProblem(n.device).kind;
    if (kind >= ViewContext::PluginTrouble::Kind::Warning)
      warnPlugins_.emplace_back(i, kind == ViewContext::PluginTrouble::Kind::Missing ? WarnMark::Kind::Plugin : WarnMark::Kind::PluginWarning);
  }
}

void ProjectCanvas::warnMarks(std::vector<WarnMark>& out, float us) const {
  out.clear();
  if (!scene()) return;
  const ProjectPatch& pp = view_.patch();
  const bool errors = view_.context().anyWireErrors();
  const auto z = static_cast<float>(view().zoom);
  const float ka = std::clamp(z / static_cast<float>(kNearZoom), 0.6f, 1.0f), ke = std::clamp(z / static_cast<float>(kFarZoom), 0.5f, 1.0f);
  const auto px = [us](float v) { return static_cast<int32_t>(std::round(v * us)); };
  const int32_t bw = px(10.0f * ka), bh = px(12.0f * ka), gap = px(3.0f * ka);
  const int32_t ew = px(14.0f * ke), eh = px(16.0f * ke), egap = px(4.0f * ke);
  for (const uint32_t i : warnPorts_) {
    if (i >= pp.nodes.size()) continue;
    const Node& n = pp.nodes[i];
    // (An opened capsule's main ports are its terminals' sockets: their marks are drawn once, there.)
    if (!(n.group && n.groupOpen))
      for (uint32_t side = 0; side < 2; ++side) {
        const std::vector<Port>& ports = side == 0 ? n.inputs : n.outputs;
        for (uint32_t k = 0; k < ports.size(); ++k) {
          const bool notes = side == 0 && ports[k].notesRefused;  // BR20.A: a note-less In cable
          if (!ports[k].deadEnd && !notes) continue;
          const ui::Vec2 c = toDevice(portWorld(i, k, side == 0));
          const int32_t x0 = side == 0 ? static_cast<int32_t>(c.x) - bw - gap : static_cast<int32_t>(c.x) + gap;
          out.push_back({ui::IRect{x0, static_cast<int32_t>(c.y) - bh - gap, bw, bh}, i, k, side == 0,
                         ports[k].deadEnd ? WarnMark::Kind::DeadEnd : WarnMark::Kind::NotesRefused, ka < 1.0f});
        }
      }
    if (errors)
      for (uint32_t k = 0; k < n.inputs.size(); ++k) {
        if (!n.inputs[k].refused) continue;
        const ui::Vec2 c = toDevice(portWorld(i, k, true));
        out.push_back({ui::IRect{static_cast<int32_t>(c.x) - ew - egap, static_cast<int32_t>(c.y) - eh - egap, ew, eh}, i, k, true,
                       WarnMark::Kind::Refused, ke < 1.0f});
      }
  }
  for (const auto& [i, kind] : warnPlugins_) {  // over the block's left end
    if (i >= pp.nodes.size()) continue;
    const ui::Vec2 c = toDevice({pp.nodes[i].x, pp.nodes[i].y});
    out.push_back({ui::IRect{static_cast<int32_t>(c.x), static_cast<int32_t>(c.y) - eh - px(2.0f * ke), ew, eh}, i, 0, true, kind, ke < 1.0f});
  }
}

void ProjectCanvas::paintWarnings(ui::PaintContext& ctx, const ui::IRect& clip) const {
  if (ctx.res.uiFonts == nullptr || ctx.res.text == nullptr) return;
  const ui::Theme& th = *ctx.res.theme;
  const ProjectPatch& pp = view_.patch();
  const float us = ctx.scale.factor;
  const uint8_t layer = paintLayer();
  if (lod() != Lod::Near)  // (near: the word on the veil)
    for (const uint32_t i : frozenBlocks_) {
      if (i >= pp.nodes.size() || liftLayerOf(i) != layer) continue;
      const Node& n = pp.nodes[i];
      const Rect r = deviceRect(n.x, n.y, n.w, n.h);
      const float size = std::min(6.0f * us, 0.2f * std::min(r.x1 - r.x0, r.y1 - r.y0));  // (no warning: none where the block is small)
      if (size < 2.5f * us || !overlaps(r, clip)) continue;
      const ui::Vec2 c{0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)};
      ctx.dl.addCircleFilled(c, 1.4f * size, ui::mulAlpha(th.circuit.background, 0.7f));
      paint::snowflake(ctx.dl, c, size, std::max(1.0f, 0.22f * size), th.track.frozen);
    }
  warnMarks(warnScratch_, us);
  for (const WarnMark& m : warnScratch_) {
    const bool error = m.kind == WarnMark::Kind::Refused || m.kind == WarnMark::Kind::Plugin;
    if ((m.kind == WarnMark::Kind::Refused && layer != 0) || liftLayerOf(m.node) != layer || !overlaps(m.box.toRect(), clip)) continue;
    const ui::Rgba col = error ? th.code.error : th.code.warning, ink = error || m.small ? th.circuit.background : col;
    paint::box(ctx.dl, m.box, (error ? 3.0f : 2.0f) * us, error || m.small ? col : th.circuit.costBg, col);
    if (!m.small) {
      paint::text(ctx, ctx.res.uiFonts->small, m.box, "!", ink, ui::TextAlign::Center);
      continue;
    }
    // A font has no "!" this small: a bar and a dot.
    const int32_t w = std::max(1, static_cast<int32_t>(std::lround(0.2f * static_cast<float>(m.box.w)))), edge = std::max(1, m.box.h / 6);
    const int32_t x = m.box.x + (m.box.w - w) / 2, y0 = m.box.y + edge, y1 = m.box.bottom() - edge;
    ctx.dl.addRectFilled(ui::IRect{x, y0, w, std::max(1, y1 - w - std::max(1, w / 2) - y0)}.toRect(), ink);
    ctx.dl.addRectFilled(ui::IRect{x, y1 - w, w, w}.toRect(), ink);
  }
}

}  // namespace pq::views::project_patch
