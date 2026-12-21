#pragma once

// BR20.E: a theme's main parts chosen one by one over a preset (Preferences → Display → Look). Kept apart from theme.h
// (no colours, no fonts) so the app settings and ViewPrefs carry it without the theme's headers.
//
// A theme is a preset with each main part optionally chosen on its own: the palette (every colour, font, metric and the
// clip palette: everything but Theme::Style, so the legibility rules travel with the colours) from another preset, and
// any style flag set to another value. Picking a preset (the Theme chooser) clears the parts; a part changed afterwards
// keeps the others. ViewPrefs::themeParts holds them (app settings); pq/ui/theme.h combineTheme / loadThemeChoice apply
// them.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace pq::ui {

// Theme::Style's flags, in the theme file's order.
enum class ThemeStylePart : uint8_t { Cable, Frame, Knob, Background, Device, Readout, Collapsed, Trim };
inline constexpr size_t kThemeStyleParts = 8;
// A part's values as the theme file names them (its enum's order), e.g. Knob: arc, orb, rosette, led.
std::span<const std::string_view> themeStyleChoices(ThemeStylePart part) noexcept;

struct ThemeParts {
  std::string palette;  // a preset id whose palette is used; "": the theme preset's own
  std::array<int8_t, kThemeStyleParts> style{-1, -1, -1, -1, -1, -1, -1, -1};  // per ThemeStylePart: a value, -1 the preset's
  // Whether any part is chosen apart from the preset (the Theme chooser then reads "Custom").
  bool custom() const noexcept {
    if (!palette.empty()) return true;
    for (const int8_t v : style)
      if (v >= 0) return true;
    return false;
  }
  bool operator==(const ThemeParts&) const = default;
};

}  // namespace pq::ui
