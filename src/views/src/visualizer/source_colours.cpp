#include "source_colours.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace pq::views::visualizer {

namespace {

constexpr float kDeg = 3.14159265358979f / 180.0f;
constexpr float kGrey = 0.03f;    // below this chroma a track's colour has no hue of its own
constexpr float kOneHue = 8.0f;   // two tracks this close in hue share one colour, light or dark (the palette's columns are 10° apart)
constexpr float kDark = 0.66f, kLight = 0.86f, kGreyDark = 0.80f;  // (a grey one is lighter than what is added on the way, kAddedColour)
constexpr float kVividLeast = 0.10f, kVividMost = 0.18f;           // the chroma
// A pale colour keeps less chroma, but is as far from a grey as two sources are from each other: a cut's mark does not make it one.
// And the paler, the lighter: a boost's mark makes a sound lighter, and would make a pale dark one the vivid one of its hue.
constexpr float kPaleLeast = kApart, kPaleDark = 0.84f;
constexpr float kGreyHue = 250.0f;  // where one that may not stay grey looks first: blue, which the red-green blind tell from grey too
// What a difference in lightness counts for between two sources. In the picture it means level: half where they may only move a
// little, next to nothing for one that looks for a hue of its own.
constexpr float kLightNear = 0.5f, kLightFar = 0.25f;
constexpr int kHueSteps = 6, kLightSteps = 4;  // up to kOwnHue and kOwnLight, each way
constexpr float kLightCost = 1.6f;             // all of kOwnLight is as far as this much of kOwnHue: it is the hue that names a source
// A source that shares its track's colour: any hue at the first of these, then at the two others, for when the hues run out.
struct Shade {
  float L, C;
};
constexpr std::array<Shade, 3> kShades{{{0.755f, 0.165f}, {0.85f, 0.09f}, {0.64f, 0.18f}}};
constexpr float kShadeCost = 180.0f;  // (degrees of hue: every hue comes before another shade)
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
// Two tracks' colours that are one, or light and dark of it. (A pale one beside a vivid one is another colour.)
bool shared(Oklch a, Oklch b) noexcept {
  if (a.C < kGrey || b.C < kGrey) return a.C < kGrey && b.C < kGrey;
  return hueApart(a.h, b.h) <= kOneHue && std::fabs(a.C - b.C) < kApart;
}
float between(const std::array<float, 3>& a, const std::array<float, 3>& b, float light = 1.0f) noexcept {
  const float l = light * (a[0] - b[0]), x = a[1] - b[1], y = a[2] - b[2];
  return std::sqrt(l * l + x * x + y * y);
}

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

Oklch ownColour(uint32_t rgb) noexcept {
  const Oklch c = oklchOf(rgb);
  if (c.C < kGrey) return {std::clamp(c.L, kGreyDark, kLight), 0.0f, kGreyHue};
  const float pale = std::clamp((kVividLeast - c.C) / (kVividLeast - kGrey), 0.0f, 1.0f);
  return {std::clamp(c.L, std::lerp(kDark, kPaleDark, pale), kLight), std::clamp(c.C, std::lerp(kVividLeast, kPaleLeast, pale), kVividMost), c.h};
}

std::vector<Oklch> SourceColours::assign(std::span<const Source> shown) {
  if (std::equal(shown.begin(), shown.end(), last_.begin(), last_.end())) return said_;
  struct Who {
    size_t at;
    Known* known;
    Oklch track, own;  // its track's colour, and what is made of it
    bool shares;
  };
  std::vector<Who> all;
  for (size_t i = 0; i < shown.size(); ++i) {
    Known& k = known_[shown[i].track];
    if (k.since == 0) k.since = ++clock_;
    if (k.rgb != shown[i].rgb) k.rgb = shown[i].rgb, k.away = false;
    all.push_back({i, &k, oklchOf(k.rgb), ownColour(k.rgb), false});
  }
  std::sort(all.begin(), all.end(), [](const Who& a, const Who& b) { return a.known->since < b.known->since; });
  std::vector<Oklch> firsts;
  for (Who& w : all) {
    w.shares = std::any_of(firsts.begin(), firsts.end(), [&](Oklch f) { return shared(f, w.track); });
    if (!w.shares) firsts.push_back(w.track);
  }

  const bool blind = shown.size() <= kBlindMost;
  struct Placed {
    std::array<float, 3> lab;
    RedGreenBlind seen;
  };
  std::vector<Placed> placed;
  placed.reserve(shown.size());
  const auto measured = [&](Oklch c) {
    return Placed{{c.L, c.C * std::cos(c.h * kDeg), c.C * std::sin(c.h * kDeg)}, blind ? redGreenBlind(c) : RedGreenBlind{}};
  };
  // How near the nearest other one is.
  const auto room = [&](Oklch c, float light) {
    const Placed x = measured(c);
    float d = 1e9f;
    for (const Placed& p : placed) {
      d = std::min(d, between(p.lab, x.lab, light));
      if (blind) d = std::min({d, kBlindWeight * between(p.seen.deutan, x.seen.deutan), kBlindWeight * between(p.seen.protan, x.seen.protan)});
    }
    return d;
  };
  // The nearest place with room, else the one with the most.
  struct Search {
    Oklch best;
    float off = 1e9f, widest = -1.0f;
    void look(Oklch c, float wide, float away) noexcept {
      if (wide > widest + 1e-4f || (wide > widest - 1e-4f && away < off)) best = c, off = away, widest = std::max(widest, wide);
    }
  };
  const auto aside = [&](Oklch own) {  // a little
    Search s{own};
    for (int i = -kHueSteps; i <= kHueSteps; ++i)
      for (int k = -kLightSteps; k <= kLightSteps; ++k) {
        const float hue = static_cast<float>(i) / kHueSteps, light = static_cast<float>(k) / kLightSteps;
        const Oklch c{std::clamp(own.L + kOwnLight * light, kDark, kLight), own.C, wrap(own.h + kOwnHue * hue)};
        s.look(c, std::min(room(c, kLightNear), kApart), std::fabs(hue) + kLightCost * std::fabs(light));
      }
    return s.best;
  };
  const auto elsewhere = [&](Oklch own) {  // as far as it takes
    Search s{own};
    const bool grey = own.C == 0.0f;  // (it has no hue to stay near: it takes the one with the most room around it)
    for (size_t k = 0; k < kShades.size(); ++k)
      for (int i = 0; i < kHues; ++i) {
        const float hue = 360.0f / kHues * static_cast<float>(i);
        const Oklch c{kShades[k].L, kShades[k].C, wrap(own.h + hue)};
        const float wide = room(c, kLightFar);
        s.look(c, grey && k == 0 ? wide : std::min(wide, kFarApart), (grey ? 0.0f : hueApart(hue, 0.0f)) + kShadeCost * static_cast<float>(k));
      }
    return s.best;
  };

  // First who has a colour of his own, so that nobody who has none takes it.
  std::vector<Oklch> out(shown.size());
  for (const bool shares : {false, true})
    for (const Who& w : all) {
      if (w.shares != shares) continue;
      const float apart = shares ? kFarApart : kApart, light = shares ? kLightFar : kLightNear;
      const bool stays = !shares && w.own.C == 0.0f;  // (the one that is grey: no colour is that near to it)
      Oklch c = w.own;
      if (!stays && room(c, light) < apart) {
        // Where it was before, a little closer is all right: a colour that stays is worth more. (Not one that is too far from its own now.)
        const Oklch& m = w.known->moved;
        const bool there = w.known->away && (shares || (hueApart(m.h, c.h) <= kOwnHue + 0.1f && std::fabs(m.L - c.L) <= kOwnLight + 1e-3f && m.C == c.C));
        c = there && room(m, light) >= 0.6f * apart ? m : shares ? elsewhere(c) : aside(c);
        w.known->moved = c, w.known->away = true;
      }
      out[w.at] = c;
      placed.push_back(measured(c));
    }
  last_.assign(shown.begin(), shown.end());
  said_ = std::move(out);
  return said_;
}

}  // namespace pq::views::visualizer
