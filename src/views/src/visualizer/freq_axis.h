#pragma once

// The frequency axis at the left of the Visualizer's two views (VS.2): the frequencies worth a name, their names, and the
// strip they stand in. The spectrogram's can be dragged (PrintPane::Axis), the stereo image's always shows everything.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <string_view>

#include "pq/dsp/source_analyzer.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/ui/widget.h"

namespace pq::views::visualizer {

inline constexpr float kFreqAxisW = 40.0f;  // logical px

// 50, 200, 1k, 1.5k.
inline size_t formatHz(double hz, std::span<char> buf) noexcept {
  const int n = hz >= 999.5 ? std::snprintf(buf.data(), buf.size(), "%.3gk", hz / 1000.0) : std::snprintf(buf.data(), buf.size(), "%.3g", hz);
  return static_cast<size_t>(std::max(0, n));
}

// The frequencies worth a line, the important ones first: decades (rank 0), 2 and 5 (1), 3 and 7 (2), the other digits (3),
// then 1.5 and 2.5 …, the even tenths, the odd ones (4 – 6).
template <class F>
void frequencies(double lo, double hi, F&& f) {
  static constexpr std::array<double, 1> kDecade{1};
  static constexpr std::array<double, 2> kHalves{2, 5}, kThirds{3, 7};
  static constexpr std::array<double, 4> kDigits{4, 6, 8, 9};
  auto pass = [&](std::span<const double> digits, int rank) {
    for (double d = 10.0; d <= 10000.0; d *= 10.0)
      for (const double k : digits)
        if (const double hz = d * k; hz >= lo && hz <= hi) f(hz, rank);
  };
  pass(kDecade, 0);
  pass(kHalves, 1);
  pass(kThirds, 2);
  pass(kDigits, 3);
  for (double d = 10.0; d <= 10000.0; d *= 10.0)
    for (const double k : {1.5, 2.5, 3.5})
      if (const double hz = d * k; hz >= lo && hz <= hi) f(hz, 4);
  for (const int odd : {0, 1})
    for (double d = 10.0; d <= 10000.0; d *= 10.0)
      for (int k = 12 + odd; k < 100; k += 2)
        if (const double hz = d * k * 0.1; k % 10 != 0 && hz >= lo && hz <= hi) f(hz, 5 + odd);
}

// A frequency's rule across a view: 1 px, a decade's a little brighter.
inline ui::Rgba freqRuleColour(int rank) noexcept { return ui::rgba(255, 255, 255, rank == 0 ? 20 : 11); }

// The strip `r`: the names of the frequencies lo … hi, each only where there is room for it. yOf(hz): device px.
template <class Y>
void paintFreqAxis(ui::PaintContext& ctx, const ui::IRect& r, double lo, double hi, Y&& yOf) {
  const ui::Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  const float right = static_cast<float>(r.right());
  ctx.dl.addRectFilled(r.toRect(), th->arrangement.ruler);
  ctx.dl.addRectFilled({right - 1.0f, static_cast<float>(r.y), right, static_cast<float>(r.bottom())}, th->arrangement.separator);
  ui::TextSystem* ts = ctx.res.text;
  if (ts == nullptr || ctx.res.uiFonts == nullptr) return;
  const ui::FontId font = ctx.res.uiFonts->small;
  const float size = static_cast<float>(ts->metrics(font).pixelSize), cap = std::round(0.727f * size);
  const float tick = std::round(static_cast<float>(ctx.scale.px(3.0f)));
  const bool wide = dsp::sourceRowOf(static_cast<float>(hi)) - dsp::sourceRowOf(static_cast<float>(lo)) > 0.5f * static_cast<float>(dsp::SourceColumn::kRows);
  float taken[64];
  size_t n = 0;
  frequencies(lo, hi, [&](double hz, int rank) {
    if (rank > 4 && wide) return;
    const float room = std::round((rank < 2 ? 1.4f : rank < 3 ? 1.7f : 2.4f) * size);
    const float y = std::round(yOf(hz));
    if (n == std::size(taken) || y < static_cast<float>(r.y) + 0.5f * cap + 1.0f || y > static_cast<float>(r.bottom()) - 0.5f * cap - 1.0f) return;
    for (size_t i = 0; i < n; ++i)
      if (std::fabs(taken[i] - y) < room) return;
    taken[n++] = y;
    char buf[16];
    const std::string_view s(buf, formatHz(hz, buf));
    ctx.dl.addRectFilled({right - 1.0f - tick, y, right - 1.0f, y + 1.0f}, ui::withAlpha(th->arrangement.rulerText, 130));
    const float w = static_cast<float>(ts->measure(font, s));
    ts->draw(ctx.dl, font, {right - 2.0f * tick - 1.0f - w, y + std::round(0.5f * cap)}, s, th->arrangement.rulerText);
  });
}

}  // namespace pq::views::visualizer
