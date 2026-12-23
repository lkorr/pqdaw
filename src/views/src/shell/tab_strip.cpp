// The project tabs in the menu bar's row (TB.6). See tab_strip.h.

#include "tab_strip.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <numeric>

#include "../common/paint.h"
#include "pq/document/serialize.h"
#include "pq/ui/theme.h"
#include "pq/views/als_import.h"

namespace pq::views::shell {

using namespace pq::ui;

namespace {

// Logical px.
constexpr float kPad = 8.0f;     // before the name
constexpr float kCross = 18.0f;  // the close cross's place at the end of a tab; an unsaved project's dot stands there too
constexpr float kLeast = 72.0f, kMost = 200.0f;
constexpr float kEnd = 20.0f;  // "+" and the arrow

Vec2 centre(const IRect& r) {
  return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)};
}

void cross(DrawList& dl, Vec2 c, float r, float w, Rgba col) {
  for (const float s : {1.0f, -1.0f}) {
    const float n = 0.5f * w * 0.70710678f;
    const Vec2 q[4] = {{c.x - r + n, c.y - s * r - s * n}, {c.x + r + n, c.y + s * r - s * n},
                       {c.x + r - n, c.y + s * r + s * n}, {c.x - r - n, c.y - s * r + s * n}};
    dl.addConvexPolyFilled(q, col);
  }
}

}  // namespace

}  // namespace pq::views::shell

namespace {
std::filesystem::path pathOf(std::string_view utf8) { return std::filesystem::path(std::u8string(utf8.begin(), utf8.end())); }
}  // namespace

std::vector<std::string> pq::views::droppedProjects(const std::vector<std::string>& paths) {
  std::vector<std::string> out;
  for (const std::string& p : paths) {
    const std::string dir = projectDirFromPickedPath(p);
    std::error_code ec;
    if (dir.empty() || !std::filesystem::is_regular_file(pathOf(dir) / pathOf(doc::kProjectFileName), ec)) return {};
    out.push_back(dir);
  }
  return out;
}

namespace pq::views::shell {

TabStrip::TabStrip(ViewContext& ctx) : Widget("project-tabs"), ctx_(ctx), port_(*ctx.projectTabs()), tabs_(port_.tabs()) {
  setFocusable(false);
  setKeepsFocus(true);
  setClipChildren(true);
  port_.addListener(this);
}

TabStrip::~TabStrip() { port_.removeListener(this); }

void TabStrip::projectTabsChanged() {
  std::vector<ProjectTabs::Tab> now = port_.tabs();
  if (now == tabs_) return;
  tabs_ = std::move(now);
  places_.scale = 0.0f;
  showShown_ = true;
  markDirty();
}

const TabStrip::Places& TabStrip::places() const {
  const UiTree* t = tree();
  const UiScale s = t ? t->uiScale() : UiScale{};
  Places& p = places_;
  if (p.scale == s.factor && p.in == rect()) return p;
  const PaintResources* res = t ? t->resources() : nullptr;
  p.scale = s.factor;
  p.in = rect();
  p.tabs.assign(tabs_.size(), {});
  p.plus = p.more = {};
  const IRect r = rect();
  if (r.w <= 0 || tabs_.empty()) return p;
  const int32_t least = s.px(kLeast), most = s.px(kMost), end = s.px(kEnd);
  std::vector<int32_t> w(tabs_.size());
  for (size_t i = 0; i < tabs_.size(); ++i) {
    const int32_t text = res && res->text && res->uiFonts ? res->text->measure(res->uiFonts->body, tabs_[i].name)
                                                          : static_cast<int32_t>(tabs_[i].name.size()) * s.px(7);
    w[i] = std::clamp(text + s.px(kPad) + s.px(kCross), least, most);
  }
  // The widest ones give way first, all down to the least width.
  int32_t room = std::max(0, r.w - end);
  int64_t sum = std::accumulate(w.begin(), w.end(), int64_t{0});
  size_t show = tabs_.size(), first = 0;
  if (static_cast<int64_t>(least) * static_cast<int64_t>(w.size()) > room) {
    room = std::max(0, room - end);
    show = std::clamp<size_t>(static_cast<size_t>(room / std::max(1, least)), 1, tabs_.size());
    if (showShown_) {
      const auto it = std::find_if(tabs_.begin(), tabs_.end(), [](const auto& tab) { return tab.shown; });
      const auto k = static_cast<size_t>(it - tabs_.begin());
      if (it != tabs_.end()) first_ = std::clamp(first_, k + 1 > show ? k + 1 - show : 0, k);
    }
    first_ = std::min(first_, tabs_.size() - show);
    first = first_;
    for (size_t i = first; i < first + show; ++i) w[i] = std::min(room / static_cast<int32_t>(show), most);
  } else {
    first_ = 0;
    int32_t cap = most;
    while (sum > room && cap > least) {
      --cap;
      sum = 0;
      for (const int32_t x : w) sum += std::min(x, cap);
    }
    for (int32_t& x : w) x = std::min(x, cap);
  }
  int32_t x = r.x;
  for (size_t i = first; i < first + show; ++i) {
    p.tabs[i] = intersect(IRect{x, r.y, w[i], r.h}, r);
    x += w[i];
  }
  if (show < tabs_.size()) {
    p.more = intersect(IRect{x, r.y, end, r.h}, r);
    x += end;
  }
  p.plus = intersect(IRect{x, r.y, end, r.h}, r);
  return p;
}

IRect TabStrip::tabRect(size_t i) const { return i < places().tabs.size() ? places().tabs[i] : IRect{}; }
IRect TabStrip::closeRect(size_t i) const {
  const IRect r = tabRect(i);
  if (r.empty()) return {};
  const int32_t w = std::min(r.w, (tree() ? tree()->uiScale() : UiScale{}).px(kCross));
  return {r.right() - w, r.y, w, r.h};
}
IRect TabStrip::plusRect() const { return places().plus; }
IRect TabStrip::moreRect() const { return places().more; }

TabStrip::Hit TabStrip::hitAt(Vec2 p) const {
  if (plusRect().contains(p)) return {Part::Plus, 0};
  if (moreRect().contains(p)) return {Part::More, 0};
  for (size_t i = 0; i < tabs_.size(); ++i)
    if (tabRect(i).contains(p)) return {closeRect(i).contains(p) ? Part::Close : Part::Tab, tabs_[i].id};
  return {};
}

void TabStrip::setHover(Hit h) {
  if (h == hover_) return;
  hover_ = h;
  tip_.clear();
  const auto it = std::find_if(tabs_.begin(), tabs_.end(), [&](const auto& t) { return t.id == h.id; });
  if (h.part == Part::Tab && it != tabs_.end()) tip_ = it->dir.empty() ? it->name + ", not saved yet" : it->dir;
  else if (h.part == Part::Close) tip_ = "Close";
  else if (h.part == Part::Plus) tip_ = "New project";
  else if (h.part == Part::More) tip_ = "All open projects";
  markDirty();
  infoChanged();
}

void TabStrip::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  const ThemeFonts* f = ctx.res.uiFonts;
  if (!th || !f) return;
  const UiScale s = tree() ? tree()->uiScale() : UiScale{};
  const float line = std::max(1.0f, std::round(s.factor));
  for (size_t i = 0; i < tabs_.size(); ++i) {
    const IRect r = tabRect(i);
    if (r.empty() || intersect(r, ctx.clip).empty()) continue;
    const ProjectTabs::Tab& t = tabs_[i];
    const bool over = hover_.id == t.id && (hover_.part == Part::Tab || hover_.part == Part::Close);
    const Rect q = r.toRect();
    if (t.shown) {
      ctx.dl.addRectFilled(q, th->control.fill);
      ctx.dl.addRectFilled({q.x0, q.y0, q.x1, q.y0 + 2.0f * line}, th->accent.primary);
    } else if (over) {
      ctx.dl.addRectFilled(q, lerp(th->surface.background, th->control.fill, 0.55f));
    }
    // Between two tabs that are neither shown nor pointed at.
    if (!t.shown && (i + 1 >= tabs_.size() || !tabs_[i + 1].shown))
      ctx.dl.addVLine(q.x1 - line, q.y0 + 0.25f * q.height(), q.y1 - 0.25f * q.height(), th->surface.divider, line);
    const Rgba col = t.shown ? th->text.primary : th->text.secondary;
    paint::text(ctx, f->body, r, t.name, col, TextAlign::Left, s.px(kPad), s.px(kCross));
    const IRect c = closeRect(i);
    if (t.changed && !over) {
      ctx.dl.addCircleFilled(centre(c), 2.75f * s.factor, col);
    } else if (t.shown || over) {
      const bool on = hover_ == Hit{Part::Close, t.id};
      cross(ctx.dl, centre(c), 3.5f * s.factor, 1.4f * line, on ? th->text.primary : th->text.secondary);
    }
  }
  if (const IRect r = plusRect(); !r.empty()) {
    if (hover_.part == Part::Plus) ctx.dl.addRectFilled(r.toRect(), th->control.fill);
    const Vec2 c = centre(r);
    const float a = 4.0f * s.factor, h = 0.7f * line;
    const Rgba col = hover_.part == Part::Plus ? th->text.primary : th->text.secondary;
    ctx.dl.addRectFilled({c.x - a, c.y - h, c.x + a, c.y + h}, col);
    ctx.dl.addRectFilled({c.x - h, c.y - a, c.x + h, c.y + a}, col);
  }
  if (const IRect r = moreRect(); !r.empty()) {
    if (hover_.part == Part::More) ctx.dl.addRectFilled(r.toRect(), th->control.fill);
    const Vec2 c = centre(r);
    const float a = 3.5f * s.factor;
    ctx.dl.addTriangleFilled({c.x - a, c.y - 0.5f * a}, {c.x + a, c.y - 0.5f * a}, {c.x, c.y + 0.7f * a}, th->text.secondary);
  }
}

bool TabStrip::onPointer(const PointerEvent& e) {
  const Hit h = hitAt(e.pos);
  switch (e.type) {
    case PointerType::Move: setHover(h); return h.part != Part::None;
    case PointerType::Down:
      if (h.part == Part::None) return false;
      if (e.button == PointerButton::Middle) {
        if (h.id != 0) port_.closeTab(h.id);
        return true;
      }
      if (e.button != PointerButton::Left) return false;
      pressed_ = h;
      if (h.part == Part::Tab) port_.showTab(h.id);
      else if (h.part == Part::More) openList();
      return true;
    case PointerType::Up: {  // what cannot be taken back waits for the release over it
      const Hit was = std::exchange(pressed_, {});
      if (e.button != PointerButton::Left || was != h) return was.part != Part::None;
      if (h.part == Part::Close) port_.closeTab(h.id);
      else if (h.part == Part::Plus) port_.newTab();
      return h.part != Part::None;
    }
    case PointerType::Wheel: {
      if (moreRect().empty()) return false;
      const float d = e.wheel.y != 0.0f ? -e.wheel.y : e.wheel.x;
      if (d == 0.0f) return true;
      showShown_ = false;
      first_ = d > 0.0f ? first_ + 1 : first_ - std::min<size_t>(first_, 1);
      places_.scale = 0.0f;
      (void)places();
      setHover(hitAt(e.pos));
      markDirty();
      return true;
    }
    default: return false;
  }
}

void TabStrip::openList() {
  OverlayLayer* layer = OverlayLayer::of(*this);
  if (!layer) return;
  std::vector<MenuItem> items;
  for (const ProjectTabs::Tab& t : tabs_) {
    MenuItem m = MenuItem::item(t.name + (t.changed ? " *" : ""), [port = &port_, id = t.id] { port->showTab(id); });
    m.checked = t.shown;
    m.info = t.dir.empty() ? "Shows this project. It is not saved yet." : "Shows this project: " + t.dir;
    items.push_back(std::move(m));
  }
  OverlayOptions o;
  o.anchor = moreRect();
  o.placement = Placement::Below;
  layer->open(std::make_unique<Menu>(std::move(items), "project-tabs-menu"), std::move(o));
}

void TabStrip::onHoverChanged(bool hovered) {
  if (!hovered) setHover({});
}
void TabStrip::onCaptureLost() { pressed_ = {}; }

Cursor TabStrip::cursorAt(Vec2 pos) const { return hitAt(pos).part != Part::None ? Cursor::Pointer : Widget::cursorAt(pos); }

InfoText TabStrip::info() const {
  if (hover_.part == Part::Plus) return {"New Project", "Opens an empty project in a new tab. Ctrl+N."};
  return {"Open Projects",
          "Click a tab to show that project; playback stops. A dot marks unsaved changes. Close it with its cross or a middle "
          "click. Ctrl+Tab goes to the next one, Ctrl+F4 closes the one shown. Drop a project here to open it."};
}

DropFeedback TabStrip::dragOver(const DragPayload& p, Vec2 /*pos*/, Mods /*mods*/) {
  if (p.kind != DragKind::Files || p.paths.empty()) return {};
  const bool sets = std::all_of(p.paths.begin(), p.paths.end(), [](const std::string& x) { return isAlsPath(x); });
  return {sets || !droppedProjects(p.paths).empty() ? DropEffect::Copy : DropEffect::None};
}

DropEffect TabStrip::drop(const DragPayload& p, Vec2 pos, Mods mods) {
  if (dragOver(p, pos, mods).effect == DropEffect::None) return DropEffect::None;
  if (const std::vector<std::string> dirs = droppedProjects(p.paths); !dirs.empty())
    for (const std::string& d : dirs) port_.openTab(d);
  else
    for (const std::string& a : p.paths) port_.importTab(a);
  return DropEffect::Copy;
}

}  // namespace pq::views::shell
