// GL.2: the MOS circle's shared drawing helpers (circle_paint.h).

#include "circle_paint.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include "../common/paint.h"
#include "pq/ui/lines.h"

namespace pq::views::circle_paint {

using namespace pq::ui;

namespace {
constexpr double kPi = std::numbers::pi;
}

Rgba lerpHex(Rgba a, Rgba b, double t) noexcept {
  auto ch = [&](int shift) {
    const double x = static_cast<double>((a >> shift) & 0xFFu), y = static_cast<double>((b >> shift) & 0xFFu);
    return static_cast<uint32_t>(std::clamp(std::lround(x + (y - x) * t), 0L, 255L));
  };
  return rgba(ch(0), ch(8), ch(16), 255u);
}

Rgba complement(Rgba c) noexcept {
  return rgba(255u - (c & 0xFFu), 255u - ((c >> 8) & 0xFFu), 255u - ((c >> 16) & 0xFFu), 255u);
}

std::pair<Rgba, Rgba> stepColours(Rgba collapsed, Rgba equalized, double ratio) noexcept {
  const double softness = std::clamp(1.0 - (ratio - 1.0) / 2.0, 0.0, 1.0);
  const Rgba L = lerpHex(collapsed, equalized, softness);
  return {L, lerpHex(L, complement(L), 1.0 - softness)};
}

void segment(DrawList& dl, Vec2 a, Vec2 b, Rgba col, float thick) {
  const Vec2 pts[2] = {a, b};
  smoothPolyline(dl, pts, 2, col, thick);
}

void dashedLine(DrawList& dl, Vec2 p0, Vec2 p1, float on, float off, Rgba col, float thick) {
  const float dx = p1.x - p0.x, dy = p1.y - p0.y;
  const float len = std::sqrt(dx * dx + dy * dy);
  if (!(len > 0.0f) || on <= 0.0f) return;
  const float ux = dx / len, uy = dy / len;
  for (float t = 0.0f; t < len; t += on + off) {
    const float e = std::min(len, t + on);
    const Vec2 pts[2] = {{p0.x + ux * t, p0.y + uy * t}, {p0.x + ux * e, p0.y + uy * e}};
    smoothPolyline(dl, pts, 2, col, thick);
  }
}

Rect Text::centred(FontId f, std::string_view str, float x, float y, Rgba col) const {
  if (ts == nullptr || f == kNoFont || str.empty()) return {};
  const TextRun run = ts->shape(f, str);
  const float cap = 0.727f * static_cast<float>(ts->metrics(f).pixelSize);
  const float x0 = std::round(x - static_cast<float>(run.advance) / 2.0f), base = std::round(y + cap / 2.0f);
  TextSystem::drawRun(dl, run, {x0, base}, col);
  return {x0, base - cap, x0 + static_cast<float>(run.advance), base};
}

float Text::left(FontId f, std::string_view str, float x, float y, Rgba col) const {
  if (ts == nullptr || f == kNoFont || str.empty()) return 0.0f;
  const TextRun run = ts->shape(f, str);
  const float cap = 0.727f * static_cast<float>(ts->metrics(f).pixelSize);
  TextSystem::drawRun(dl, run, {std::round(x), std::round(y + cap / 2.0f)}, col);
  return static_cast<float>(run.advance);
}

void Text::centredFit(FontId f, std::string_view str, float x, float y, int32_t maxW, Rgba col) const {
  if (ts == nullptr || f == kNoFont || str.empty()) return;
  const TextRun run = ts->shapeTruncated(f, str, std::max(0, maxW));
  const float cap = 0.727f * static_cast<float>(ts->metrics(f).pixelSize);
  TextSystem::drawRun(dl, run, {std::round(x - static_cast<float>(run.advance) / 2.0f), std::round(y + cap / 2.0f)}, col);
}

void modeButton(DrawList& dl, const IRect& b, bool right, const Theme::MosCircle& T, UiScale s) {
  paint::box(dl, b, s.exact(3.0f), T.button, T.buttonBorder);
  const float cx = static_cast<float>(b.x) + static_cast<float>(b.w) / 2.0f, cy = static_cast<float>(b.y) + static_cast<float>(b.h) / 2.0f;
  const float h = s.exact(3.5f);
  if (right) dl.addTriangleFilled({cx - h * 0.8f, cy - h}, {cx - h * 0.8f, cy + h}, {cx + h, cy}, T.buttonText);
  else dl.addTriangleFilled({cx + h * 0.8f, cy - h}, {cx + h * 0.8f, cy + h}, {cx - h, cy}, T.buttonText);
}

void stepSlice(DrawList& dl, Vec2 C, float rad, double a1, double a2, Rgba col, UiScale s, std::vector<Vec2>& pts) {
  const double sweep = a2 - a1;
  if (!(sweep > 1e-6)) return;
  auto at = [&](double a, float r) { return Vec2{C.x + static_cast<float>(std::cos(a)) * r, C.y + static_cast<float>(std::sin(a)) * r}; };
  const uint32_t segsFull = DrawList::circleSegments(rad);
  // Convex pieces of ≤ 90°: the centre plus the arc points.
  const int pieces = static_cast<int>(std::ceil(sweep / (kPi / 2.0)));
  for (int p = 0; p < pieces; ++p) {
    const double b1 = a1 + sweep * p / pieces, b2 = a1 + sweep * (p + 1) / pieces;
    const auto segs = std::max<uint32_t>(1, static_cast<uint32_t>(std::ceil((b2 - b1) / (2.0 * kPi) * segsFull)));
    pts.clear();
    pts.push_back(C);
    for (uint32_t k = 0; k <= segs; ++k) pts.push_back(at(b1 + (b2 - b1) * k / segs, rad));
    dl.addConvexPolyFilled(pts, setAlpha(col, 0.25f));
  }
  const float px1 = s.exact(1.0f);
  segment(dl, C, at(a1, rad), setAlpha(col, 0.6f), px1);
  segment(dl, C, at(a2, rad), setAlpha(col, 0.6f), px1);
  dl.addArcStroke(C, rad, static_cast<float>(a1), static_cast<float>(a2), setAlpha(col, 0.9f), s.exact(5.0f));
}

void dot(DrawList& dl, Vec2 p, float r, Rgba fill, const Theme::MosCircle& T, UiScale s) {
  dl.addCircleFilled(p, r, fill);
  dl.addCircleStroke(p, r, T.dotEdge, s.exact(1.5f));
}

void spoke(DrawList& dl, Vec2 C, Vec2 p, Rgba col, UiScale s) { segment(dl, C, p, col, s.exact(1.0f)); }

void glowSpoke(DrawList& dl, Vec2 C, Vec2 p, Rgba gc, float glow, UiScale s) {
  dl.setBlend(BlendMode::Additive);
  const float len = std::sqrt((p.x - C.x) * (p.x - C.x) + (p.y - C.y) * (p.y - C.y));
  const float br = s.exact(13.0f * glow + 2.0f);
  const int blobs = std::max(2, static_cast<int>(len / std::max(1.0f, br * 0.6f)));
  const Rgba bc = setAlpha(gc, 0.16f * glow);
  for (int k = 1; k <= blobs; ++k) {
    const float t = static_cast<float>(k) / static_cast<float>(blobs);
    dl.addBlob({C.x + (p.x - C.x) * t, C.y + (p.y - C.y) * t}, br, bc);
  }
  dl.addBlob(p, s.exact(24.0f * glow + 4.0f), setAlpha(gc, 0.7f * glow));
  dl.setBlend(BlendMode::Alpha);
  segment(dl, C, p, setAlpha(gc, glow), s.exact(1.0f + 2.5f * glow));
}

}  // namespace pq::views::circle_paint
