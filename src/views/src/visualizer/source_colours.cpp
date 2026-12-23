#include "source_colours.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace pq::views::visualizer {

namespace {

constexpr float kDeg = 3.14159265358979f / 180.0f;
// The lightness and chroma a source has, then the two shades for when the hues run out.
struct Shade {
  float L, C;
};
constexpr std::array<Shade, 3> kShades{{{0.755f, 0.165f}, {0.85f, 0.09f}, {0.64f, 0.18f}}};
constexpr float kShadeCost = 55.0f;  // another shade is as far from the track's colour as this many degrees of hue
constexpr float kGrey = 0.03f;       // below this chroma a track's colour has no hue of its own
constexpr int kHues = 72;

float toLinear(float v) noexcept { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
float toGamma(float v) noexcept { return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f; }

struct Linear {
  float r, g, b;
};
Linear linearOf(Oklch c) noexcept {
  const float a = c.C * std::cos(c.h * kDeg), b = c.C * std::sin(c.h * kDeg);
  const float l0 = c.L + 0.3963377774f * a + 0.2158037573f * b, m0 = c.L - 0.1055613458f * a - 0.0638541728f * b;
  const float s0 = c.L - 0.0894841775f * a - 1.2914855480f * b;
  const float l = l0 * l0 * l0, m = m0 * m0 * m0, s = s0 * s0 * s0;
  return {4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s, -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s,
          -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s};
}
bool fits(Linear c) noexcept {
  constexpr float e = 1e-3f;
  return c.r >= -e && c.g >= -e && c.b >= -e && c.r <= 1.0f + e && c.g <= 1.0f + e && c.b <= 1.0f + e;
}
float hueApart(float a, float b) noexcept {
  const float d = std::fabs(std::remainder(a - b, 360.0f));
  return d;
}
float wrap(float h) noexcept { return h - 360.0f * std::floor(h / 360.0f); }

std::array<float, 3> labOf(Linear c) noexcept {
  const float l = std::cbrt(0.4122214708f * c.r + 0.5363325363f * c.g + 0.0514459929f * c.b);
  const float m = std::cbrt(0.2119034982f * c.r + 0.6806995451f * c.g + 0.1073969566f * c.b);
  const float s = std::cbrt(0.0883024619f * c.r + 0.2817188376f * c.g + 0.6299787005f * c.b);
  return {0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s, 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
          0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s};
}
float between(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

}  // namespace

Oklch oklchOf(uint32_t rgb) noexcept {
  const auto [L, A, B] = labOf({toLinear(static_cast<float>((rgb >> 16) & 255u) / 255.0f), toLinear(static_cast<float>((rgb >> 8) & 255u) / 255.0f),
                                toLinear(static_cast<float>(rgb & 255u) / 255.0f)});
  return {L, std::hypot(A, B), wrap(std::atan2(B, A) / kDeg)};
}

Rgbf rgbOf(Oklch c) noexcept {
  Linear x = linearOf(c);
  if (!fits(x)) {
    float lo = 0.0f, hi = c.C;
    for (int i = 0; i < 12; ++i) {
      const float mid = 0.5f * (lo + hi);
      (fits(linearOf({c.L, mid, c.h})) ? lo : hi) = mid;
    }
    x = linearOf({c.L, lo, c.h});
  }
  auto out = [](float v) { return toGamma(std::clamp(v, 0.0f, 1.0f)); };
  return {out(x.r), out(x.g), out(x.b)};
}

ui::Rgba packed(Rgbf c) noexcept {
  auto b = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
  return ui::rgba(b(c.r), b(c.g), b(c.b));
}

float distance(Oklch a, Oklch b) noexcept {
  const float da = a.C * std::cos(a.h * kDeg) - b.C * std::cos(b.h * kDeg), db = a.C * std::sin(a.h * kDeg) - b.C * std::sin(b.h * kDeg);
  return std::sqrt((a.L - b.L) * (a.L - b.L) + da * da + db * db);
}

RedGreenBlind redGreenBlind(Oklch c) noexcept {
  const Rgbf s = rgbOf(c);
  const Linear x{toLinear(s.r), toLinear(s.g), toLinear(s.b)};
  auto seen = [&](const float (&m)[9]) {
    auto row = [&](int i) { return std::max(0.0f, m[i] * x.r + m[i + 1] * x.g + m[i + 2] * x.b); };
    return labOf({row(0), row(3), row(6)});
  };
  static constexpr float kDeutan[9] = {0.367322f, 0.860646f, -0.227968f, 0.280085f, 0.672501f, 0.047413f, -0.011820f, 0.042940f, 0.968881f};
  static constexpr float kProtan[9] = {0.152286f, 1.052583f, -0.204868f, 0.114503f, 0.786281f, 0.099216f, -0.003882f, -0.048116f, 1.051998f};
  return {seen(kDeutan), seen(kProtan)};
}

Oklch rampAt(Oklch c, float u) noexcept {
  const float x = 2.0f * std::clamp(u, 0.0f, 1.0f) - 1.0f;
  return {c.L + 0.045f * x, c.C, wrap(c.h + 11.0f * x)};
}

Oklch shade(Oklch c, bool outdated, bool dimmed) noexcept {
  if (outdated) c.L *= 0.70f, c.C *= 0.6f;
  if (dimmed) c.L *= 0.72f, c.C *= 0.2f;  // (the dark gain chroma: print_compose.h kVivid)
  return c;
}

std::vector<Oklch> SourceColours::assign(std::span<const Source> shown) {
  std::vector<Oklch> out(shown.size());
  std::vector<uint8_t> done(shown.size(), 0);
  struct Placed {
    Oklch colour;
    RedGreenBlind blind;
  };
  std::vector<Placed> placed;
  auto nearest = [&](Oklch c) {
    float d = 1e9f;
    if (shown.size() > kBlindMost) {
      for (const Placed& p : placed) d = std::min(d, distance(p.colour, c));
      return d;
    }
    if (placed.empty()) return d;
    const RedGreenBlind blind = redGreenBlind(c);
    for (const Placed& p : placed)
      d = std::min({d, distance(p.colour, c), kBlindWeight * between(p.blind.deutan, blind.deutan), kBlindWeight * between(p.blind.protan, blind.protan)});
    return d;
  };
  auto place = [&](size_t i, Oklch c) {
    out[i] = c;
    done[i] = 1;
    placed.push_back({c, redGreenBlind(c)});
  };
  // Who has a colour keeps it, the oldest first, unless its track was recoloured or an older one is too close to it now
  // (two that were never shown together). A little closer than kApart is all right: a colour that stays is worth more.
  std::vector<size_t> old;
  for (size_t i = 0; i < shown.size(); ++i)
    if (const auto it = given_.find(shown[i].track); it != given_.end() && it->second.rgb == shown[i].rgb) old.push_back(i);
  std::sort(old.begin(), old.end(), [&](size_t a, size_t b) { return given_[shown[a].track].since < given_[shown[b].track].since; });
  for (const size_t i : old)
    if (const Oklch c = given_[shown[i].track].colour; nearest(c) >= 0.6f * kApart) place(i, c);

  for (size_t i = 0; i < shown.size(); ++i) {
    if (done[i] != 0) continue;
    const Oklch own = oklchOf(shown[i].rgb);
    const bool grey = own.C < kGrey;
    Oklch best{kShades[0].L, kShades[0].C, own.h};
    if (grey || nearest(best) < kApart) {
      // The candidates are the hues around the track's own, then the other shades.
      float bestCost = 1e9f, widest = -1.0f;
      for (size_t s = 0; s < kShades.size(); ++s)
        for (int k = 0; k < kHues; ++k) {
          const float h = wrap(own.h + 360.0f / kHues * static_cast<float>(k));
          const Oklch c{kShades[s].L, kShades[s].C, h};
          // (Grey has no hue to stay near: it takes the one with the most room around it.)
          const float room = placed.empty() ? kApart : grey && s == 0 ? nearest(c) : std::min(nearest(c), kApart);
          const float cost = (grey ? 0.0f : hueApart(h, own.h)) + kShadeCost * static_cast<float>(s);
          if (room > widest + 1e-4f || (room > widest - 1e-4f && cost < bestCost)) best = c, bestCost = cost, widest = std::max(widest, room);
        }
    }
    place(i, best);
    Given& g = given_[shown[i].track];
    const bool had = g.since != 0;
    g = {shown[i].rgb, best, had ? g.since : ++clock_};
  }
  return out;
}

}  // namespace pq::views::visualizer
