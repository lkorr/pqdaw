// SD.1: marks on a bug report's screenshots (pq/views/bug_report/shot_marks.h).
#include "pq/views/bug_report/shot_marks.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace pq::views::bugreport {

using ui::Vec2;

namespace {

float segmentDistance2(Vec2 p, Vec2 a, Vec2 b) {
  const float dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
  const float t = len2 > 0.0f ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.0f, 1.0f) : 0.0f;
  const float ex = p.x - (a.x + t * dx), ey = p.y - (a.y + t * dy);
  return ex * ex + ey * ey;
}

// f(a, b) for every piece of the mark's line; a dot is a piece with a == b.
template <class F>
void eachPiece(const Mark& m, F&& f) {
  for (const auto& path : markPaths(m)) {
    if (path.size() == 1) f(path[0], path[0]);
    for (size_t i = 1; i < path.size(); ++i) f(path[i - 1], path[i]);
  }
}

const char* colorName(ui::Rgba c) {
  for (const MarkColor& k : kMarkColors)
    if (k.color == c) return k.name;
  return "coloured";
}

}  // namespace

std::vector<std::vector<Vec2>> markPaths(const Mark& m) {
  if (m.pts.empty() || m.tool == MarkTool::Eraser) return {};
  if (m.tool == MarkTool::Pen || m.pts.size() < 2) return {m.pts};
  const Vec2 a = m.pts.front(), b = m.pts.back();
  switch (m.tool) {
    case MarkTool::Arrow: {
      const float dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
      if (len <= 0.0f) return {{a, b}};
      const float head = std::min(10.0f + 3.0f * m.width, 0.6f * len);
      const float ux = dx / len * head, uy = dy / len * head;
      constexpr float kCos = 0.8660254f, kSin = 0.5f;  // 30° either side
      const Vec2 l{b.x - (ux * kCos - uy * kSin), b.y - (uy * kCos + ux * kSin)};
      const Vec2 r{b.x - (ux * kCos + uy * kSin), b.y - (uy * kCos - ux * kSin)};
      return {{a, b}, {l, b, r}};
    }
    case MarkTool::Box: return {{a, {b.x, a.y}, b, {a.x, b.y}, a}};
    case MarkTool::Circle: {
      const Vec2 c{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
      const float rx = std::fabs(b.x - a.x) * 0.5f, ry = std::fabs(b.y - a.y) * 0.5f;
      const int n = std::clamp(static_cast<int>(4.0f * std::sqrt(std::max(rx, ry))), 24, 160);
      std::vector<Vec2> ring;
      ring.reserve(static_cast<size_t>(n) + 1);
      for (int i = 0; i < n; ++i) {
        const float t = 2.0f * std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(n);
        ring.push_back({c.x + rx * std::cos(t), c.y + ry * std::sin(t)});
      }
      ring.push_back(ring.front());
      return {std::move(ring)};
    }
    default: return {{a, b}};
  }
}

MarkBounds markBounds(const Mark& m) {
  MarkBounds o{1e9f, 1e9f, -1e9f, -1e9f};
  bool any = false;
  const float h = m.width * 0.5f;
  const auto add = [&](Vec2 p) {
    any = true;
    o = {std::min(o.x0, p.x - h), std::min(o.y0, p.y - h), std::max(o.x1, p.x + h), std::max(o.y1, p.y + h)};
  };
  eachPiece(m, [&](Vec2 a, Vec2 b) {
    add(a);
    add(b);
  });
  return any ? o : MarkBounds{};
}

bool markTouched(const Mark& m, Vec2 p, float r) {
  const float reach = m.width * 0.5f + r;
  bool hit = false;
  eachPiece(m, [&](Vec2 a, Vec2 b) { hit = hit || segmentDistance2(p, a, b) <= reach * reach; });
  return hit;
}

Vec2 constrained(MarkTool tool, Vec2 from, Vec2 to) {
  const float dx = to.x - from.x, dy = to.y - from.y;
  if (tool == MarkTool::Box || tool == MarkTool::Circle) {
    const float s = std::max(std::fabs(dx), std::fabs(dy));
    return {from.x + std::copysign(s, dx), from.y + std::copysign(s, dy)};
  }
  if (tool != MarkTool::Line && tool != MarkTool::Arrow) return to;
  constexpr float kStep = std::numbers::pi_v<float> / 4.0f;
  const float angle = std::round(std::atan2(dy, dx) / kStep) * kStep, len = std::hypot(dx, dy);
  return {from.x + len * std::cos(angle), from.y + len * std::sin(angle)};
}

void burnMarks(ui::Image& img, std::span<const Mark> marks) {
  const auto w = static_cast<int32_t>(img.width), h = static_cast<int32_t>(img.height);
  std::vector<float> cover;  // per mark, so a line that crosses itself is one even line
  for (const Mark& m : marks) {
    const MarkBounds b = markBounds(m);
    const auto lo = [](float v, int32_t n) { return static_cast<int32_t>(std::clamp(std::floor(v) - 1.0f, 0.0f, static_cast<float>(n))); };
    const auto hi = [](float v, int32_t n) { return static_cast<int32_t>(std::clamp(std::ceil(v) + 1.0f, 0.0f, static_cast<float>(n))); };
    const int32_t x0 = lo(b.x0, w), y0 = lo(b.y0, h), x1 = hi(b.x1, w), y1 = hi(b.y1, h);
    if (x0 >= x1 || y0 >= y1) continue;
    const int32_t cw = x1 - x0;
    cover.assign(static_cast<size_t>(cw) * static_cast<size_t>(y1 - y0), 0.0f);
    const float half = m.width * 0.5f, reach = half + 1.0f;
    eachPiece(m, [&](Vec2 p, Vec2 q) {
      const int32_t sx0 = std::max(x0, lo(std::min(p.x, q.x) - reach, w)), sx1 = std::min(x1, hi(std::max(p.x, q.x) + reach, w));
      const int32_t sy0 = std::max(y0, lo(std::min(p.y, q.y) - reach, h)), sy1 = std::min(y1, hi(std::max(p.y, q.y) + reach, h));
      for (int32_t y = sy0; y < sy1; ++y) {
        float* row = cover.data() + static_cast<size_t>(y - y0) * static_cast<size_t>(cw);
        for (int32_t x = sx0; x < sx1; ++x) {
          const float d2 = segmentDistance2({static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f}, p, q);
          if (d2 >= reach * reach) continue;
          row[x - x0] = std::max(row[x - x0], std::clamp(half + 0.5f - std::sqrt(d2), 0.0f, 1.0f));
        }
      }
    });
    const float col[3] = {static_cast<float>(ui::redOf(m.color)), static_cast<float>(ui::greenOf(m.color)), static_cast<float>(ui::blueOf(m.color))};
    for (int32_t y = y0; y < y1; ++y) {
      const float* row = cover.data() + static_cast<size_t>(y - y0) * static_cast<size_t>(cw);
      uint8_t* p = img.pixel(static_cast<uint32_t>(x0), static_cast<uint32_t>(y));
      for (int32_t x = 0; x < cw; ++x, p += 4)
        if (const float a = row[x]; a > 0.0f)
          for (int c = 0; c < 3; ++c) p[c] = static_cast<uint8_t>(std::lround(static_cast<float>(p[c]) + (col[c] - static_cast<float>(p[c])) * a));
    }
  }
}

std::string describeMarks(std::span<const Mark> marks) {
  std::string out;
  char b[128];
  for (const Mark& m : marks) {
    if (m.pts.empty() || m.tool == MarkTool::Eraser) continue;
    if (!out.empty()) out += ", ";
    const char* color = colorName(m.color);
    const auto at = [](float v) { return static_cast<int>(std::lround(v)); };
    if (m.tool == MarkTool::Arrow || m.tool == MarkTool::Line) {
      std::snprintf(b, sizeof b, "%s %s from %d,%d to %d,%d", color, m.tool == MarkTool::Arrow ? "arrow" : "line", at(m.pts.front().x),
                    at(m.pts.front().y), at(m.pts.back().x), at(m.pts.back().y));
    } else {
      const MarkBounds r = markBounds(m);
      std::snprintf(b, sizeof b, "%s %s at [%d,%d %dx%d]", color, m.tool == MarkTool::Box ? "box" : m.tool == MarkTool::Circle ? "circle" : "pen line",
                    at(r.x0), at(r.y0), at(r.x1 - r.x0), at(r.y1 - r.y0));
    }
    out += b;
  }
  return out;
}

}  // namespace pq::views::bugreport
