// IS.8: the label of an opened group that is an island (Node::labelK; the names: arrange_islands.cpp): its name on the line and,
// while the pointer is in the group, its buttons right of it: its panel window, Bypass, a chain's M and S (chain_buttons.cpp), the
// one that closes it. A double click on a name types a new one over it, on a track's island's too.
// What is asked of a point goes through the opened groups or the tracks once; nothing here runs by itself.

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>
#include <utility>

#include "ground.h"
#include "internal.h"
#include "pq/document/edit_tracks.h"
#include "pq/ui/lines.h"
#include "pq/ui/theme.h"

namespace pq::views::project_patch {

using graph::Point2;

namespace {
bool holds(const LaneRect& r, Point2 w) noexcept { return w.x >= r.x0 && w.x <= r.x1 && w.y >= r.y0 && w.y <= r.y1; }
constexpr float kButtonMin = 14.0f, kButtonMost = 0.18f;  // logical px; of the canvas's height (its name is gone: ground_islands.cpp)
constexpr float kGroupMin = 170.0f;                       // logical px a group is wide, to have them that large
constexpr float kNameHit = 6.0f;                         // logical px a name is high, to be hit
}  // namespace

float nameEms(std::string_view name) noexcept {
  float w = 0.0f;
  for (const char ch : name) {
    const auto c = static_cast<uint8_t>(ch);
    if ((c & 0xC0) == 0x80) continue;  // (the rest of a letter)
    if (std::string_view("iljI.,:;'|!").find(ch) != std::string_view::npos) w += 0.29f;
    else if (std::string_view("tfr ()-/").find(ch) != std::string_view::npos) w += 0.37f;
    else if (std::string_view("mwMW@%").find(ch) != std::string_view::npos) w += 0.90f;
    else w += c >= 'A' && c <= 'Z' ? 0.71f : 0.60f;
  }
  return w;
}

float ProjectPatchView::labelScale(const Node& n) const noexcept {
  const float ds = canvas_->deviceScale(), us = canvas_->tree() != nullptr ? canvas_->tree()->scale() : 1.0f;
  return n.w * ds >= kGroupMin * us ? std::max(n.labelK, kButtonMin * us / (16.0f * ds)) : n.labelK;
}

LaneRect ProjectPatchView::labelButton(const Node& n, int i) const noexcept {
  const float k = labelScale(n), x = n.labelX + 20.0f * k * static_cast<float>(i);
  return {x, n.labelY - 8.0f * k, x + 16.0f * k, n.labelY + 8.0f * k};
}

LaneRect ProjectPatchView::closeButtonRect(const Node& n) const noexcept {
  LaneRect last = labelButton(n, 0);
  if (LaneRect b; bypassButton(n, b)) last = b;
  if (LaneRect b; chainButton(n, true, b)) last = b;
  const float k = labelScale(n), x = last.x1 + 4.0f * k;
  return {x, n.labelY - 8.0f * k, x + 16.0f * k, n.labelY + 8.0f * k};
}

bool ProjectPatchView::renameTrack(doc::TrackId track) {
  return canvas_->beginRename(track, [this, track](const std::string& name) { (void)apply(doc::ops::renameTrack(*ctx_.doc(), track, name), "Rename Track"); });
}

bool ProjectCanvas::labelButtons(uint32_t node) const {
  const Node& n = view_.patch().nodes[node];
  if (n.labelK <= 0.0f || n.folded || bypassHover_ != node) return false;
  const float px = 16.0f * view_.labelScale(n) * deviceScale(), us = tree() != nullptr ? tree()->scale() : 1.0f;
  return px >= 0.99f * kButtonMin * us && px <= kButtonMost * static_cast<float>(rect().h);
}

uint32_t ProjectCanvas::labelAt(Point2 w) const {
  const ProjectPatch& pp = view_.patch();
  const float least = kNameHit * (tree() != nullptr ? tree()->scale() : 1.0f) / std::max(deviceScale(), 1e-6f);
  for (size_t r = pp.regions.size(); r-- > pp.bands.size();) {  // (one in another after it)
    const Node& n = pp.nodes[pp.regions[r].node];
    if (n.labelK <= 0.0f || n.folded || w.x < n.labelX0) continue;
    const float off = std::fabs(w.y - n.labelY);
    if (w.x <= n.labelX) {
      if (off <= kLabelHalf * n.labelK && 16.0f * n.labelK >= least * kLabelButton) return pp.regions[r].node;
    } else if (labelButtons(pp.regions[r].node) && off <= 8.0f * view_.labelScale(n) && w.x <= view_.closeButtonRect(n).x1) {
      return pp.regions[r].node;
    }
  }
  return kNone;
}

uint32_t ProjectCanvas::trackNameAt(Point2 w) const {
  const ProjectPatch& pp = view_.patch();
  const float least = kNameHit * (tree() != nullptr ? tree()->scale() : 1.0f) / std::max(deviceScale(), 1e-6f);
  for (uint32_t b = static_cast<uint32_t>(std::min(pp.islands.size(), pp.bands.size())); b-- > 0;)
    if (pp.islands[b].nameSize >= least && holds(ground_->labelRect(b), w)) return b;
  return kNone;
}

bool ProjectCanvas::closeAt(uint32_t node, Point2 w) const {
  return node != kNone && labelButtons(node) && holds(view_.closeButtonRect(view_.patch().nodes[node]), w);
}

bool ProjectCanvas::labelPointer(const ui::PointerEvent& e) {
  if (view_.patch().islands.empty() || e.type != ui::PointerType::Down || e.button != ui::PointerButton::Left || (e.mods & ui::mod::kAlt) != 0) return false;
  const Point2 w = toWorld(e.pos);
  const uint32_t node = labelAt(w);
  if (node != kNone && w.x > view_.patch().nodes[node].labelX) {  // its buttons (over the pins there)
    const Node& n = view_.patch().nodes[node];
    LaneRect by;
    const bool shuts = closeAt(node, w), panel = holds(view_.labelButton(n, 0), w);
    if (!shuts && !panel && !(view_.bypassButton(n, by) && holds(by, w))) return false;  // (a chain's: chainPointer)
    if (tree()) tree()->setFocus(this);
    swallowUp_ = true;
    if (shuts) view_.setGroupOpen(n.device, false);
    else if (panel) (void)view_.togglePanelWindow(n.device);
    else (void)view_.bypassPress(node);
    markDirty();
    return true;
  }
  if (e.clickCount < 2 || pinAt(e.pos).valid()) return false;
  if (node != kNone) {
    swallowUp_ = true;
    return view_.renameBlock(view_.patch().nodes[node].device);
  }
  const uint32_t band = trackNameAt(w);
  if (band == kNone || nodeAt(e.pos) != kNone) return false;
  swallowUp_ = true;
  return view_.renameTrack(view_.patch().bands[band].track);
}

// A plate over the line with the panel window's button, as a title strip has it, and the one that closes the group. Bypass and a chain's
// M and S are drawn on it with every other block's (paintNodeOverlay).
void ProjectCanvas::paintLabel(ui::PaintContext& ctx) const {
  if (bypassHover_ >= view_.patch().nodes.size() || !labelButtons(bypassHover_)) return;
  const Node& n = view_.patch().nodes[bypassHover_];
  const ui::Theme& th = *ctx.res.theme;
  const float us = ctx.scale.factor, k = view_.labelScale(n);
  const LaneRect p = view_.labelButton(n, 0), x = view_.closeButtonRect(n);
  const ui::Rect plate = deviceRect(p.x0 - 3.0f * k, p.y0 - 1.0f * k, x.x1 - p.x0 + 6.0f * k, p.y1 - p.y0 + 2.0f * k);
  ctx.dl.addRoundedRectFilled(plate, 0.5f * (plate.y1 - plate.y0), ui::mulAlpha(th.circuit.background, 0.9f));
  const ui::Rect b = snapRect(deviceRect(p.x0, p.y0, p.x1 - p.x0, p.y1 - p.y0)), c = snapRect(deviceRect(x.x0, x.y0, x.x1 - x.x0, x.y1 - x.y0));
  const bool on = view_.panelWindowOpen(n.device);
  const float line = std::max(1.0f, std::round(us)), in = std::round((b.y1 - b.y0) * 0.22f), far = std::round((c.y1 - c.y0) * 0.3f);
  const ui::Rgba ink = ui::mulAlpha(th.text.primary, 0.85f), lit = on ? th.circuit.selected : ink;
  const ui::Rect g{b.x0 + in, b.y0 + in, b.x1 - in, b.y1 - in};
  ctx.dl.addRectStroke(g, lit, line);
  ctx.dl.addRectFilled({g.x0, g.y0, g.x1, g.y0 + std::max(line, std::round((g.y1 - g.y0) * 0.28f))}, lit);
  const std::array<ui::Vec2, 2> down{ui::Vec2{c.x0 + far, c.y0 + far}, ui::Vec2{c.x1 - far, c.y1 - far}}, up{ui::Vec2{c.x0 + far, c.y1 - far}, ui::Vec2{c.x1 - far, c.y0 + far}};
  ui::smoothPolyline(ctx.dl, down, ink, 1.5f * line);
  ui::smoothPolyline(ctx.dl, up, ink, 1.5f * line);
}

ui::InfoText ProjectCanvas::labelInfo(uint64_t* key) const {
  if (drag_ != Drag::None || view_.patch().islands.empty()) return {};
  const Point2 w = toWorld(pointer_);
  const uint32_t node = labelAt(w);
  if (node == kNone || !labelButtons(node)) return {};
  const bool shuts = closeAt(node, w);
  if (!shuts && !holds(view_.labelButton(view_.patch().nodes[node], 0), w)) return {};
  if (key != nullptr) *key = (uint64_t{5} << 61) | (uint64_t{node} << 8) | (shuts ? 1u : 0u);
  if (shuts) return {"Close Group", "Click: draws the group as one block again, with its panel. What is in it stays as it is."};
  return {"Panel Window", "Click: opens the group's panel in a window of its own, or closes it."};
}

bool ProjectCanvas::renamingAt(uint32_t node, uint32_t band) const noexcept {
  if (!rename_.editing()) return false;
  const ProjectPatch& pp = view_.patch();
  return renameTrack_.valid() ? band < pp.bands.size() && pp.bands[band].track == renameTrack_ : node < pp.nodes.size() && pp.nodes[node].device == renameDevice_;
}

bool ProjectCanvas::beginRename(doc::TrackId track, std::function<void(const std::string&)> commit) {
  const ProjectPatch& pp = view_.patch();
  const uint32_t b = pp.bandOf(track);
  if (b == kNone || b >= pp.islands.size() || rename_.shown()) return false;
  renameTrack_ = track, renameDevice_ = {};
  rename_.begin(*this, pp.bands[b].name, std::move(commit));
  return true;
}

ui::IRect ProjectCanvas::renameRect(const LaneRect& name) const {
  const ui::Rect r = deviceRect(name.x0, name.y0, name.x1 - name.x0, name.y1 - name.y0);
  const float us = tree() != nullptr ? tree()->scale() : 1.0f, h = 24.0f * us, w = std::clamp(r.x1 - r.x0 + 16.0f * us, 110.0f * us, 260.0f * us);
  const ui::IRect c = rect();
  const int32_t iw = std::min(c.w, static_cast<int32_t>(std::lround(w))), ih = static_cast<int32_t>(std::lround(h));
  const auto within = [](float v, int32_t lo, int32_t hi) { return static_cast<int32_t>(std::lround(std::clamp(v, static_cast<float>(lo), static_cast<float>(std::max(lo, hi))))); };
  return {within(r.x0 - 4.0f * us, c.x, c.right() - iw), within(0.5f * (r.y0 + r.y1 - h), c.y, c.bottom() - ih), iw, ih};
}

}  // namespace pq::views::project_patch
