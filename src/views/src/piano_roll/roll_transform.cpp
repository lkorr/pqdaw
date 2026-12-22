// TF.1: the roll's side of the transform menu (pq/views/transform_menu.h): what it acts on (the selection, or the whole
// clip), the grid, the selection it shows while previewing and after a cancel, and where the popover goes (beside the
// selected notes, never over them).

#include <algorithm>
#include <cmath>
#include <string>

#include "pq/views/transform_menu.h"
#include "roll_state.h"
#include "roll_widgets.h"
#include "pq/document/edit_core.h"

namespace pq::views::roll {

namespace {

ui::IRect unite(const ui::IRect& a, const ui::IRect& b) noexcept {
  if (a.empty()) return b;
  if (b.empty()) return a;
  const int32_t x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
  return {x0, y0, std::max(a.right(), b.right()) - x0, std::max(a.bottom(), b.bottom()) - y0};
}

TransformHost hostOf(RollState& s, ui::Vec2 at) {
  TransformHost h;
  std::vector<doc::NoteKey> keys = s.selectionKeys();  // empty: the whole clip
  const bool whole = keys.empty();
  h.what = whole ? std::string("whole clip") : std::to_string(keys.size()) + (keys.size() == 1 ? " note" : " notes");
  // The popover hugs the selected notes (on screen) and the ring keeps clear of them (BR17.A2: also when they fill most
  // of the area — the menus then go beside them or cover the least); with none, a point at the pointer.
  ui::IRect around{};
  for (const doc::NoteKey& k : keys)
    if (const doc::Note* n = s.findNote(k.id)) {
      const ui::IRect r = s.screenRectOf(n->start, n->length, n->pitch);
      around = unite(around, r);
    }
  around = ui::intersect(around, s.area());
  if (around.empty())
    around = {static_cast<int32_t>(std::lround(at.x)) - 1, static_cast<int32_t>(std::lround(at.y)) - 1, 2, 2};
  h.around = around;
  h.targets.push_back({s.clipRef(), std::move(keys), 0});
  std::weak_ptr<RollState*> w = s.self();
  auto live = [w]() -> RollState* {
    const std::shared_ptr<RollState*> p = w.lock();
    return p ? *p : nullptr;
  };
  h.alive = [live] { return live() != nullptr; };
  h.grid = [live]() -> std::optional<Grid> {
    RollState* st = live();
    return st ? std::optional<Grid>(st->grid()) : std::nullopt;
  };
  // While previewing and after Apply: the transformed notes selected (a whole-clip transform keeps an empty selection).
  if (!whole) {
    const doc::ClipRef ref = s.clipRef();
    h.adopt = [live, ref](const doc::ops::Edit& e) {
      RollState* st = live();
      if (!st || !(e.noteClip.track == ref.track && e.noteClip.clip == ref.clip)) return;
      std::vector<uint32_t> ids;
      ids.reserve(e.notes.size());
      for (const doc::NoteKey& k : e.notes) ids.push_back(k.id.value);
      st->select(std::move(ids));
    };
  }
  h.restore = [live, keep = s.selection()] {
    if (RollState* st = live()) st->select(keep);
  };
  return h;
}

}  // namespace

ui::RadialMenu* RollState::openTransform(std::optional<ui::Vec2> at) {
  if (!clip_ || !noteArea || !noteArea->tree()) return nullptr;
  const ui::IRect a = noteArea->rect();
  ui::Vec2 p = at ? *at : noteArea->tree()->pointerPos();
  if (!at && !(p.x >= static_cast<float>(a.x) && p.x < static_cast<float>(a.right()) && p.y >= static_cast<float>(a.y) &&
               p.y < static_cast<float>(a.bottom())))
    p = {static_cast<float>(a.x) + 0.5f * static_cast<float>(a.w), static_cast<float>(a.y) + 0.5f * static_cast<float>(a.h)};
  return openTransformMenu(ctx, *noteArea, p, hostOf(*this, p));
}

bool RollState::repeatTransform() {
  if (!clip_) return false;
  const ui::Vec2 p = noteArea && noteArea->tree() ? noteArea->tree()->pointerPos() : ui::Vec2{0, 0};
  return views::repeatTransform(ctx, hostOf(*this, p));
}

}  // namespace pq::views::roll
