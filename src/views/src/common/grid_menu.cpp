#include "grid_menu.h"

#include <cstdint>
#include <string>
#include <utility>

#include "pq/core/grid.h"
#include "pq/views/view_context.h"

namespace pq::views {

using ui::MenuItem;

std::vector<MenuItem> gridMenuItems(ViewContext& ctx) {
  const GridSpec g = ctx.grid();
  std::vector<MenuItem> items;
  std::vector<MenuItem> adaptive;
  for (int l = kGridLevelMin; l <= kGridLevelMax; ++l) {
    MenuItem m = MenuItem::item(adaptiveLevelName(l), [&ctx, l] {
      GridSpec s = ctx.grid();
      s.mode = GridMode::Adaptive;
      s.level = static_cast<int8_t>(l);
      s.off = false;
      ctx.setGrid(s);
    });
    m.checked = !g.off && g.mode == GridMode::Adaptive && g.level == l;
    adaptive.push_back(std::move(m));
  }
  MenuItem ad = MenuItem::sub("Adaptive Grid", std::move(adaptive));
  ad.checked = !g.off && g.mode == GridMode::Adaptive;
  items.push_back(std::move(ad));
  std::vector<MenuItem> fixed;
  for (int x = kGridFixedExpMin; x <= kGridFixedExpMax; ++x) {
    MenuItem m = MenuItem::item(fixedValueName(x), [&ctx, x] {
      GridSpec s = ctx.grid();
      s.mode = GridMode::Fixed;
      s.fixedExp = static_cast<int8_t>(x);
      s.off = false;
      ctx.setGrid(s);
    });
    m.checked = !g.off && g.mode == GridMode::Fixed && g.fixedExp == x;
    fixed.push_back(std::move(m));
  }
  MenuItem fx = MenuItem::sub("Fixed Grid", std::move(fixed));
  fx.checked = !g.off && g.mode == GridMode::Fixed;
  items.push_back(std::move(fx));
  items.push_back(MenuItem::sep());
  constexpr std::pair<uint8_t, const char*> kTuplets[] = {
      {uint8_t{1}, "Straight"}, {uint8_t{3}, "Triplet"}, {uint8_t{5}, "5-Tuplet"}, {uint8_t{7}, "7-Tuplet"}, {uint8_t{11}, "11-Tuplet"}};
  for (const auto& [n, label] : kTuplets) {
    MenuItem m = MenuItem::item(label, [&ctx, tuplet = n] {
      GridSpec s = ctx.grid();
      s.tuplet = tuplet;
      s.off = false;
      ctx.setGrid(s);
    }, n == 3 ? "Ctrl+3" : "");
    m.checked = g.tuplet == n;
    items.push_back(std::move(m));
  }
  items.push_back(MenuItem::sep());
  MenuItem snap = MenuItem::item("Snap to Grid", [&ctx] { ctx.setGrid(ctx.grid().snapToggled()); }, "Ctrl+4");
  snap.checked = g.snap;
  items.push_back(std::move(snap));
  MenuItem off = MenuItem::item("Off", [&ctx] {
    GridSpec s = ctx.grid();
    s.off = !s.off;
    ctx.setGrid(s);
  });
  off.checked = g.off;
  items.push_back(std::move(off));
  return items;
}

MenuItem gridSubmenu(ViewContext& ctx) { return MenuItem::sub("Grid", gridMenuItems(ctx)); }

}  // namespace pq::views
