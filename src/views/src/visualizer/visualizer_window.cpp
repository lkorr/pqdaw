#include "visualizer_window.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "../common/paint.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/shell/shell.h"
#include "pq/views/visualizer.h"
#include "response_card.h"

namespace pq::views {

using namespace pq::ui;

namespace visualizer {

// ---- the legend ----------------------------------------------------------------------------------------------------------

namespace {
constexpr float kPadX = 6.0f, kSwatch = 10.0f, kArrow = 12.0f, kGap = 2.0f;
}

Legend::Legend() : Control("legend") {
  setInfo("Sources", "Every track or group by its colour. Click a name to see only that one, click it again for all of them. Double-click a "
                     "group, or click its arrow, to see its tracks one by one; Esc goes back. Pointing at a name lights it in the picture. "
                     "Soloing tracks shows just those; soloing one group shows what is in it.");
}

void Legend::set(std::vector<Item> items, std::string back, doc::TrackId only) {
  if (items == items_ && back == back_ && only == only_) return;
  const bool places = items.size() != items_.size() || back != back_ ||
                      !std::equal(items.begin(), items.end(), items_.begin(), [](const Item& a, const Item& b) { return a.name == b.name && a.group == b.group; });
  items_ = std::move(items);
  back_ = std::move(back);
  only_ = only;
  if (places) {
    placedW_ = -1;
    hover_ = -2;
  }
  markDirty();
}

int32_t Legend::place(int32_t width, std::vector<Place>& out) const {
  const UiTree* t = tree();
  const float s = t != nullptr ? t->scale() : 1.0f;
  auto px = [&](float v) { return static_cast<int32_t>(std::lround(v * s)); };
  const PaintResources* res = t != nullptr ? t->resources() : nullptr;
  auto textW = [&](const std::string& n) {
    return res != nullptr && res->text != nullptr && res->uiFonts != nullptr ? res->text->measure(res->uiFonts->small, n)
                                                                           : px(6.5f * static_cast<float>(n.size()));
  };
  std::vector<int32_t> widths;
  for (const Item& i : items_) widths.push_back(textW(i.name));
  int32_t lines = 1;
  for (const float most : {150.0f, 104.0f, 74.0f, 50.0f, 30.0f}) {
    out.clear();
    lines = 1;
    int32_t x = 0;
    auto put = [&](int32_t w) {
      if (x > 0 && x + w > width) x = 0, ++lines;
      out.push_back({x, (lines - 1) * px(kRowH), w});
      x += w + px(kGap);
    };
    put(back_.empty() ? 0 : px(2.0f * kPadX + kArrow) + std::min(textW(back_), px(most)));
    if (back_.empty()) x = 0;
    for (size_t i = 0; i < items_.size(); ++i)
      put(px(2.0f * kPadX + kSwatch + 5.0f) + std::min(widths[i], px(most)) + (items_[i].group ? px(kArrow) : 0));
    if (lines <= kMaxLines) break;
  }
  return lines;
}

int32_t Legend::heightFor(int32_t width) const {
  std::vector<Place> p;
  return place(width, p) * static_cast<int32_t>(std::lround(kRowH * (tree() != nullptr ? tree()->scale() : 1.0f)));
}

void Legend::ensurePlaced() const {
  if (placedW_ == rect().w) return;
  placedW_ = rect().w;
  (void)place(placedW_, places_);
}

IRect Legend::itemRect(size_t i) const noexcept {
  ensurePlaced();
  const Place& p = places_[i + 1];
  return {rect().x + p.x, rect().y + p.y, p.w, static_cast<int32_t>(std::lround(kRowH * (tree() != nullptr ? tree()->scale() : 1.0f)))};
}

IRect Legend::backRect() const noexcept {
  ensurePlaced();
  const Place& p = places_[0];
  return {rect().x + p.x, rect().y + p.y, p.w, static_cast<int32_t>(std::lround(kRowH * (tree() != nullptr ? tree()->scale() : 1.0f)))};
}

int Legend::hit(Vec2 p) const {
  if (!back_.empty() && backRect().contains(p)) return -1;
  for (size_t i = 0; i < items_.size(); ++i)
    if (itemRect(i).contains(p)) return static_cast<int>(i);
  return -2;
}

void Legend::hover(int i) {
  if (i == hover_) return;
  hover_ = i;
  markDirty();
  if (onHover) onHover(i >= 0 ? items_[static_cast<size_t>(i)].track : doc::TrackId{});
}

void Legend::setLit(doc::TrackId t) {
  if (std::exchange(lit_, t) != t) markDirty();
}

void Legend::onHoverChanged(bool hovered) {
  if (!hovered) hover(-2);
}

Cursor Legend::cursorAt(Vec2 p) const { return hit(p) != -2 ? Cursor::Pointer : Cursor::Arrow; }

bool Legend::onPointer(const PointerEvent& e) {
  if (e.type == PointerType::Move) {
    hover(hit(e.pos));
    return false;
  }
  if (e.type != PointerType::Down || e.button != PointerButton::Left) return false;
  const int i = hit(e.pos);
  if (i == -1) {
    if (onBack) onBack();
  } else if (i >= 0 && onPick) {
    const Item& it = items_[static_cast<size_t>(i)];
    const IRect r = itemRect(static_cast<size_t>(i));
    const float arrow = kArrow + kPadX;
    const bool onArrow = it.group && e.pos.x >= static_cast<float>(r.right()) - arrow * (tree() != nullptr ? tree()->scale() : 1.0f);
    // The second click of a double-click opens a group; on a track it is nothing more than the first one.
    if (e.clickCount == 2 && !it.group) return true;
    onPick(it.track, it.group && (onArrow || e.clickCount == 2));
  }
  return i != -2;
}

void Legend::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  const FontId font = ctx.res.uiFonts != nullptr ? ctx.res.uiFonts->small : kNoFont;
  const auto px = [&](float v) { return ctx.scale.px(v); };
  const float radius = static_cast<float>(px(3.0f));
  auto arrow = [&](float cx, float cy, bool left, Rgba col) {
    const float h = static_cast<float>(px(3.5f)), d = left ? -1.0f : 1.0f;
    ctx.dl.addTriangleFilled({cx - 0.6f * h * d, cy - h}, {cx + 0.8f * h * d, cy}, {cx - 0.6f * h * d, cy + h}, col);
  };
  auto chip = [&](const IRect& r, Rgba fill) {
    if (alphaOf(fill) != 0) ctx.dl.addRoundedRectFilled(paint::inset(r, px(1.0f)).toRect(), radius, fill);
  };
  if (!back_.empty()) {
    const IRect r = backRect();
    chip(r, hover_ == -1 ? th->control.fillHover : th->control.fill);
    arrow(static_cast<float>(r.x + px(kPadX) + px(3.0f)), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h), true, th->text.primary);
    paint::text(ctx, font, r, back_, th->text.primary, TextAlign::Left, px(kPadX + kArrow), px(kPadX) - 1);
  }
  for (size_t i = 0; i < items_.size(); ++i) {
    const Item& it = items_[i];
    const IRect r = itemRect(i);
    const bool hovered = hover_ == static_cast<int>(i) || (lit_.valid() && lit_ == it.track), alone = only_.valid() && only_ == it.track, off = only_.valid() && !alone;
    if (alone || hovered) chip(r, alone ? th->control.fill : withAlpha(th->control.fill, 140));
    // The swatch runs from the colour of the lows to that of the highs.
    const float k = off ? 0.35f : it.sounds ? 1.0f : 0.5f;
    const Rgba lo = setAlpha(packed(rgbOf(rampAt(it.colour, 0.1f))), k), hi = setAlpha(packed(rgbOf(rampAt(it.colour, 0.9f))), k);
    const int32_t h = px(kSwatch), y = r.y + (r.h - h) / 2, x = r.x + px(kPadX);
    ctx.dl.addRectFilledMultiColor(IRect{x, y, h, h}.toRect(), lo, hi, hi, lo);
    const Rgba text = off || !it.sounds ? th->text.disabled : th->text.primary;
    const int32_t right = px(kPadX) - 1 + (it.group ? px(kArrow) : 0);
    paint::text(ctx, font, r, it.name, hovered ? th->text.primary : text, TextAlign::Left, px(kPadX + kSwatch + 5.0f), right);
    if (it.group) arrow(static_cast<float>(r.right() - px(kPadX) - px(4.0f)), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h), false, hovered ? th->text.primary : th->text.secondary);
  }
}

// ---- the window ----------------------------------------------------------------------------------------------------------

VisualizerWindow::VisualizerWindow(ViewContext& ctx, VisualizerPort& port) : FloatingWindow("visualizer", "Visualizer", kMinW, kMinH), ctx_(ctx), port_(port) {
  legend_ = &add<Legend>();
  legend_->onHover = [this](doc::TrackId t) {
    hovered_ = t;
    applySources();
  };
  legend_->onPick = [this](doc::TrackId t, bool open) {
    if (open) pick_.split(t);
    else pick_.toggleOnly(t);
    hovered_ = {};
    refresh();
  };
  legend_->onBack = [this] {
    (void)pick_.back();
    refresh();
  };
  const ViewPrefs& p = ctx.viewPrefs();
  stereoToggle_ = &add<Toggle>("show-stereo", "Stereo Image", ToggleStyle::Accent, p.visualizerStereo);
  printToggle_ = &add<Toggle>("show-spectrogram", "Spectrogram", ToggleStyle::Accent, p.visualizerSpectrogram || !p.visualizerStereo);
  stereoToggle_->setInfo("Stereo Image", "Shows or hides the stereo image: where every track sits between left and right.");
  printToggle_->setInfo("Spectrogram", "Shows or hides the spectrogram of the song.");
  for (Toggle* t : {stereoToggle_, printToggle_}) t->setFocusable(false);
  stereoToggle_->onToggle = [this](bool on) { setShown(View::Stereo, on); };
  printToggle_->onToggle = [this](bool on) { setShown(View::Spectrogram, on); };
  split_ = &add<Splitter>("views", Splitter::Axis::Vertical, p.visualizerSplit);
  split_->setLimits(static_cast<int32_t>(StereoPane::kMinH), kUnbounded, static_cast<int32_t>(PrintPane::kMinH));
  split_->onUserMoved = [this] { remember(); };
  stereo_ = &split_->add<StereoPane>(ctx, port);
  stereo_->setResponse(clamped(p.visualizerResponse));
  stereo_->onAdjust = [this](bool button) {
    if (!openResponse() && button) (void)closeResponse();
  };
  print_ = &split_->add<PrintPane>(ctx, port);
  stereo_->onAway = print_->onAway = [this] { updateLooking(); };
  stereo_->onPointed = print_->onPointed = [this](std::optional<uint32_t> source) {
    doc::TrackId t;
    for (const VisualizerSource& s : port_.sources())
      if (source && s.source == *source) t = s.track;
    legend_->setLit(t);
  };
  readout_ = &add<HighlightReadout>(ctx, port, *stereo_, *print_);  // (the last one: over both)
  readout_->onHover = legend_->onHover;
  readout_->onPick = [this](doc::TrackId t) {
    if (auto* arr = tree() != nullptr ? dynamic_cast<ArrangementView*>(tree()->find("main/body/top/track-area/arrangement")) : nullptr) arr->selectTrack(t, mod::kNone, false);
    else ctx_.setSelectedTrack(t);
    legend_->onPick(t, false);
  };
  applyViews();
  docSub_ = ctx.subscribe([this](const doc::StoreEvent& e) {
    // (Another project's tracks may have the ids of this one's: what was picked means nothing there.)
    if (e.kind != doc::StoreEventKind::Reset && soloed() == solo_) return;
    pick_ = {};  // what is soloed is what the user listens to now: it is shown, whatever was picked here before
    refresh();
  });
  port_.changed = [this] {
    refresh();
    stereo_->printsChanged();
    print_->printsChanged();
    readout_->printsChanged();
  };
}

VisualizerWindow::~VisualizerWindow() { closed(); }

void VisualizerWindow::closed() {
  if (!std::exchange(open_, false)) return;
  port_.changed = nullptr;
  updateLooking();
  docSub_ = {};
}

void VisualizerWindow::updateLooking() {
  const bool on = open_ && (onScreen(*stereo_) || onScreen(*print_));
  if (std::exchange(looking_, on) != on) port_.look(on);
}

// Painted while nobody looks: the application was minimised, and is back (on_screen.h).
void VisualizerWindow::paint(PaintContext& ctx) {
  FloatingWindow::paint(ctx);
  if (open_ && !looking_) requestFrame();
}

void VisualizerWindow::onFrame(double) { updateLooking(); }

bool VisualizerWindow::shown(View v) const noexcept { return v == View::Stereo ? stereo_->visible() : print_->visible(); }

void VisualizerWindow::setShown(View v, bool on) {
  // One of them always stays: hiding the last one shows the other.
  Toggle& self = v == View::Stereo ? *stereoToggle_ : *printToggle_;
  Toggle& other = v == View::Stereo ? *printToggle_ : *stereoToggle_;
  self.setOn(on);
  if (!on) other.setOn(true);
  applyViews();
  remember();
}

void VisualizerWindow::applyViews() {
  stereo_->setVisible(stereoToggle_->on());
  print_->setVisible(printToggle_->on());
  readout_->viewsChanged();
  split_->invalidateArrange();
  invalidateArrange();
}

void VisualizerWindow::remember() {
  ViewPrefs p = ctx_.viewPrefs();
  const Geometry& g = geometry();
  p.visualizerX = g.x, p.visualizerY = g.y, p.visualizerW = g.w, p.visualizerH = g.h;
  p.visualizerSplit = split_->position();
  p.visualizerStereo = stereoToggle_->on();
  p.visualizerSpectrogram = printToggle_->on();
  p.visualizerResponse = stereo_->response();
  ctx_.setViewPrefs(p);
}

bool VisualizerWindow::openResponse() {
  OverlayLayer* layer = OverlayLayer::of(*this);
  if (layer == nullptr || layer->find("response-card") != nullptr) return false;
  const UiScale s = tree()->uiScale();
  const int32_t w = s.px(ResponseCard::kW), gap = s.px(4.0f);
  const IRect &room = layer->rect(), &win = rect(), &image = stereo_->rect();
  IRect at{win.right() + gap, image.y, 0, 0};
  if (at.x + w > room.right()) at.x = win.x - gap - w;
  if (at.x < room.x) at.x = image.right() - gap - w, at.y += gap;
  auto card = std::make_unique<ResponseCard>(stereo_->response());
  card->onChange = [this](const VisualizerResponse& r) {
    stereo_->setResponse(r);
    remember();
  };
  (void)layer->open(std::move(card), ResponseCard::options(at));  // (the window's end is its end: it was opened after it)
  return true;
}

bool VisualizerWindow::closeResponse() {
  OverlayLayer* layer = OverlayLayer::of(*this);
  Widget* card = layer != nullptr ? layer->find("response-card") : nullptr;
  if (card == nullptr) return false;
  layer->close(*card);
  return true;
}

std::vector<doc::TrackId> VisualizerWindow::soloed() const {
  std::vector<doc::TrackId> out;
  auto walk = [&](auto&& self, const std::vector<doc::TrackPtr>& tracks) -> void {
    for (const doc::TrackPtr& t : tracks) {
      if (t->mixer.solo) out.push_back(t->id);
      self(self, t->children);
    }
  };
  const doc::Project& p = *ctx_.doc();
  walk(walk, p.tracks);
  walk(walk, p.returns);
  return out;
}

void VisualizerWindow::refresh() {
  const std::span<const VisualizerSource> all = port_.sources();
  pick_.prune(all);
  solo_ = soloed();
  bool cut = false;
  shown_ = shownSources(all, solo_, pick_, &cut);
  std::vector<SourceColours::Source> tracks;
  for (const uint32_t i : shown_) tracks.push_back({all[i].track, all[i].rgb});
  shownColours_ = colours_.assign(tracks);
  std::vector<Legend::Item> items;
  bool only = false;
  for (size_t i = 0; i < shown_.size(); ++i) {
    const VisualizerSource& s = all[shown_[i]];
    items.push_back({s.track, s.name, shownColours_[i], s.group && hasMembers(all, s.track), s.sounds});
    only = only || s.track == pick_.only();
  }
  if (!only && pick_.only().valid()) pick_.toggleOnly(pick_.only());  // (a return that sounds no more)
  std::string back;
  for (const VisualizerSource& s : all)
    if (s.track == pick_.splitGroup() && pick_.splitGroup().valid()) back = s.name;
  // The highlight's numbers are about everything shown, also while one is looked at alone.
  std::vector<HighlightReadout::Source> measured;
  for (size_t i = 0; i < shown_.size(); ++i) measured.push_back({all[shown_[i]].source, all[shown_[i]].revision, all[shown_[i]].track, all[shown_[i]].name, shownColours_[i]});
  std::string of = back.empty() ? std::string() : "in " + back;
  if (of.empty() && !solo_.empty()) {
    of = "soloed only";
    for (const VisualizerSource& s : all)
      if (solo_.size() == 1 && s.track == solo_.front() && s.group && hasMembers(all, s.track)) of = "in " + s.name;
  }
  readout_->setSources(std::move(measured), pick_.only(), std::move(of), cut);
  legend_->set(std::move(items), std::move(back), pick_.only());
  applySources();
  invalidateArrange();
}

void VisualizerWindow::applySources() {
  const std::span<const VisualizerSource> all = port_.sources();
  // Pointed at a name right after an edit: the list may be a newer one already, `changed` (refresh()) is on its way.
  if (std::any_of(shown_.begin(), shown_.end(), [&](uint32_t i) { return i >= all.size(); })) return;
  const doc::TrackId only = pick_.only();
  bool lit = false;
  for (const uint32_t i : shown_) lit = lit || (hovered_.valid() && all[i].track == hovered_);
  drawn_.clear();
  std::vector<PrintPicture::Source> out;
  for (size_t i = 0; i < shown_.size(); ++i) {
    const VisualizerSource& s = all[shown_[i]];
    if (only.valid() && s.track != only) continue;
    drawn_.push_back(shown_[i]);
    out.push_back({s.source, s.revision, shownColours_[i], lit && !only.valid() && s.track != hovered_});
  }
  stereo_->setSources(out);
  print_->setSources(out);
}

bool VisualizerWindow::onKey(const KeyEvent& e) {
  if (e.down && e.key == key::kEscape && (e.mods & mod::kChordMask) == mod::kNone) {
    if (closeResponse() || readout_->clear()) return true;
    if (pick_.back()) {
      refresh();
      return true;
    }
  }
  return FloatingWindow::onKey(e);
}

InfoText VisualizerWindow::info() const {
  return {"Visualizer", "Shows the sound of every track at once, each in its own colour, so you can see where they get in each other's way. "
                        "It listens only while it is open."};
}

void VisualizerWindow::arrangeBody(LayoutPass& pass, const IRect& b) {
  const int32_t m = pass.px(8.0f), top = pass.px(2.0f), gap = pass.px(4.0f), row = pass.px(Legend::kRowH);
  int32_t right = b.right() - m;
  for (Toggle* t : {printToggle_, stereoToggle_}) {
    const int32_t w = pass.px(88.0f), h = pass.px(18.0f);
    right -= w;
    pass.place(*t, {right, b.y + top + (row - h) / 2, w, h});
    right -= pass.px(3.0f);
  }
  const int32_t x = b.x + m - pass.px(kPadX) / 2, w = std::max(0, right - x), h = legend_->heightFor(w);
  pass.place(*legend_, {x, b.y + top, w, h});
  const int32_t y = b.y + top + h + gap;
  pass.place(*split_, {b.x + 1, y, std::max(0, b.w - 2), std::max(0, b.bottom() - 1 - y)});
  pass.place(*readout_, split_->rect());
  updateLooking();
}

VisualizerWindow* findVisualizer(const Widget& from) noexcept {
  const OverlayLayer* layer = OverlayLayer::of(from);
  return layer != nullptr ? dynamic_cast<VisualizerWindow*>(layer->find("visualizer")) : nullptr;
}

}  // namespace visualizer

bool visualizerOpen(const Widget& from) noexcept { return visualizer::findVisualizer(from) != nullptr; }

void toggleVisualizer(Widget& from, ViewContext& ctx) {
  OverlayLayer* layer = OverlayLayer::of(from);
  UiTree* tree = from.tree();
  if (layer == nullptr || tree == nullptr) return;
  if (visualizer::VisualizerWindow* open = visualizer::findVisualizer(from)) {
    layer->close(*open);
    return;
  }
  VisualizerPort* port = ctx.visualizerPort();
  if (port == nullptr) return;
  auto w = std::make_unique<visualizer::VisualizerWindow>(ctx, *port);
  visualizer::VisualizerWindow* raw = w.get();
  const ViewPrefs& p = ctx.viewPrefs();
  FloatingWindow::Geometry g{p.visualizerX, p.visualizerY, p.visualizerW, p.visualizerH};
  if (g.w <= 0.0f || g.h <= 0.0f) {  // the first time: low over the app, wide, the tracks at the top in view
    const float W = static_cast<float>(layer->rect().w) / tree->scale(), H = static_cast<float>(layer->rect().h) / tree->scale();
    g.w = std::clamp(0.72f * W, visualizer::VisualizerWindow::kMinW, 1400.0f);
    g.h = std::clamp(0.62f * H, visualizer::VisualizerWindow::kMinH, 760.0f);
    g.x = std::max(0.0f, std::floor(0.5f * (W - g.w)));
    g.y = std::max(0.0f, std::floor(H - g.h - 34.0f));
  }
  raw->setGeometry(g);
  raw->onGeometry = [&ctx](FloatingWindow& fw) {
    ViewPrefs q = ctx.viewPrefs();
    const FloatingWindow::Geometry& now = fw.geometry();
    q.visualizerX = now.x, q.visualizerY = now.y, q.visualizerW = now.w, q.visualizerH = now.h;
    ctx.setViewPrefs(q);
  };
  OverlayOptions o = FloatingWindow::floatingOptions(g, tree->scale());
  o.onClosed = [raw] { raw->closed(); };  // (the layer keeps it until the next frame)
  layer->open(std::move(w), std::move(o));
  raw->refresh();
}

void installVisualizer(Shell& shell) {
  ViewContext& ctx = shell.context();
  ctx.setViewAction("view.toggleVisualizer", [&shell, &ctx] { toggleVisualizer(shell.overlay(), ctx); },
                    [&ctx] { return ctx.visualizerPort() != nullptr; });
}

}  // namespace pq::views
