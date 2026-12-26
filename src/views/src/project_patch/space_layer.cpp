// SS.1: the songs around the open one: where the view is among them, the way to another song, what a hand does there, the glide to new places
// (space_layer.h). What it looks like: space_paint.cpp.

#include "space_layer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <utility>

#include "../common/drag.h"
#include "internal.h"

namespace pq::views::project_patch {

using library::SongArrange;
using library::SongBox;
using library::SongItem;
using library::SongKind;
using library::SongMap;
using Level = ProjectPatchView::Level;
using View = circuit::CircuitCanvas::View;

namespace {

constexpr double kGlideSeconds = 0.32;   // as a flight's (ProjectPatchView::kFlightSeconds) …
constexpr double kShiftSeconds = 0.22;   // … or, with the view held, as any other change of it
constexpr double kFlyLeast = 0.6, kFlyMost = 0.9;  // to another song: longer than anywhere else, because it is read meanwhile
constexpr double kFadeSeconds = 0.12;    // the island over the song that came up in its place
constexpr float kRingRead = 0.6f;        // of the outline: the file's bytes. What follows cannot be measured: it goes on, ever slower
constexpr size_t kMostGliding = 400;     // more in view: it jumps
constexpr size_t kMostListed = 60;       // songs in a menu

double smooth(double t) noexcept { return t * t * (3.0 - 2.0 * t); }

// A view in the units of a ground that lies at `f`, and back.
View onGround(const View& v, const SpaceFrame& f) noexcept { return {(v.x - f.ox) / f.k, (v.y - f.oy) / f.k, v.zoom * f.k}; }
View inWorld(const View& v, const SpaceFrame& f) noexcept { return {f.ox + v.x * f.k, f.oy + v.y * f.k, v.zoom / f.k}; }

std::string parentOf(const std::string& path) {
  const size_t cut = path.find_last_of("\\/");
  return cut == std::string::npos || cut < 3 ? std::string() : path.substr(0, cut);  // (not a drive by itself)
}

}  // namespace

SpaceLayer::SpaceLayer(ProjectPatchView& view, SongSpace& space, ProjectTabs& tabs) : view_(view), space_(space), tabs_(tabs) {
  space_.addListener(this);
  tabs_.addListener(this);
}

SpaceLayer::~SpaceLayer() {
  *alive_ = false;
  if (flight_) tabs_.cancelFlight();
  tabs_.removeListener(this);
  space_.removeListener(this);
}

// ---- which song, and where ------------------------------------------------------------------------------------------

uint32_t SpaceLayer::findOpen() const {
  const std::string& dir = view_.context().projectDir();
  if (dir.empty()) return kNone;
  const uint32_t i = map().find(dir);
  if (i == kNone || !map()[i].here || !map()[i].shown || map()[i].kind != SongKind::Song) return kNone;
  uint32_t top = i;
  while (map()[top].parent != kNone) top = map()[top].parent;
  return top == map().root() ? i : kNone;  // (in the folder chosen now, not in an earlier one)
}

bool SpaceLayer::present() const {
  if (!view_.wholeSong()) return false;
  space_.remember();
  return map().root() != kNone;
}

bool SpaceLayer::out() const { return !view_.levels_.empty() && beyond(view_.levels_.back()); }

uint32_t SpaceLayer::ground() const {
  if (!out()) return kNone;
  const Level& l = view_.levels_.back();
  return l.kind == Level::Kind::Folder ? l.id : map()[l.id].parent;
}

bool SpaceLayer::contains(uint32_t folder, uint32_t i) const {
  while (i != kNone && i != folder) i = map()[i].parent;
  return i != kNone;
}

bool SpaceLayer::refresh() {
  if (!present() || view_.patch().rooted) return false;
  ui::Rect r;
  if (!view_.levelRect(Level{}, r)) return false;
  if (!openAsked_ || openOf_ != map().version()) open_ = findOpen(), openOf_ = map().version(), openAsked_ = true;
  if (const uint64_t v = space_.pictures().version(); v != aspectsOf_) {
    std::vector<float> is(map().items().size());
    for (uint32_t i = 0; i < is.size(); ++i)
      if (const SongPictureHead* h = space_.pictures().head(i)) is[i] = h->aspect();
    if (is != aspects_) aspects_ = std::move(is), stale_ = true;
    aspectsOf_ = v;
  }
  const SpaceRect song{r.x0, r.y0, r.x1, r.y1};
  if (stale_ || geoOf_ != map().version() || geo_.open() != open_ || !(geo_.song() == song)) {
    geo_.make(map(), open_, song, put_, on_, aspects_);
    geoOf_ = map().version(), stale_ = false;
  }
  return !geo_.empty();
}

const SpaceGeo& SpaceLayer::geo() {
  (void)refresh();
  return geo_;
}

std::vector<Level> SpaceLayer::outside() const {
  if (!present()) return {};
  const uint32_t open = openAsked_ && openOf_ == map().version() ? open_ : findOpen();
  std::vector<Level> path;
  if (open == kNone) return {{Level::Kind::Folder, map().root()}};
  for (uint32_t i = map()[open].parent; i != kNone; i = map()[i].parent) path.push_back({Level::Kind::Folder, i});
  std::reverse(path.begin(), path.end());
  return path;
}

std::vector<Level> SpaceLayer::pathTo(const Level& l) const {
  if (!present() || l.id >= map().items().size() || (map()[l.id].kind == SongKind::Folder) != (l.kind == Level::Kind::Folder)) return {};
  std::vector<Level> path{l};
  uint32_t top = l.id;
  for (uint32_t i = l.id; i != kNone; i = map()[i].parent) {
    if (!map()[i].here || !map()[i].shown) return {};
    if (i != l.id) path.push_back({Level::Kind::Folder, i});
    top = i;
  }
  if (top != map().root()) return {};
  std::reverse(path.begin(), path.end());
  if (l.kind == Level::Kind::Away && l.id == findOpen()) path.back() = Level{};
  return path;
}

std::vector<Level> SpaceLayer::levelsIn(const Level& l) const {
  std::vector<Level> out;
  if (l.kind != Level::Kind::Folder || l.id >= map().items().size()) return out;
  const uint32_t open = findOpen();
  for (const uint32_t c : map()[l.id].items)
    if (map()[c].shown) out.push_back(c == open ? Level{} : Level{map()[c].kind == SongKind::Folder ? Level::Kind::Folder : Level::Kind::Away, c});
  return out;
}

std::string SpaceLayer::nameOf(const Level& l) const {
  if (!beyond(l)) return view_.context().projectName();
  return l.id < map().items().size() ? map()[l.id].name : std::string();
}

std::string SpaceLayer::kindOf(const Level& l) const {
  if (!beyond(l)) return "The whole song";
  if (l.id >= map().items().size()) return {};
  const SongItem& it = map()[l.id];
  if (it.kind == SongKind::LiveSet) return "Ableton Live Set";
  if (it.kind == SongKind::Song) return "Song";
  return (l.id == map().root() ? "The songs folder, " : "Folder, ") + (it.songs == 1 ? std::string("1 song") : std::to_string(it.songs) + " songs");
}

bool SpaceLayer::rect(const Level& l, ui::Rect& world) {
  if (!refresh() || l.id >= geo_.size() || geo_.rect(l.id).empty()) return false;
  const SpaceRect& r = geo_.rect(l.id);
  world = {static_cast<float>(r.x0), static_cast<float>(r.y0), static_cast<float>(r.x1), static_cast<float>(r.y1)};
  return true;
}

std::optional<std::vector<Level>> SpaceLayer::read(const View& v, double cx, double cy, std::span<const Level> was) {
  const double song = view_.levelZoom(Level{});
  if (view_.wholeSong() && v.zoom < kLevelLeave * song) space_.look();  // (someone looks out there)
  if (!refresh()) return std::nullopt;
  if (glide_.on || mode_ == Mode::Drag) return std::vector<Level>(was.begin(), was.end());
  std::vector<Level> path{{Level::Kind::Folder, map().root()}};
  double around = view_.levelZoom(path.back());
  for (bool deeper = true; deeper;) {
    deeper = false;
    for (const uint32_t c : map()[path.back().id].items) {
      if (!map()[c].shown || c == open_ || !geo_.rect(c).contains(cx, cy)) continue;
      const Level l{map()[c].kind == SongKind::Folder ? Level::Kind::Folder : Level::Kind::Away, c};
      const double z = view_.levelZoom(l);
      const bool had = std::find(was.begin(), was.end(), l) != was.end();
      if (had ? v.zoom < kLevelLeave * z : v.zoom < kLevelEnter * z || v.zoom < kLevelDeeper * around) continue;
      path.push_back(l);
      around = z;
      deeper = l.kind == Level::Kind::Folder;
      break;
    }
  }
  // In the song one stays, wherever its middle is, until the view is much larger than it, or on another one.
  const bool in = !was.empty() && !beyond(was.back());
  if (path.back().kind != Level::Kind::Away && (in ? v.zoom >= kLevelLeave * song : v.zoom >= kLevelEnter * song && geo_.song().contains(cx, cy))) return std::nullopt;
  return path;
}

double SpaceLayer::zoomFloor() {
  if (!refresh()) return 0.0;
  const ui::IRect r = view_.canvas().rect();
  const SpaceRect all = geo_.all();
  return 0.5 * std::min(r.w / px() / all.w(), r.h / px() / all.h());
}

double SpaceLayer::zoomCap(ui::Vec2 device) const {
  if (!out() || geo_.empty()) return 0.0;
  const auto [x, y] = world(device);
  const uint32_t i = geo_.at(map(), x, y);
  return i == kNone || i == open_ || map()[i].kind == SongKind::Folder ? 0.0 : kSongClosest * view_.levelZoom({Level::Kind::Away, i});
}

bool SpaceLayer::asks() const { return view_.wholeSong() && !present(); }

bool SpaceLayer::goOut() {
  if (!asks()) return false;
  if (space_.folder().empty()) {
    const ui::IRect r = view_.canvas().rect();
    chooseFolder({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.35f * static_cast<float>(r.h)});
    return true;
  }
  wantOut_ = true;
  space_.look(true);
  if (wantOut_) view_.context().setStatus("Reading the songs folder\xE2\x80\xA6");  // (without a worker it is done)
  return true;
}

void SpaceLayer::chooseFolder(ui::Vec2 at) {
  std::vector<ui::MenuItem> items;
  items.push_back(ui::MenuItem::item("Where are your songs?"));
  items.back().enabled = false;
  if (const std::string dir = parentOf(view_.context().projectDir()); !dir.empty()) {
    items.push_back(ui::MenuItem::item(dir, [this, dir] {
      wantOut_ = true;
      space_.setFolder(dir);
    }));
    items.back().info = "The folder this song is in. It is only read: no file is moved or changed.";
  }
  items.push_back(folderItem());
  (void)ui::openContextMenu(view_.canvas(), at, std::move(items));
}

ui::MenuItem SpaceLayer::folderItem() {
  ui::MenuItem m = ui::MenuItem::item("Songs Folder\xE2\x80\xA6", [this] {
    if (FileDialogs* d = view_.context().fileDialogs())
      d->chooseFolder([this, alive = std::weak_ptr<bool>(alive_)](std::string folder) {
        if (folder.empty() || alive.expired()) return;
        wantOut_ = !present() || out();
        space_.setFolder(std::move(folder));
      });
  });
  m.info = "Which folder's songs lie around this one (also in Preferences, Library). It is only read: no file is moved or changed.";
  return m;
}

// ---- the view -------------------------------------------------------------------------------------------------------

double SpaceLayer::px() const { return view_.tree() != nullptr ? static_cast<double>(view_.tree()->scale()) : 1.0; }

std::pair<double, double> SpaceLayer::world(ui::Vec2 device) const {
  const ProjectCanvas& c = view_.canvas();
  const View& v = c.view();
  const double k = 1.0 / (v.zoom * px());
  return {v.x + (static_cast<double>(device.x) - c.rect().x) * k, v.y + (static_cast<double>(device.y) - c.rect().y) * k};
}

void SpaceLayer::setView(const View& v) { view_.canvas().setView(v); }
void SpaceLayer::damage() { view_.canvas().markDirty(); }

SpaceRect SpaceLayer::rectNow(uint32_t i) const {
  const SpaceRect& to = geo_.rect(i);
  if (!glide_.on || i >= glide_.rects.size() || glide_.rects[i].empty() || i == open_) return to;
  return lerp(glide_.rects[i], to, static_cast<double>(glide_.at));
}
SpaceFrame SpaceLayer::frameNow(uint32_t folder) const {
  const SpaceFrame& to = geo_.frame(folder);
  if (!glide_.on || folder >= glide_.frames.size() || !(glide_.frames[folder].k > 0.0)) return to;
  return lerp(glide_.frames[folder], to, static_cast<double>(glide_.at));
}

SpaceLayer::Glide SpaceLayer::standing() {
  Glide g;
  const auto n = static_cast<uint32_t>(geo_.size());
  g.rects.reserve(n), g.frames.reserve(n), g.shapes.reserve(n);
  for (uint32_t i = 0; i < n; ++i) g.rects.push_back(rectNow(i)), g.frames.push_back(frameNow(i)), g.shapes.push_back(geo_.shape(i));
  return g;
}

// geo_ is where everything goes; `was`: how it lay, seen from `before`.
void SpaceLayer::glideTo(Glide was, uint32_t hold, const View& before, bool all) {
  view_.viewAnim_.active = false;
  view_.animTarget_ = {};
  glide_ = {};
  const auto stands = [&](uint32_t f) { return f < was.frames.size() && f < geo_.size() && was.frames[f].k > 0.0 && geo_.frame(f).k > 0.0; };
  if (!stands(hold)) hold = map().root();
  if (!stands(hold)) {  // (the folder the view was in is gone, and so is all that held it)
    if (!view_.goToLevel(view_.levels_.empty() ? Level{} : view_.levels_.front(), false)) home();
    return;
  }
  View same = before;  // of the ground: what `before` showed of it
  held(was.frames[hold], geo_.frame(hold), same.x, same.y, same.zoom);
  View to = same;
  const Level level = view_.levels_.back();
  if (all && !view_.levelView(level, to)) all = false;
  was.on = true;
  was.hold = hold;
  was.from = onGround(same, geo_.frame(hold));
  was.to = onGround(to, geo_.frame(hold));
  if (all) was.level = level;

  // What moves: the more there is of it in view the more a frame costs.
  const ui::IRect r = view_.canvas().rect();
  const SpaceRect seen{same.x, same.y, same.x + r.w / px() / same.zoom, same.y + r.h / px() / same.zoom};
  const double k = geo_.frame(hold).k / was.frames[hold].k;
  const auto moved = [&](const SpaceRect& a, const SpaceRect& b) {  // … over more than a tenth of a pixel
    const double x = geo_.frame(hold).ox + (a.x0 - was.frames[hold].ox) * k, y = geo_.frame(hold).oy + (a.y0 - was.frames[hold].oy) * k;
    return std::fabs(x - b.x0) + std::fabs(y - b.y0) + std::fabs((a.x1 - a.x0) * k - (b.x1 - b.x0)) > 0.1 / same.zoom;
  };
  size_t moving = 0;
  bool any = false;
  for (uint32_t i = 0; i < geo_.size(); ++i) {
    const SpaceRect& b = geo_.rect(i);
    const bool before_ = i < was.rects.size() && !was.rects[i].empty();
    if (b.empty() || (before_ && !moved(was.rects[i], b))) continue;
    any = true;
    if (b.x1 > seen.x0 && b.x0 < seen.x1 && b.y1 > seen.y0 && b.y0 < seen.y1) ++moving;
  }
  const bool flies = all && !(to == same);
  glide_ = std::move(was);
  if ((!any && !flies) || moving > kMostGliding) {
    glide_.at = 1.0f;
    return endGlide(true);
  }
  glide_.at = 0.0f;
  glide_.seconds = flies ? kGlideSeconds : kShiftSeconds;
  damage();
  view_.requestFrame();
}

void SpaceLayer::endGlide(bool there) {
  if (!glide_.on) return;
  const SpaceFrame now = frameNow(glide_.hold), is = geo_.frame(glide_.hold);
  View v = view_.canvas().view();
  if (there) v = inWorld(glide_.to, is);
  else held(now, is, v.x, v.y, v.zoom);  // stopped on the way: the ground stands, the islands on it jump
  const std::optional<Level> level = there ? glide_.level : std::nullopt;
  glide_ = {};
  if (level && view_.levelView(*level, v)) {
    setView(v);
    view_.framed_ = {};
    view_.framed_.level = level;
    view_.framedView_ = view_.canvas().view();
  } else {
    setView(v);
  }
  damage();
}

void SpaceLayer::onFrame(double now) {
  if (glide_.on) {
    if (glide_.start < 0.0) glide_.start = now;
    const double p = std::clamp((now - glide_.start) / glide_.seconds, 0.0, 1.0);
    if (p >= 1.0) {
      endGlide(true);
    } else {
      const double e = smooth(p);
      glide_.at = static_cast<float>(e);
      const ui::IRect r = view_.canvas().rect();
      const double lw = r.w / px(), lh = r.h / px();
      View v;  // on the ground: the middle evenly, the zoom by factors
      const View &a = glide_.from, &b = glide_.to;
      v.zoom = a.zoom * std::pow(b.zoom / a.zoom, e);
      const double cx = a.x + 0.5 * lw / a.zoom, cy = a.y + 0.5 * lh / a.zoom, dx = b.x + 0.5 * lw / b.zoom, dy = b.y + 0.5 * lh / b.zoom;
      v.x = cx + (dx - cx) * e - 0.5 * lw / v.zoom;
      v.y = cy + (dy - cy) * e - 0.5 * lh / v.zoom;
      setView(inWorld(v, frameNow(glide_.hold)));
      damage();
      view_.requestFrame();
    }
  }
  if (std::exchange(again_, false)) damage();
  if (flight_ && flight_->step >= Flight::Step::Flying) wait(now);
  if (arrival_) {
    // The first frame of a tab made just now is its slowest: the island goes only once that one was seen, and in no fewer than four (the next ones of a
    // large song take as long as all of the fade).
    if (++arrival_->frames == 2) arrival_->start = now;
    if (arrival_->start >= 0.0)
      arrival_->much = std::max(static_cast<float>(1.0 - std::clamp((now - arrival_->start) / kFadeSeconds, 0.0, 1.0)), arrival_->much - 0.25f);
    if (arrival_->much > 0.0f) {
      view_.requestFrame();
    } else {
      const bool into = arrival_->into;
      arrival_.reset();
      if (!into) (void)view_.goToLevel(Level{});  // (its own shape is hardly its island's: the last bit to where all of it is in view)
    }
    damage();
  }
  if (arriving_ && !arrival_ && !view_.viewAnim_.active && !(handFrom_ && view_.canvas().zooming())) arriving_.reset();
}

void SpaceLayer::settle() {
  handFrom_.reset();
  endGlide(true);
  dropFlight();
  arrival_.reset();
}

void SpaceLayer::movedByHand() {
  if (!handFrom_ || !view_.canvas().zooming()) handFrom_ = view_.canvas().view().zoom;
  endGlide(false);
  if (!flight_ || !flight_->into) dropFlight();  // SS.7: (one goes on zooming into it: wait() sees whether it is that)
  arrival_.reset();
  wantOut_ = false;
}

double SpaceLayer::closeness(uint32_t item) const { return view_.canvas().view().zoom / std::max(view_.levelZoom({Level::Kind::Away, item}), 1e-12); }

// SS.7: zoomed in by hand, on a song that is seen as a whole and closer: into it, as a click does, but from where the view is. Only when the wheel
// has come to rest: rolling past songs opens none. A Live Set takes a click: it would be imported.
void SpaceLayer::zooming(bool on) {
  if (on && handFrom_ && !arriving_) space_.arriving = arriving_ = std::make_shared<const bool>(true);  // (no plugin is loaded while the wheel turns: the first may take seconds)
  if (!on && !arrival_ && !view_.viewAnim_.active) arriving_.reset();
  if (on) return;
  const std::optional<double> from = std::exchange(handFrom_, std::nullopt);
  const double z = view_.canvas().view().zoom;
  if (!from || z <= *from || flight_ || arrival_ || glide_.on || view_.viewAnim_.active || mode_ != Mode::None || !view_.shown() || !out()) return;
  const Level at = view_.levels_.back();
  if (at.kind != Level::Kind::Away || !refresh() || map()[at.id].kind != SongKind::Song || whyNot(at.id) != nullptr || closeness(at.id) < kInto) return;
  open(at.id, true);
}

void SpaceLayer::hidden() {
  if (looked_) space_.pictures().stop();  // SS.2
  dropFlight();
  arrival_.reset();
  arriving_.reset();
}

void SpaceLayer::rebuilt() {
  if (arrival_) return stand();
  if (!out()) return;
  endGlide(true);
  const uint32_t on = ground();
  const SpaceFrame was = on < geo_.size() ? geo_.frame(on) : SpaceFrame{};
  const bool all = view_.framedNow();
  if (!refresh()) return;
  View v = view_.canvas().view();
  held(was, geo_.frame(on), v.x, v.y, v.zoom);
  if (all) (void)view_.levelView(view_.levels_.back(), v);
  setView(v);
  if (all) view_.framedView_ = view_.canvas().view();
}

void SpaceLayer::replaced() {
  if (out()) view_.levels_.clear(), view_.framed_ = {};
  mode_ = Mode::None;
  item_ = on_ = kNone;
  put_.clear();
  glide_ = {};
  dropFlight();
  if (const doc::Snapshot of = taken_.lock(); of == nullptr || of != view_.context().doc()) arrival_.reset(), cameFor_ = 0.0f;  // (replacedAndBuilt)
  pressed_.reset(), clicked_.reset(), hover_.reset(), tag_.reset();
  sent_ = wantOut_ = false;
  openAsked_ = false;
  stale_ = true;
  fresh_ = space_.going && space_.going->liveSet;
}

// The circuit has the new project now. Opened into the tab that was there, its folder is told before that: the hand-over was made from what is
// gone, and the view is the new project's own again.
void SpaceLayer::replacedAndBuilt() {
  if (const doc::Snapshot of = taken_.lock(); of != nullptr && of == view_.context().doc() && view_.shown()) {
    const std::optional<Arrival> arrival = arrival_;
    (void)view_.goToLevel(Level{}, false);
    arrival_ = arrival;
    stand();
  }
  taken_.reset();
}

// ---- what is heard --------------------------------------------------------------------------------------------------

void SpaceLayer::songSpaceChanged() {
  ViewContext& ctx = view_.context();
  const SongSpace::State state = space_.state();
  if (wantOut_ && state != SongSpace::State::Reading && state != SongSpace::State::Unread) {
    wantOut_ = false;
    if (!present()) {
      ctx.setStatus("The songs folder is not there: " + space_.folder());
    } else {
      stale_ = true;
      if (const std::vector<Level> path = outside(); !path.empty()) (void)view_.goToLevel(path.back());
      return;
    }
  }
  if (!out()) {
    if (view_.shown() && view_.wholeSong()) {  // the path bar's folders
      view_.readLevels();
      damage();
    }
    return;
  }
  if (state == SongSpace::State::Missing && view_.shown()) ctx.setStatus("The songs folder is not connected: its islands stand where they were");
  if (geoOf_ == map().version() && !stale_) {
    view_.showLevels();
    damage();
    return;
  }
  const bool all = std::exchange(dragAll_, false) || view_.framedNow() || (view_.viewAnim_.active && view_.animTarget_.on) || (glide_.on && glide_.level);
  Glide was = standing();
  const uint32_t hold = ground();
  const View before = view_.canvas().view();
  hover_.reset(), tag_.reset();
  stale_ = true;
  // The level the view is on may be gone, or be under another: the innermost on the way to it that is still there.
  std::vector<Level> path;
  for (size_t i = view_.levels_.size(); i-- > 0 && path.empty();) path = pathTo(view_.levels_[i]);
  if (path.empty() || !refresh()) return home();
  view_.levels_ = std::move(path);
  if (!out()) return home();
  glideTo(std::move(was), hold, before, all);
  if (!view_.shown()) endGlide(true);  // (another tab's: it stands when it is looked at again)
  view_.showLevels();
}

void SpaceLayer::projectChanged() {
  openAsked_ = false;
  // Saved into the songs folder just now: it is on the map as soon as that was read again.
  if (const std::string& dir = view_.context().projectDir(); !dir.empty() && present() && findOpen() == kNone) {
    for (std::string up = parentOf(dir); !up.empty(); up = parentOf(up))
      if (sameFolder(up, space_.folder())) {
        space_.look(true);
        break;
      }
  }
  if (view_.shown() && view_.wholeSong()) view_.showLevels();
  projectTabsChanged();
}

// ---- to another song ------------------------------------------------------------------------------------------------

std::optional<Level> SpaceLayer::levelAt(ui::Vec2 device) {
  if (!refresh()) return std::nullopt;
  const auto [x, y] = world(device);
  if (geo_.song().contains(x, y)) return Level{};
  const uint32_t i = geo_.at(map(), x, y);
  if (i == kNone) return std::nullopt;
  if (i == open_) return Level{};
  return Level{map()[i].kind == SongKind::Folder ? Level::Kind::Folder : Level::Kind::Away, i};
}

std::optional<Level> SpaceLayer::toward(const Level& to) const {
  const std::span<const Level> here = view_.levels();
  for (const Level& l : view_.pathTo(to))
    if (std::find(here.begin(), here.end(), l) == here.end()) return l;
  return to;  // around the view, or where it is
}

void SpaceLayer::go(const Level& l) {
  if (l.kind == Level::Kind::Away) return open(l.id);
  (void)view_.goToLevel(l);
}

void SpaceLayer::open(uint32_t item, bool into) {
  if (flight_ && flight_->item == item) return;  // (on the way there: the second of two clicks)
  if (space_.state() == SongSpace::State::Missing) {
    view_.context().setStatus("\"" + map()[item].name + "\" cannot be opened: the songs folder is not connected");
    return;
  }
  dropFlight();
  std::erase_if(broken_, [&](const auto& b) { return b.first == item; });
  flight_ = Flight{.item = item, .serial = ++flights_, .into = into};
  damage();
  view_.canvas().infoChanged();
  const std::weak_ptr<bool> alive = alive_;
  const auto mine = [this, alive, serial = flights_] { return !alive.expired() && flight_ && flight_->serial == serial; };
  tabs_.flyTo({.path = map()[item].key.path,
               .liveSet = map()[item].kind == SongKind::LiveSet,
               .begin = [this, alive, mine] {
                 if (mine()) ask();
                 else if (!alive.expired()) tabs_.cancelFlight();  // (given up before the app came to it)
               },
               .arriving = [this, mine] { return mine() && handOver(); },
               .discards = [this, mine] { return mine() && flight_->discard.lock() == view_.context().doc(); },
               .stopped = [this, mine, item](const std::string& why) {
                 if (mine()) turnBack(item, why);
               }});
}

// SS.4: a song with changes is asked about before the view leaves it; the other one is being read already.
void SpaceLayer::ask() {
  ViewContext& ctx = view_.context();
  ui::OverlayLayer* over = ui::OverlayLayer::of(view_);
  if (over == nullptr || !ctx.asksToLeave()) return depart();
  flight_->step = Flight::Step::Asking;
  card_ = &askLeave(*over, view_.canvas(), {ctx.projectName(), map()[flight_->item].name, ctx.unsavedRecordings()},
                    [this, alive = std::weak_ptr<bool>(alive_), serial = flight_->serial](LeaveChoice c) {
                      if (alive.expired()) return;
                      card_ = nullptr;
                      if (flight_ && flight_->serial == serial) answered(c);
                    });
  damage();
}

void SpaceLayer::answered(LeaveChoice c) {
  ViewContext& ctx = view_.context();
  switch (c) {
    case LeaveChoice::Stay: return dropFlight();
    case LeaveChoice::KeepOpen: return depart();
    case LeaveChoice::Discard: flight_->discard = ctx.doc(); return depart();
    case LeaveChoice::Save: break;
  }
  const auto then = [this, alive = std::weak_ptr<bool>(alive_), serial = flight_->serial](void (SpaceLayer::*next)()) {
    return [=] {
      if (!alive.expired() && flight_ && flight_->serial == serial) (this->*next)();
    };
  };
  ctx.requestSave(then(&SpaceLayer::depart), then(&SpaceLayer::dropFlight));  // (Save As answers later)
}

void SpaceLayer::closeCard() {
  LeaveCard* c = std::exchange(card_, nullptr);
  if (ui::OverlayLayer* over = c != nullptr ? ui::OverlayLayer::of(view_) : nullptr; over != nullptr && over->isOpen(*c)) over->close(*c);
}

void SpaceLayer::depart() {
  if (flight_->into) {  // SS.7: it is there already
    if (!out() || !(view_.levels_.back() == Level{Level::Kind::Away, flight_->item})) return dropFlight();
    flight_->step = Flight::Step::Flying;
    return view_.requestFrame();
  }
  Flight f = *std::exchange(flight_, std::nullopt);  // (being sent somewhere ends any other)
  const View from = view_.canvas().view();
  if (!view_.goToLevel({Level::Kind::Away, f.item})) {
    tabs_.cancelFlight();
    view_.context().setStatus("\"" + map()[f.item].name + "\" is not in the songs folder any more");
    return;
  }
  f.step = Flight::Step::Flying;
  // The further the longer: how many times it doubles or halves in size, and how many widths of the canvas lie between.
  const View& to = view_.viewAnim_.active ? view_.viewAnim_.to : from;
  const double w = view_.canvas().rect().w / px(), far = std::min(from.zoom, to.zoom);
  const double across = std::hypot(from.x + 0.5 * w / from.zoom - to.x - 0.5 * w / to.zoom, from.y - to.y) * far / std::max(w, 1.0);
  f.seconds = std::clamp(kFlyLeast + 0.05 * (std::fabs(std::log2(to.zoom / from.zoom)) + 2.0 * across), kFlyLeast, kFlyMost);
  flight_ = f;
  view_.requestFrame();
}

const std::string* SpaceLayer::whyNot(uint32_t item) const {
  const auto at = std::find_if(broken_.begin(), broken_.end(), [&](const auto& b) { return b.first == item; });
  return at != broken_.end() ? &at->second : nullptr;
}

namespace {
ui::FloatingWindow* windowOf(const ui::Widget& w) {  // nullptr: shown in place
  for (ui::Widget* p = w.parent(); p != nullptr; p = p->parent())
    if (auto* f = dynamic_cast<ui::FloatingWindow*>(p)) return f;
  return nullptr;
}
}  // namespace

// Every frame of the flight, and of the wait at its end.
void SpaceLayer::wait(double now) {
  Flight& f = *flight_;
  if (!out() || !(view_.levels_.back() == Level{Level::Kind::Away, f.item})) return dropFlight();  // (its folder has gone meanwhile)
  if (f.into && closeness(f.item) < 0.99 * kInto) return dropFlight();  // SS.7: back out again
  const ProjectTabs::FlightState s = tabs_.flight();
  if (f.step == Flight::Step::Flying && !glide_.on && !view_.viewAnim_.active) {
    f.step = Flight::Step::There;
    f.since = now;
    damage();  // (its word: this frame is seen before anything is opened)
    if (!s.ready || map()[f.item].kind == SongKind::LiveSet)
      view_.context().setStatus((map()[f.item].kind == SongKind::LiveSet ? "Importing \"" : "Loading \"") + map()[f.item].name + "\"");
    tabs_.land();
  }
  const double waited = f.since >= 0.0 ? now - f.since : 0.0;
  float ring = s.ready ? 1.0f : kRingRead * s.read;
  if (!s.ready && s.read >= 1.0f) ring += (0.96f - kRingRead) * static_cast<float>(1.0 - std::exp(-0.4 * waited));
  const auto seconds = static_cast<uint32_t>(waited);
  if (ring > f.ring + 0.002f || seconds != f.waited) damage();
  f.ring = std::max(f.ring, ring), f.waited = seconds;
  view_.requestFrame();
}

// Its tab is shown next: what that one's circuit is to know (takeOver). false: nobody waits for it.
bool SpaceLayer::handOver() {
  const uint32_t i = flight_->item;
  if (flight_->step != Flight::Step::There || !view_.shown() || !out() || !(view_.levels_.back() == Level{Level::Kind::Away, i}) || !refresh()) {
    flight_.reset();
    return false;
  }
  space_.going = SongSpace::Going{map()[i].key.path, map()[i].kind == SongKind::LiveSet};
  if (const ui::FloatingWindow* w = windowOf(view_)) space_.going->window = w->geometry(), space_.going->filled = w->filled();
  const SpaceRect& r = geo_.rect(i);
  const View& v = view_.canvas().view();
  space_.going->item = i, space_.going->into = flight_->into;
  if (const SongPictureHead* h = pictured(i)) space_.going->canvas = h->canvas;
  space_.going->at = {static_cast<float>((r.x0 - v.x) * v.zoom), static_cast<float>((r.y0 - v.y) * v.zoom), static_cast<float>((r.x1 - v.x) * v.zoom),
                      static_cast<float>((r.y1 - v.y) * v.zoom)};
  sent_ = true;
  (void)space_.afterwards([this, i, alive = std::weak_ptr<bool>(alive_)] {
    if (!alive.expired() && sent_ && space_.going) turnBack(i, {});  // (it is there, but has no circuit that takes it)
  });
  return true;
}

// It does not come: back to its folder. The app has said why in the status line, or this does.
void SpaceLayer::turnBack(uint32_t item, const std::string& why) {
  flight_.reset();
  closeCard();
  sent_ = false;
  space_.going.reset();
  if (!why.empty()) {
    broken_.emplace_back(item, why);
    view_.context().setStatus(why);
  }
  if (out() && view_.levels_.size() > 1 && view_.levels_.back() == Level{Level::Kind::Away, item}) (void)view_.goToLevel(view_.levels_[view_.levels_.size() - 2]);
  damage();
}

void SpaceLayer::dropFlight() {
  if (!flight_) return;
  flight_.reset();
  closeCard();
  tabs_.cancelFlight();
  damage();
  view_.canvas().infoChanged();
}

void SpaceLayer::home() {
  glide_ = {};
  if (!view_.goToLevel(Level{}, false)) view_.levels_.clear();
}

// The project this circuit shows is the one that was asked for, and its tab is up: the circuit is, too.
void SpaceLayer::projectTabsChanged() {
  const ViewContext& ctx = view_.context();
  if (!tabs_.shows(ctx)) return away();
  if (!space_.going) return;
  const SongSpace::Going& g = *space_.going;
  if (g.liveSet ? fresh_ : sameFolder(ctx.projectDir(), g.path)) takeOver();
}

// Another tab is shown: no frame and no timer comes here before this one is again, so nothing may wait for one.
void SpaceLayer::away() {
  handFrom_.reset();
  const bool framed = arrival_ && !arrival_->into;
  arrival_.reset();
  if (framed) (void)view_.goToLevel(Level{}, false);  // (as onFrame ends it)
  arriving_.reset();
  if (!space_.going && std::exchange(looked_, false)) space_.pictures().rest();  // (going: the circuit that takes it over looks at them next)
}

void SpaceLayer::takeOver() {
  fresh_ = false;
  const SongSpace::Going from = *std::exchange(space_.going, std::nullopt);  // (before anything below tells others)
  cameFor_ = from.canvas;
  if (!view_.shown()) view_.setShown(true, false);
  if (ui::FloatingWindow* w = windowOf(view_); w != nullptr && from.window) {
    w->setGeometry(*from.window);
    w->setFilled(from.filled);
    if (view_.tree() != nullptr) view_.tree()->layoutNow();
  }
  if (view_.canvas().rect().empty() && view_.tree() != nullptr) view_.tree()->layoutNow();  // (a tab made just now: nothing has a size yet)
  (void)view_.goToLevel(Level{}, false);
  taken_ = view_.context().doc();
  sent_ = false;  // (opened into this very tab)
  looked_ = true;  // (whoever sent it looked at the pictures; it is this one now that lets go of them)
  flight_.reset();
  if (from.item < map().items().size() && from.at.x1 > from.at.x0) {
    arrival_ = Arrival{.item = from.item, .at = from.at, .into = from.into};
    space_.arriving = arriving_ = std::make_shared<const bool>(true);
    stand();
    view_.requestFrame();
  }
  space_.opened();
}

// The Master fitted into the place its island had, as it is on the map (SpaceGeo): so what lies round it does not move either.
void SpaceLayer::stand() {
  ui::Rect r;
  if (!arrival_) return;
  if (!view_.levelRect(Level{}, r) || !(r.x1 > r.x0) || !(r.y1 > r.y0)) return arrival_.reset();
  view_.reframe_ = false;  // (its window has just got the size of the other tab's: all of it in view again, the next frame, would be another place)
  const ui::Rect& at = arrival_->at;
  View v;
  v.zoom = std::min((at.x1 - at.x0) / static_cast<double>(r.x1 - r.x0), (at.y1 - at.y0) / static_cast<double>(r.y1 - r.y0));
  v.x = 0.5 * (static_cast<double>(r.x0) + r.x1) - 0.5 * (static_cast<double>(at.x0) + at.x1) / v.zoom;
  v.y = 0.5 * (static_cast<double>(r.y0) + r.y1) - 0.5 * (static_cast<double>(at.y0) + at.y1) / v.zoom;
  setView(v);
  damage();
}

float SpaceLayer::laidOutFor() const {
  if (space_.going && (space_.going->liveSet ? fresh_ : sameFolder(view_.context().projectDir(), space_.going->path))) return space_.going->canvas;
  return cameFor_;
}

void SpaceLayer::songPicturesChanged() {
  if (view_.shown() && shade() > 0.0f) damage();
}

void SpaceLayer::songOpened() {
  if (!std::exchange(sent_, false)) return;
  looked_ = false;  // (takeOver)
  flight_.reset();  // (it has arrived)
  home();
}

// ---- the pointer ----------------------------------------------------------------------------------------------------

void SpaceLayer::hover(ui::Vec2 pos) {
  std::optional<Level> tag = levelAt(pos), to = tag ? toward(*tag) : std::nullopt;
  if (to && !view_.levels_.empty() && *to == view_.levels_.back()) to.reset();  // (on its own ground)
  if (tag == tag_ && to == hover_) return;
  tag_ = tag, hover_ = to;
  damage();
  view_.canvas().infoChanged();
}

void SpaceLayer::unhover() {
  if (!tag_ && !hover_) return;
  tag_.reset(), hover_.reset();
  damage();
  view_.canvas().infoChanged();
}

bool SpaceLayer::pointer(const ui::PointerEvent& e) {
  using T = ui::PointerType;
  ProjectCanvas& c = view_.canvas();
  c.hoverStep({});  // (what was lit in the song on the way out)
  if (view_.readout().edge != kNone) {  // … and the cable that was read
    ui::PointerEvent gone = e;
    gone.type = T::Leave;
    (void)c.CircuitCanvas::onPointer(gone);
  }
  switch (e.type) {
    case T::Wheel: {  // (not the canvas's: a face under the pointer, a few pixels high here, is not meant)
      const float step = 48.0f * static_cast<float>(px());
      if (e.mods & ui::mod::kCtrl) c.zoomAt(e.pos, std::pow(1.15, static_cast<double>(e.wheel.y)));
      else if (e.mods & ui::mod::kShift) c.CircuitCanvas::panBy(e.wheel.y * step, 0.0f);
      else c.CircuitCanvas::panBy(-e.wheel.x * step, e.wheel.y * step);
      return true;
    }
    case T::Down: {
      if (e.button == ui::PointerButton::Left && (e.mods & ui::mod::kAlt)) return false;  // the canvas's pan
      if (c.tree() != nullptr) c.tree()->setFocus(&c);
      if (e.button == ui::PointerButton::Right) {
        if (mode_ != Mode::None) return true;
        const Level at = levelAt(e.pos).value_or(Level{Level::Kind::Folder, ground()});
        (void)ui::openContextMenu(c, e.pos, menuOf(at, false));
        return true;
      }
      if (e.button != ui::PointerButton::Left) return true;
      if (const std::optional<Level> all = std::exchange(clicked_, std::nullopt); all && e.clickCount >= 2) {  // the second of two: all the way
        go(*all);
        return true;
      }
      press_ = last_ = e.pos;
      pressed_ = levelAt(e.pos);
      mode_ = Mode::Pressed;
      return true;
    }
    case T::Move: {
      if (mode_ == Mode::None) {
        if (c.panning()) return false;
        hover(e.pos);
        return true;
      }
      if (mode_ == Mode::Pressed) {
        if (!drag::beyondSlop(press_, e.pos, static_cast<float>(px()))) return true;
        mode_ = Mode::Pan;
        // What is pressed, or what it lies in, on the ground of the folder the view is in: that is taken along.
        const uint32_t on = ground();
        uint32_t i = !pressed_ ? kNone : beyond(*pressed_) ? pressed_->id : open_;
        while (i != kNone && map()[i].parent != on) i = map()[i].parent;
        if (i != kNone && i != map().root() && on != kNone) {
          endGlide(true);
          dragAll_ = view_.framedNow() || (view_.viewAnim_.active && view_.animTarget_.on);
          view_.viewAnim_.active = false;
          view_.animTarget_ = {};
          dropFlight();
          mode_ = Mode::Drag;
          item_ = i, on_ = on;
          const auto [x, y] = world(press_);
          const SpaceFrame& f = geo_.frame(on);
          grab_ = {(x - f.ox) / f.k - map()[i].now.x, (y - f.oy) / f.k - map()[i].now.y};
          c.infoChanged();
        }
        unhover();
      }
      if (mode_ == Mode::Drag) dragTo(e.pos);
      else c.CircuitCanvas::panBy(e.pos.x - last_.x, e.pos.y - last_.y);
      last_ = e.pos;
      return true;
    }
    case T::Up: {
      const Mode was = std::exchange(mode_, mode_ == Mode::Drag ? Mode::Drag : Mode::None);
      if (e.button != ui::PointerButton::Left || was == Mode::None) return !c.panning();
      if (was == Mode::Drag) endDrag(true);
      if (was == Mode::Pressed && pressed_) {
        clicked_ = pressed_;
        if (const std::optional<Level> to = toward(*pressed_)) go(*to);
      }
      hover(e.pos);
      return true;
    }
    case T::Leave: unhover(); return false;
    default: return false;
  }
}

void SpaceLayer::dragTo(ui::Vec2 pos) {
  if (geo_.empty() || on_ >= geo_.size()) return;
  const SpaceFrame was = geo_.frame(on_);
  const auto [x, y] = world(pos);
  SongBox b = map()[item_].now;
  b.x = static_cast<float>((x - was.ox) / was.k - grab_.first);
  b.y = static_cast<float>((y - was.oy) / was.k - grab_.second);
  put_.assign(1, {item_, b});
  stale_ = true;
  if (!refresh()) return endDrag(false);
  // The open song (or the folder it is in) is taken along: the world is its own, so it is the ground that moves, and the view with it.
  View v = view_.canvas().view();
  held(was, geo_.frame(on_), v.x, v.y, v.zoom);
  setView(v);
  damage();
}

// The others make room now. (songSpaceChanged glides from where all is drawn: geo_ still has the drag's places.)
void SpaceLayer::endDrag(bool drop) {
  if (mode_ != Mode::Drag) return;
  mode_ = Mode::None;
  const std::vector<SongMap::Put> put = std::exchange(put_, {});
  const uint32_t i = std::exchange(item_, kNone), on = on_;
  stale_ = true;
  view_.canvas().infoChanged();
  if (drop && !put.empty() && space_.move(i, put.front().to.x, put.front().to.y)) return;
  Glide was = standing();  // back to where it was
  const View before = view_.canvas().view();
  if (!refresh()) return home();
  glideTo(std::move(was), on, before, std::exchange(dragAll_, false));
}

void SpaceLayer::cancel() {
  if (mode_ == Mode::Drag) endDrag(false);
  mode_ = Mode::None;
}

ui::Cursor SpaceLayer::cursor() const {
  if (mode_ == Mode::Drag || mode_ == Mode::Pan || view_.canvas().panning() || view_.canvas().altHeld()) return ui::Cursor::Move;
  return hover_ ? ui::Cursor::Pointer : ui::Cursor::Arrow;
}

// ---- keys -----------------------------------------------------------------------------------------------------------

bool SpaceLayer::key(const ui::KeyEvent& e) {
  if (!e.down) return false;
  const ui::Mods m = e.mods & ui::mod::kChordMask;
  const bool ctrl = m == ui::mod::kCtrl, both = m == (ui::mod::kCtrl | ui::mod::kShift);
  if (m == ui::mod::kNone && (e.key == ui::key::kEscape || e.key == ProjectCanvas::kOutKey)) {
    if (mode_ == Mode::Drag) {
      if (e.key == ui::key::kEscape) cancel();
      return true;
    }
    dropFlight();  // (back from the song it was on the way to)
    (void)view_.zoomOut();
    return true;
  }
  if (m == ui::mod::kNone && e.key == 'f') {
    go(Level{});
    return true;
  }
  if ((ctrl && (e.key == 'z' || e.key == 'y')) || (both && e.key == 'z')) {
    if (mode_ == Mode::Drag) return true;
    const bool again = both || e.key == 'y';
    if (!(again ? map().canRedo() : map().canUndo())) {
      view_.context().setStatus(again ? "Nothing to redo among the songs" : "Nothing to undo among the songs (in a song: its own edits)");
      return true;
    }
    if (const std::optional<uint32_t> f = again ? space_.redo() : space_.undo(); f && out() && ground() != *f) {
      endGlide(true);
      (void)view_.goToLevel({Level::Kind::Folder, *f});
    }
    return true;
  }
  // The circuit's own edits of the song, which is not what is looked at. (The app's chords, Ctrl+S, Ctrl+F …, go on to it.)
  const std::string_view edits = ctrl ? "acdegijlruvx" : both ? "dgjux" : "";
  if (e.key < 128 && edits.find(static_cast<char>(e.key)) != std::string_view::npos) return true;
  return m == ui::mod::kNone && (e.key == ui::key::kDelete || e.key == ui::key::kBackspace || e.key == ui::key::kTab);
}

// ---- what it says ---------------------------------------------------------------------------------------------------

ui::InfoText SpaceLayer::info() const {
  if (mode_ == Mode::Drag)
    return {"Put it here", "Released here it stays here on the map; what it lies on makes room. No file is moved. Esc cancels, Ctrl+Z takes it back."};
  if (!tag_) return {"Your songs", "A click on an island goes to it, Q or Esc one layer out, F back into the song. A drag beside the islands moves the view."};
  const std::string name = nameOf(*tag_);
  if (!beyond(*tag_)) return {name, "The song that is open. Click: back into it."};
  const SongItem& it = map()[tag_->id];
  const std::string next = hover_ && !(*hover_ == *tag_) ? "Click: the view goes to " + nameOf(*hover_) + ". Double click: " : "Click: ";
  constexpr const char* kDrag = " A drag puts it elsewhere on the map; no file is moved.";
  if (it.kind == SongKind::Folder) return {name, kindOf(*tag_) + ". " + (hover_ ? next + "all of it in view." : std::string()) + (tag_->id == map().root() ? "" : kDrag)};
  if (flight_ && flight_->item == tag_->id) return {name, "On the way there. Q or Esc goes back; the song that is open plays on until this one is there."};
  if (const std::string* why = whyNot(tag_->id)) return {name, *why + ". " + next + "tries again." + kDrag};
  const std::string day = library::songDay(it.changed);
  return {name, (it.kind == SongKind::LiveSet ? "An Ableton Live Set" : "A song") + (day.empty() ? std::string() : ", last changed on " + day) + ". " + next +
                    (it.kind == SongKind::LiveSet ? "imports it as a new project" : "goes to it, as zooming into it does") + "; the song that is open plays on until then, and asks first if it has changes." + kDrag};
}

namespace {
struct Way {
  SongArrange how;
  const char *name, *says;
};
constexpr std::array<Way, 4> kWays{{{SongArrange::Mine, "My Places", "Every island where you put it, or where it first grew."},
                                    {SongArrange::Name, "By Name", "In rows, A at the top left. My Places brings back what was."},
                                    {SongArrange::Date, "By Date", "In rows by month, the one changed last at the top left. My Places brings back what was."},
                                    {SongArrange::Shuffle, "Shuffle", "Grown anew, differently each time. My Places brings back what was."}}};
}  // namespace

uint32_t SpaceLayer::folderOf(const Level& l) const {
  const uint32_t open = findOpen(), n = static_cast<uint32_t>(map().items().size());
  if (beyond(l) && l.id >= n) return kNone;
  const uint32_t f = l.kind == Level::Kind::Folder ? l.id : l.kind == Level::Kind::Away ? map()[l.id].parent : open != kNone ? map()[open].parent : map().root();
  return f < n ? f : kNone;
}

std::vector<ui::MenuItem> SpaceLayer::arrangeItems(const Level& l) {
  std::vector<ui::MenuItem> items;
  const uint32_t f = folderOf(l);
  if (f == kNone) return items;
  for (const Way& w : kWays) {
    ui::MenuItem& m = items.emplace_back(ui::MenuItem::item(w.name, [this, f, how = w.how] { (void)space_.arrange(f, how); }));
    m.checked = map()[f].arrange == w.how;
    m.info = w.says;
  }
  return items;
}

std::string SpaceLayer::arrangedBy(const Level& l) const {
  const uint32_t f = folderOf(l);
  if (f != kNone && map()[f].arrange != SongArrange::Mine)
    for (const Way& w : kWays)
      if (w.how == map()[f].arrange) return w.name;
  return {};
}

void SpaceLayer::shuffle(const Level& l) {
  if (const uint32_t f = folderOf(l); f != kNone) (void)space_.arrange(f, SongArrange::Shuffle);
}

std::vector<ui::MenuItem> SpaceLayer::menuOf(const Level& l, bool contents) {
  std::vector<ui::MenuItem> items;
  const bool away = l.kind == Level::Kind::Away, song = !beyond(l);
  if (beyond(l) && l.id >= map().items().size()) return items;
  const std::string path = song ? view_.context().projectDir() : map()[l.id].key.path;
  if (!contents) {
    const bool set = away && map()[l.id].kind == SongKind::LiveSet;
    items.push_back(ui::MenuItem::item(set ? "Open as a New Project" : away ? "Open" : "Go There", [this, l] { go(l); }));
    items.back().enabled = !(l == view_.levels_.back()) || !view_.levelFramed(l);
    ui::MenuItem show = ui::MenuItem::item("Show in Explorer", [this, path] {
      if (FileDialogs* d = view_.context().fileDialogs()) d->showInExplorer(path);
    });
    show.enabled = !path.empty();
    items.push_back(std::move(show));
    items.push_back(ui::MenuItem::sep());
  }
  // … and its folder's.
  const uint32_t f = folderOf(l);
  if (f != kNone) {
    const SongItem& it = map()[f];
    items.push_back(ui::MenuItem::sub(contents || l.kind == Level::Kind::Folder ? "Arrange" : "Arrange " + it.name, arrangeItems(l)));
    ui::MenuItem reset = ui::MenuItem::item("Reset Layout", [this, f] { (void)space_.resetLayout(f); });
    reset.enabled = it.arrange == SongArrange::Mine;
    reset.info = "The islands of this folder grow anew: what was put by hand is forgotten (Ctrl+Z brings it back). No file is moved.";
    items.push_back(std::move(reset));
    items.push_back(ui::MenuItem::sep());
  }
  ui::MenuItem sets = ui::MenuItem::item("Show Live Sets", [this] { space_.showLiveSets(!map().liveSets()); });
  sets.checked = map().liveSets();
  sets.info = "Ableton Live Sets as grey islands among the songs. Off, their places are kept.";
  items.push_back(std::move(sets));
  items.push_back(folderItem());
  if (!contents) {
    items.push_back(view_.zoomOutItem());
    return items;
  }
  const std::vector<uint32_t> in = [&] {
    std::vector<uint32_t> shown;
    for (const uint32_t c : map()[f].items)
      if (map()[c].shown) shown.push_back(c);
    return map()[f].arrange == SongArrange::Date ? library::songsByDate(map().items(), shown) : library::songsByName(map().items(), shown);
  }();
  const uint32_t open = findOpen();
  if (!in.empty()) items.push_back(ui::MenuItem::sep());
  for (size_t k = 0; k < std::min(in.size(), kMostListed); ++k) {
    const Level to = in[k] == open ? Level{} : Level{map()[in[k]].kind == SongKind::Folder ? Level::Kind::Folder : Level::Kind::Away, in[k]};
    items.push_back(ui::MenuItem::item(map()[in[k]].name, [this, to] { go(to); }));
    items.back().checked = std::find(view_.levels_.begin(), view_.levels_.end(), to) != view_.levels_.end();
  }
  if (in.size() > kMostListed) {
    items.push_back(ui::MenuItem::item("\xE2\x80\xA6 and " + std::to_string(in.size() - kMostListed) + " more"));
    items.back().enabled = false;
  }
  return items;
}

}  // namespace pq::views::project_patch
