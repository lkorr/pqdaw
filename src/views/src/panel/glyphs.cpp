// PU.1: the live glyphs (elements_internal.h "the live glyphs"): one table of small line drawings, each parameterised by
// a value in [0, 1], shared by knobs (style "icon"), toggles (style "icon") and tabs (look "icons" / "both").
// Cost: one polyline (≤ kMaxPts points) or a few lines / arcs per glyph, only when the element repaints; no allocation.
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "elements_internal.h"
#include "pq/ui/color.h"

namespace pq::views::panel {

namespace {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

constexpr float kTau = 2.0f * std::numbers::pi_v<float>;
constexpr size_t kMaxPts = 64;

// The glyph's frame: u 0 … 1 left → right, y −1 … 1 bottom → top, over `box`.
struct Frame {
  float x0, w, cy, a;
  Vec2 at(float u, float y) const noexcept { return {x0 + u * w, cy - y * a}; }
};

// A fixed-size point list (no allocation on the paint path).
struct Pts {
  std::array<Vec2, kMaxPts> p{};
  size_t n = 0;
  void add(Vec2 v) noexcept {
    if (n < kMaxPts) p[n++] = v;
  }
  void draw(ui::FacePainter& pt, float thick, Rgba ink) const { pt.polyline(std::span<const Vec2>(p.data(), n), thick, ink); }
};

// Samples y(u) over [0, 1] at `n` + 1 points.
template <class F>
void sampled(Pts& out, const Frame& f, int n, F&& y) {
  for (int i = 0; i <= n; ++i) {
    const float u = static_cast<float>(i) / static_cast<float>(n);
    out.add(f.at(u, y(u)));
  }
}

float gauss(float x, float s) noexcept { return std::exp(-(x * x) / (s * s)); }

void arrow(ui::FacePainter& p, Vec2 from, Vec2 to, float head, float thick, Rgba ink) {
  p.line(from, to, thick, ink);
  const float dx = to.x - from.x, dy = to.y - from.y, l = std::max(1e-4f, std::sqrt(dx * dx + dy * dy));
  const float ux = dx / l, uy = dy / l;
  p.line(to, {to.x - head * (ux + uy * 0.7f), to.y - head * (uy - ux * 0.7f)}, thick, ink);
  p.line(to, {to.x - head * (ux - uy * 0.7f), to.y - head * (uy + ux * 0.7f)}, thick, ink);
}

}  // namespace

bool paintGlyph(ui::FacePainter& p, std::string_view name, const Rect& box, Rgba ink, float v, float thick) {
  if (name.empty() || name == "none") return false;
  v = std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f);
  const float w = box.width(), h = box.height();
  if (w <= 0.0f || h <= 0.0f) return false;
  const Frame f{box.x0, w, (box.y0 + box.y1) * 0.5f, h * 0.5f};
  const Vec2 c{(box.x0 + box.x1) * 0.5f, f.cy};
  Pts pts;
  static constexpr float kRandom[] = {0.3f, -0.8f, 0.9f, -0.3f, 0.6f};
  // ---- LF.1: the LFO's shapes (one cycle as they come out at Phase 0) and ♪ ----
  if (name == "sine") {
    sampled(pts, f, 24, [](float u) { return std::sin(kTau * u); });
  } else if (name == "triangle") {
    for (const Vec2 q : {Vec2{0, 0}, Vec2{0.25f, 1}, Vec2{0.75f, -1}, Vec2{1, 0}}) pts.add(f.at(q.x, q.y));
  } else if (name == "saw up") {
    for (const Vec2 q : {Vec2{0, 0}, Vec2{0.5f, 1}, Vec2{0.5f, -1}, Vec2{1, 0}}) pts.add(f.at(q.x, q.y));
  } else if (name == "saw down") {
    for (const Vec2 q : {Vec2{0, 0}, Vec2{0.5f, -1}, Vec2{0.5f, 1}, Vec2{1, 0}}) pts.add(f.at(q.x, q.y));
  } else if (name == "square") {
    for (const Vec2 q : {Vec2{0, 1}, Vec2{0.5f, 1}, Vec2{0.5f, -1}, Vec2{1, -1}}) pts.add(f.at(q.x, q.y));
  } else if (name == "random") {
    for (int i = 0; i < 5; ++i) {
      pts.add(f.at(i / 5.0f, kRandom[i]));
      pts.add(f.at((i + 1) / 5.0f, kRandom[i]));
    }
  } else if (name == "wander") {
    for (int i = 0; i <= 20; ++i) {  // a smoothstep glide between the random values
      const float u = i / 20.0f * 4.0f;
      const int k = std::min(static_cast<int>(u), 3);
      const float t = u - static_cast<float>(k), s = t * t * (3.0f - 2.0f * t);
      pts.add(f.at(i / 20.0f, kRandom[k] + (kRandom[k + 1] - kRandom[k]) * s));
    }
  } else if (name == "note") {
    const float r = h * 0.2f;
    const Vec2 head{c.x - r, f.cy + f.a - r};
    p.disc(head, r, ink);
    const Vec2 top{head.x + r - 0.4f, f.cy - f.a};
    p.line({top.x, head.y}, top, 1.0f, ink);
    p.line(top, {top.x + r * 1.6f, top.y + f.a * 0.6f}, 1.0f, ink);
    return true;
    // ---- tone ----
  } else if (name == "saturate") {  // tanh(k x) / tanh(k): a straight line bending into a soft clip as v rises
    const float k = 0.4f + 5.6f * v, norm = 1.0f / std::tanh(k);
    sampled(pts, f, 16, [&](float u) { return std::tanh(k * (2.0f * u - 1.0f)) * norm; });
  } else if (name == "clip") {  // a hard clip: the slope steeper, the ceiling reached sooner
    const float g = 1.0f + 4.0f * v, e = 0.5f / g;
    for (const Vec2 q : {Vec2{0, -1}, Vec2{0.5f - e, -1}, Vec2{0.5f + e, 1}, Vec2{1, 1}}) pts.add(f.at(q.x, q.y));
  } else if (name == "highpass" || name == "lowpass") {  // a pass band and a slope, the corner at v
    const float uc = 0.12f + 0.76f * v;
    const bool hp = name == "highpass";
    sampled(pts, f, 20, [&](float u) {
      const float d = std::max(0.0f, (hp ? uc - u : u - uc) / 0.3f);  // octaves past the corner, roughly
      return 0.55f - 1.55f * std::min(1.0f, d * d / (d + 0.35f));
    });
  } else if (name == "bandpass") {
    const float uc = 0.12f + 0.76f * v;
    sampled(pts, f, 24, [&](float u) { return -1.0f + 1.8f * gauss(u - uc, 0.14f); });
  } else if (name == "q") {  // a bell narrowing as v rises
    const float s = 0.34f - 0.26f * v;
    sampled(pts, f, 24, [&](float u) { return -1.0f + 1.8f * gauss(u - 0.5f, s); });
  } else if (name == "notch") {
    const float uc = 0.1f + 0.8f * v;
    sampled(pts, f, 28, [&](float u) { return 0.6f - 1.6f * gauss(u - uc, 0.07f); });
  } else if (name == "bell") {  // BR21.E: a boost over a flat line (the filter types with a gain, the all pass)
    const float uc = 0.12f + 0.76f * v;
    sampled(pts, f, 24, [&](float u) { return -0.45f + 1.35f * gauss(u - uc, 0.15f); });
  } else if (name == "low shelf" || name == "high shelf") {
    const float uc = 0.2f + 0.5f * v, dir = name == "low shelf" ? -1.0f : 1.0f;
    sampled(pts, f, 20, [&](float u) { return 0.65f * std::tanh(dir * 7.0f * (u - uc)); });
  } else if (name == "all pass") {  // a flat line and its phase turning over
    const float uc = 0.12f + 0.76f * v;
    p.line(f.at(0, 0), f.at(1, 0), thick * 0.8f, ui::mulAlpha(ink, 0.45f));
    sampled(pts, f, 24, [&](float u) { return -0.9f * std::tanh(8.0f * (u - uc)); });
  } else if (name == "notches") {  // 1 … 6 dips, evenly spread (a phaser's notches)
    const float n = 1.0f + std::round(5.0f * v);
    sampled(pts, f, 48, [&](float u) {
      const float x = u * n, fr = x - std::floor(x) - 0.5f;
      return 0.6f - 1.6f * gauss(fr / n * 6.0f, 0.5f);
    });
  } else if (name == "comb") {  // a swept comb (a flanger's): |cos|, its teeth denser to the right and as v rises
    const float k = 1.5f + 2.5f * v;
    sampled(pts, f, 48, [&](float u) { return -1.0f + 1.7f * std::fabs(std::cos(std::numbers::pi_v<float> * k * std::pow(u, 1.4f))); });
  } else if (name == "double") {  // a wave and its later copy
    Pts b;
    const float off = 0.08f + 0.3f * v;
    sampled(pts, f, 20, [](float u) { return 0.8f * std::sin(kTau * u); });
    sampled(b, f, 20, [&](float u) { return 0.8f * std::sin(kTau * (u - off)); });
    b.draw(p, thick, ui::mulAlpha(ink, 0.55f));
    // ---- time / space ----
  } else if (name == "delay") {  // a pulse and its echo, later and softer
    const float u0 = 0.12f, u1 = u0 + 0.14f + 0.68f * v;
    p.line(f.at(0, -1), f.at(1, -1), thick, ui::mulAlpha(ink, 0.5f));
    p.line(f.at(u0, -1), f.at(u0, 1), thick * 1.3f, ink);
    p.line(f.at(u1, -1), f.at(u1, 0.15f), thick * 1.3f, ui::mulAlpha(ink, 0.7f));
    return true;
  } else if (name == "feedback") {  // a loop with its arrow, the stroke thicker as v rises
    const float r = std::min(h * 0.5f, w * 0.3f) - 0.5f, t = thick * (0.7f + 1.6f * v);
    const float a0 = -0.15f * std::numbers::pi_v<float>, a1 = a0 + 1.65f * std::numbers::pi_v<float>;
    p.arc(c, r, a0, a1, t, ink, ui::LineCap::Round);
    const Vec2 tip{c.x + r * std::cos(a1), c.y + r * std::sin(a1)};
    const float tx = -std::sin(a1), ty = std::cos(a1), hl = std::max(1.5f, r * 0.7f);
    p.triangle({tip.x + tx * hl * 0.8f, tip.y + ty * hl * 0.8f}, {tip.x - ty * hl * 0.6f, tip.y + tx * hl * 0.6f},
               {tip.x + ty * hl * 0.6f, tip.y - tx * hl * 0.6f}, ink);
    return true;
  } else if (name == "invert") {  // Ø
    const float r = std::min(h, w) * 0.42f;
    p.ring(c, r, thick, ink);
    p.line({c.x - r * 1.15f, c.y + r * 1.15f}, {c.x + r * 1.15f, c.y - r * 1.15f}, thick, ink);
    return true;
  } else if (name == "width") {  // two arrows spreading from the centre
    const float half = w * 0.5f, gap = 1.0f, len = std::max(2.0f, (0.3f + 0.7f * v) * (half - gap)), hd = std::min(h * 0.4f, 3.0f);
    arrow(p, {c.x - gap, c.y}, {c.x - gap - len, c.y}, hd, thick, ink);
    arrow(p, {c.x + gap, c.y}, {c.x + gap + len, c.y}, hd, thick, ink);
    return true;
  } else if (name == "phase") {  // two waves, the second v of a cycle on
    Pts b;
    sampled(pts, f, 20, [](float u) { return 0.85f * std::sin(kTau * u); });
    sampled(b, f, 20, [&](float u) { return 0.85f * std::sin(kTau * (u - v)); });
    b.draw(p, thick, ui::mulAlpha(ink, 0.55f));
  } else if (name == "mix") {  // dry ⨯ wet crossfade lines, a marker at v
    p.line(f.at(0, 1), f.at(1, -1), thick, ui::mulAlpha(ink, 0.5f));
    p.line(f.at(0, -1), f.at(1, 1), thick, ui::mulAlpha(ink, 0.5f));
    p.line(f.at(v, -1.1f), f.at(v, 1.1f), thick * 1.4f, ink);
    return true;
  } else if (name == "depth") {  // a wave, taller as v rises
    const float amp = 0.12f + 0.88f * v;
    sampled(pts, f, 20, [&](float u) { return amp * std::sin(kTau * u); });
  } else if (name == "env") {  // an envelope's contour scaled by the bipolar amount (0.5: flat)
    const float amt = 2.0f * v - 1.0f;
    sampled(pts, f, 20, [&](float u) {
      const float e = u < 0.2f ? u / 0.2f : std::exp(-(u - 0.2f) * 4.0f);
      return amt * (2.0f * e - 1.0f) * 0.95f;
    });
    // ---- dynamics ----
  } else if (name == "attack") {  // a rise from silence, slower as v rises
    const float t = 0.08f + 0.72f * v;
    sampled(pts, f, 20, [&](float u) { return -1.0f + 2.0f * std::min(1.0f, 1.0f - std::exp(-4.0f * u / t)) / (1.0f - std::exp(-4.0f)); });
  } else if (name == "release") {  // a fall to silence, slower as v rises
    const float t = 0.08f + 0.72f * v;
    sampled(pts, f, 20, [&](float u) { return -1.0f + 2.0f * std::exp(-4.0f * u / t); });
  } else if (name == "compress") {  // a transfer curve: 1:1 below the knee, 1 : (1 + 9v) above it
    const float r = 1.0f + 9.0f * v;
    sampled(pts, f, 12, [&](float u) {
      const float x = 2.0f * u - 1.0f, k = 0.0f;
      return (x < k ? x : k + (x - k) / r) * 0.95f;
    });
    p.line(f.at(0, -1), f.at(1, 1), 0.8f, ui::mulAlpha(ink, 0.3f));
  } else if (name == "limit") {  // a transfer reaching a ceiling at v
    const float ceil = -0.7f + 1.6f * v, ux = (ceil + 1.0f) * 0.5f;
    for (const Vec2 q : {Vec2{0, -1}, Vec2{ux, ceil}, Vec2{1, ceil}}) pts.add(f.at(q.x, q.y));
  } else if (name == "gate") {  // a transfer cut below the threshold at v
    const float ut = 0.1f + 0.8f * v;
    for (const Vec2 q : {Vec2{0, -1}, Vec2{ut, -1}, Vec2{ut, 2.0f * ut - 1.0f}, Vec2{1, 1}}) pts.add(f.at(q.x, q.y));
  } else if (name == "chorus") {  // three voices spreading apart
    Pts b, d;
    const float s = 0.03f + 0.15f * v;
    sampled(pts, f, 20, [](float u) { return 0.75f * std::sin(kTau * u); });
    sampled(b, f, 20, [&](float u) { return 0.75f * std::sin(kTau * (u - s)); });
    sampled(d, f, 20, [&](float u) { return 0.75f * std::sin(kTau * (u + s)); });
    b.draw(p, thick, ui::mulAlpha(ink, 0.5f));
    d.draw(p, thick, ui::mulAlpha(ink, 0.5f));
  } else if (name == "pan") {  // a dot along a line
    p.line(f.at(0, 0), f.at(1, 0), thick, ui::mulAlpha(ink, 0.5f));
    p.line(f.at(0.5f, -0.6f), f.at(0.5f, 0.6f), thick, ui::mulAlpha(ink, 0.4f));
    p.disc(f.at(v, 0), std::max(1.2f, h * 0.28f), ink);
    return true;
  } else if (name == "tremolo") {  // a wave whose loudness dips deeper as v rises
    sampled(pts, f, 40, [&](float u) { return std::sin(kTau * 4.0f * u) * (1.0f - v * 0.5f * (1.0f + std::cos(kTau * u))) * 0.95f; });
  } else {
    return false;
  }
  pts.draw(p, thick, ink);
  return true;
}

}  // namespace pq::views::panel
