// GL.5: the groove chip and its menu (groove_chip.h).

#include "groove_chip.h"

#include <algorithm>

#include "paint.h"
#include "pq/document/edit_notes.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"

namespace pq::views::groove {

using namespace pq::ui;

namespace {

Rgba swatchOf(const doc::GrooveSlot& g) {
  return rgba((g.colour.rgb >> 16) & 0xFFu, (g.colour.rgb >> 8) & 0xFFu, g.colour.rgb & 0xFFu);
}

void run(ViewContext& ctx, const doc::ops::EditResult& e, std::string_view what) {
  if (!e) {
    ctx.setStatus(std::string(what) + ": " + e.error().message);
    return;
  }
  if (e->empty()) return;
  if (Status s = ctx.store().dispatch(e->command); !s) ctx.setStatus(std::string(what) + ": " + s.error().message);
}

}  // namespace

std::string grooveChipText(const doc::Project& p, doc::TrackId t) {
  const doc::Track* track = doc::findTrackPtr(p, t);
  if (track == nullptr) return {};
  const doc::GrooveSlot* g = doc::trackGroove(p, t);
  return g == nullptr ? std::string("Off") : g->name;  // (a disabled groove: a ring for its dot, the text dimmer)
}

std::vector<MenuItem> grooveMenuItems(ViewContext& ctx, std::vector<doc::TrackId> tracks) {
  std::vector<MenuItem> items;
  const doc::Snapshot& snap = ctx.doc();
  if (!snap || tracks.empty()) return items;
  const doc::Project& p = *snap;
  const doc::Track* first = doc::findTrackPtr(p, tracks.front());
  if (first == nullptr) return items;
  ViewContext* c = &ctx;
  const auto assign = [c, tracks](doc::GrooveAssignment a) {
    run(*c, doc::ops::assignGroove(*c->doc(), tracks, a, tracks.size() > 1 ? "Tracks' Groove" : "Track Groove"), "Groove");
  };
  // The assignment every track shares (none: they differ: nothing checked).
  std::optional<doc::GrooveAssignment> shared = first->groove;
  for (const doc::TrackId t : tracks)
    if (const doc::Track* tr = doc::findTrackPtr(p, t); tr == nullptr || !(tr->groove == *shared)) shared.reset();
  // Inherit names what the first track would inherit: its group's groove, else the Master.
  std::string inherit = "Inherit";
  {
    const std::optional<doc::TrackPath> path = doc::findTrack(p, first->id);
    const doc::Track* parent = path ? doc::parentOf(p, *path) : nullptr;
    const doc::GrooveSlot* up = parent != nullptr ? doc::trackGroove(p, parent->id) : doc::masterGrooveOf(p);
    inherit += " (" + (up != nullptr ? up->name : std::string("Off")) + ")";
  }
  MenuItem inh = MenuItem::item(std::move(inherit), [assign] { assign(doc::GrooveAssignment::inherit()); });
  inh.checked = shared && shared->mode == doc::GrooveMode::Inherit;
  items.push_back(std::move(inh));
  // The named grooves, the Master first (then by id).
  std::vector<const doc::GrooveSlot*> list;
  for (const doc::GrooveSlotPtr& g : *p.grooves) list.push_back(g.get());
  std::stable_partition(list.begin(), list.end(), [&](const doc::GrooveSlot* g) { return g->id == p.masterGroove; });
  for (const doc::GrooveSlot* g : list) {
    const doc::GrooveId id = g->id;
    const size_t users = doc::grooveUsers(p, id).size();
    MenuItem m = MenuItem::item(g->name, [assign, id] { assign(doc::GrooveAssignment::mainGroove(id)); });
    m.shortcut = (g->enabled ? std::string() : std::string("off \xC2\xB7 ")) + std::to_string(users) + (users == 1 ? " track" : " tracks");
    m.swatch = swatchOf(*g);
    m.checked = shared && shared->mode == doc::GrooveMode::Main && shared->main == id;
    items.push_back(std::move(m));
  }
  MenuItem off = MenuItem::item("Off", [assign] { assign(doc::GrooveAssignment::off()); });
  off.checked = shared && shared->mode == doc::GrooveMode::Off;
  items.push_back(std::move(off));
  items.push_back(MenuItem::sep());
  items.push_back(MenuItem::item("New Groove", [c, tracks] {
    run(*c, doc::ops::newGroove(*c->doc(), c->store().ids(), nullptr, tracks), "New Groove");
  }));
  const doc::GrooveSlot* own = doc::trackGroove(p, first->id);
  if (own != nullptr) {
    const doc::GrooveId id = own->id;
    items.push_back(MenuItem::item("Duplicate " + own->name, [c, tracks, id] {
      const doc::GrooveSlot* g = doc::findGroove(*c->doc(), id);
      if (g != nullptr) run(*c, doc::ops::newGroove(*c->doc(), c->store().ids(), g, tracks, "Duplicate Groove"), "Duplicate Groove");
    }));
    items.push_back(MenuItem::sep());
    const bool on = own->enabled;
    MenuItem en = MenuItem::item(own->name + " On", [c, id, on] { run(*c, doc::ops::setGrooveEnabled(*c->doc(), id, !on), "Groove"); });
    en.checked = on;
    items.push_back(std::move(en));
    if (id != p.masterGroove)
      items.push_back(MenuItem::item("Delete " + own->name, [c, id] { run(*c, doc::ops::removeGroove(*c->doc(), id), "Delete Groove"); }));
  }
  return items;
}

GrooveChip::GrooveChip(std::string name, ViewContext& ctx) : Control(std::move(name)), ctx_(ctx) {
  setFocusable(false);
  setInfo("Groove", "The named groove this track plays (grooves work like tunings: every track inherits the Master groove "
                    "through its group unless it picks another, or Off). Click: choose Inherit, a groove, Off, New Groove "
                    "or Duplicate — with several tracks selected (or a group), for all of them in one step — and switch "
                    "the groove on or off. A disabled groove plays straight but keeps its settings.");
  // Repaint only when what it shows may have changed: a groove or an assignment changes Sequence / Meta / the tree.
  docSub_ = ctx_.subscribe([this](const doc::StoreEvent&) {
    const std::string old = text_;
    const Rgba sw = swatch_;
    const bool live = live_;
    seen_ = nullptr;
    refresh();
    if (old != text_ || sw != swatch_ || live != live_) markDirty();
  });
}

void GrooveChip::setTrack(doc::TrackId t) {
  if (t == track_) return;
  track_ = t;
  seen_ = nullptr;
  markDirty();
}

std::vector<doc::TrackId> GrooveChip::targets() const {
  if (!track_.valid()) return {};
  if (selection) {
    std::vector<doc::TrackId> sel = selection();
    if (std::find(sel.begin(), sel.end(), track_) != sel.end()) {
      std::stable_partition(sel.begin(), sel.end(), [&](doc::TrackId t) { return t == track_; });  // the chip's first
      return sel;
    }
  }
  return {track_};
}

void GrooveChip::refresh() const {
  const doc::Snapshot& p = ctx_.doc();
  if (!p || p.get() == seen_) return;
  seen_ = p.get();
  text_ = grooveChipText(*p, track_);
  const doc::GrooveSlot* g = track_.valid() ? doc::trackGroove(*p, track_) : nullptr;
  swatch_ = g != nullptr ? swatchOf(*g) : 0;
  live_ = g != nullptr && g->enabled;
}

const std::string& GrooveChip::text() const {
  refresh();
  return text_;
}

void GrooveChip::openMenu(Vec2 at) {
  if (!track_.valid()) return;
  (void)openContextMenu(*this, at, grooveMenuItems(ctx_, targets()));
}

void GrooveChip::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th || !track_.valid()) return;
  refresh();
  const IRect r = rect();
  const VisualState v = visualState();
  Rgba fill = th->field.fill;
  if (v.pressed) fill = paint::pressOf(fill);
  else if (v.hover) fill = paint::hoverOf(fill);
  paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), fill, th->field.border);
  int32_t x = r.x + ctx.scale.px(6.0f);
  if (alphaOf(swatch_) != 0) {
    const float cr = ctx.scale.exact(3.5f);
    const Vec2 c{static_cast<float>(x) + cr, static_cast<float>(r.y) + static_cast<float>(r.h) / 2.0f};
    if (live_) ctx.dl.addCircleFilled(c, cr, swatch_);
    else ctx.dl.addCircleStroke(c, cr, swatch_, ctx.scale.exact(1.0f));  // disabled: a ring
    x += ctx.scale.px(11.0f);
  }
  const float tx = static_cast<float>(r.right()) - ctx.scale.exact(9.0f), ty = static_cast<float>(r.y) + static_cast<float>(r.h) / 2.0f;
  const float h = ctx.scale.exact(3.0f);
  ctx.dl.addTriangleFilled({tx - h, ty - h * 0.6f}, {tx + h, ty - h * 0.6f}, {tx, ty + h * 0.8f}, th->text.secondary);
  if (const ThemeFonts* f = ctx.res.uiFonts) {
    const IRect tr{x, r.y, std::max(0, static_cast<int32_t>(tx - h) - ctx.scale.px(4.0f) - x), r.h};
    paint::text(ctx, f->small, tr, text_, live_ ? th->text.primary : th->text.secondary, TextAlign::Left);
  }
}

bool GrooveChip::onPointer(const PointerEvent& e) {
  if (!track_.valid()) return false;
  if (e.type == PointerType::Down && (e.button == PointerButton::Left || e.button == PointerButton::Right)) {
    setPressed(e.button == PointerButton::Left);
    if (e.button == PointerButton::Right) openMenu(e.pos);
    return true;
  }
  if (e.type == PointerType::Up && e.button == PointerButton::Left && pressedNow()) {
    setPressed(false);
    if (rect().contains(e.pos)) openMenu({static_cast<float>(rect().x), static_cast<float>(rect().bottom())});
    return true;
  }
  return false;
}

}  // namespace pq::views::groove
