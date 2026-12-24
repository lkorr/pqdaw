#include "visualizer_window.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "../common/paint.h"
#include "../panel/cable_source.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/shell/shell.h"
#include "pq/views/visualizer.h"
#include "eq_brush_tool.h"
#include "eq_lines.h"
#include "eq_shape.h"
#include "pq/document/edit_devices.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "response_card.h"

namespace pq::views {

using namespace pq::ui;

namespace visualizer {

// ---- the legend ----------------------------------------------------------------------------------------------------------

namespace {
constexpr float kPadX = 6.0f, kSwatch = 10.0f, kArrow = 12.0f, kGap = 2.0f;
}

Legend::Legend() : Control("legend") {}  // (its info: VisualizerWindow::addFollow)

InfoText Legend::info() const {
  if (hover_ < 0 || static_cast<size_t>(hover_) >= items_.size() || items_[static_cast<size_t>(hover_)].track != kAddedTrack) return Control::info();
  return {kAddedName,
          "What the effects on the group or the master track put in themselves: a reverb's tail, echoes, the harmonics of a drive. A volume, an EQ or a slow "
          "compressor puts in nothing. Click it to see it alone; it is quiet beside the tracks, so alone it is shown louder, and the picture says by how much, or that "
          "nothing was added. Under long held "
          "notes most of a reverb is missing here: there it only makes the notes themselves louder or quieter."};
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
    if (std::exchange(hover_, -2) >= 0 && onHover) onHover({});  // (another name may be under the pointer now, or none: the next move says)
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
    int32_t x = indent_;
    auto put = [&](int32_t w) {
      if (x > 0 && x + w > width) x = 0, ++lines;
      out.push_back({x, (lines - 1) * px(kRowH), w});
      x += w + px(kGap);
    };
    put(back_.empty() ? 0 : px(2.0f * kPadX + kArrow) + std::min(textW(back_), px(most)));
    if (back_.empty()) x = indent_;
    for (size_t i = 0; i < items_.size(); ++i)
      put(px(2.0f * kPadX + kSwatch + 5.0f) + std::min(widths[i], px(most)) + (items_[i].group ? px(kArrow) : 0));
    if (lines <= kMaxLines) break;
  }
  return lines;
}

void Legend::setIndent(int32_t px) {
  if (std::exchange(indent_, px) != px) placedW_ = -1;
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
  infoChanged();  // (Added has its own)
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
  // The names may be others since the first click of a double-click: the second one is no click on what came under the pointer.
  const doc::TrackId at = i >= 0 ? items_[static_cast<size_t>(i)].track : doc::TrackId{};
  if (e.clickCount >= 2 && (i != -2) && (at != pressed_ || (i == -1) != pressedBack_)) return true;
  pressed_ = at, pressedBack_ = i == -1;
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

namespace {
constexpr const char* kStereoInfo = "Shows or hides the stereo image: where every track sits between left and right.";
constexpr const char* kNoRoom = "There is no room for the stereo image: make the window higher.";
}  // namespace

VisualizerWindow::VisualizerWindow(ViewContext& ctx, VisualizerPort& port) : FloatingWindow("visualizer", "Visualizer", kMinW, kMinH), ctx_(ctx), port_(port) {
  legend_ = &add<Legend>();
  legend_->onHover = [this](doc::TrackId t) {
    hovered_ = t;
    applySources();
  };
  addFollow();
  legend_->onPick = [this](doc::TrackId t, bool open) {
    if (follow_->on() && t != kAddedTrack) return select(!open && !addedOnly_ && pick_.only() == t ? above() : t);
    if (follow_->on() && pick_.only().valid()) select(above());  // (it is of all of them)
    picked();
    if (t == kAddedTrack) {
      if (pick_.only().valid()) pick_.toggleOnly(pick_.only());
      addedOnly_ = !addedOnly_;
      hovered_ = {};
      refresh();
      return;
    }
    addedOnly_ = false;
    if (open) pick_.split(t);
    else pick_.toggleOnly(t);
    hovered_ = {};
    refresh();
  };
  legend_->onBack = [this] {
    if (follow_->on()) return select({});
    picked();
    addedOnly_ = false;
    (void)pick_.back();
    refresh();
  };
  const ViewPrefs& p = ctx.viewPrefs();
  stereoToggle_ = &add<Toggle>("show-stereo", "Stereo Image", ToggleStyle::Accent, p.visualizerStereo);
  printToggle_ = &add<Toggle>("show-spectrogram", "Spectrogram", ToggleStyle::Accent, p.visualizerSpectrogram || !p.visualizerStereo);
  stereoToggle_->setInfo("Stereo Image", kStereoInfo);
  printToggle_->setInfo("Spectrogram", "Shows or hides the spectrogram of the song.");
  for (Toggle* t : {stereoToggle_, printToggle_}) t->setFocusable(false);
  stereoToggle_->onToggle = [this](bool on) { setShown(View::Stereo, on); };
  printToggle_->onToggle = [this](bool on) { setShown(View::Spectrogram, on); };
  addTools();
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
    if (source && after_ && *source == chain_.added) t = kAddedTrack;
    legend_->setLit(t);
  };
  readout_ = &add<HighlightReadout>(ctx, port, *stereo_, *print_);  // (the last one: over both)
  readout_->onHover = legend_->onHover;
  readout_->onPick = [this](doc::TrackId t) {
    if (t == kAddedTrack || follow_->on()) {
      legend_->onPick(t, false);
      return;
    }
    if (auto* arr = tree() != nullptr ? dynamic_cast<ArrangementView*>(tree()->find("main/body/top/track-area/arrangement")) : nullptr) arr->selectTrack(t, mod::kNone, false);
    else ctx_.setSelectedTrack(t);
    if (!showBeside(t)) legend_->onPick(t, false);
  };
  readout_->onEq = [this](doc::TrackId t) {
    if (t == kAddedTrack) legend_->onPick(t, false);  // (it has none)
    else drawOn(t, {});
  };
  readout_->onSolo = [this] { (void)followSolo(); };
  turn().setHighlight(&readout_->tool(HighlightReadout::On::Song));
  turn().setMotion(&bands_);
  turn().setPlaneOn(plane_->on());
  turn().handDb = [this] { return print_->tool() != nullptr ? tools_->settings().strength : 0.0; };
  turn().setMode(ctx.viewPrefs().visualizerTurn, false);
  turn().onMode = [this] {
    applyTurn();
    remember();
  };
  applyTurn();
  applyViews();
  docSub_ = ctx.subscribe([this](const doc::StoreEvent& e) {
    // (Another project's tracks may have the ids of this one's: what was picked means nothing there.)
    if (e.kind != doc::StoreEventKind::Reset && followSolo()) return;
    kept_ = nullptr;
    addedOnly_ = whole_ = false;
    if (e.kind == doc::StoreEventKind::Reset) taken_ = ctx_.selectedTracks();
    pick_ = {};  // what is soloed is what the user listens to now: it is shown, whatever was picked here before (but for what is selected: refresh())
    picked();
    refresh();
  });
  port_.changed = [this] {
    refresh();
    settle();
    stereo_->printsChanged();
    print_->printsChanged();
    readout_->printsChanged();
  };
}

VisualizerWindow::~VisualizerWindow() { closed(); }

void VisualizerWindow::closed() {
  if (!std::exchange(open_, false)) return;
  eqSub_ = {}, handSub_ = {}, selectionSub_ = {};
  turn().onMode = nullptr;
  turn().handDb = nullptr;
  turn().setEdited({});
  turn().setMotion(nullptr);
  print_->setTool(nullptr);
  lines_->setTarget({});
  brush_->setTarget({});
  brush_->finish();
  bands_.follow(BandMotion::kMaster, nullptr);
  if (observing_ != nullptr) observing_->removeObserver(this);
  observing_ = nullptr;
  port_.changed = nullptr;
  updateLooking();
  docSub_ = {};
}

void VisualizerWindow::updateLooking() {
  const bool on = open_ && (placed(*stereo_) || placed(*print_));
  if (std::exchange(looking_, on) == on) return;
  port_.look(on);
  followBands();
}

void VisualizerWindow::onFrame(double now) {
  if (waits_) follow();
  brush_->turn(now);  // (strokes that were let go: some of the work on them; it asks for the next frame as long as there are any)
}

// A press anywhere but on the picture that is being painted on, in the whole application: whatever it does works on a document that
// has all the strokes in it, as a command does (doc::LateEdits; ViewContext's actions). The next stroke does not wait for them.
void VisualizerWindow::onPointerDown(Vec2 at) {
  if (brush_->waiting() == 0) return;
  if (tools_->mode() == PlotMode::EqBrush)
    for (const Widget* w = tree()->hitTest(at); w != nullptr; w = w->parent())
      if (w == print_) return;
  (void)ctx_.settledDoc();
}

bool VisualizerWindow::shown(View v) const noexcept { return v == View::Stereo ? stereo_->visible() : print_->visible(); }

void VisualizerWindow::setShown(View v, bool on) {
  // One of them always stays: hiding the last one shows the other.
  Toggle& self = v == View::Stereo ? *stereoToggle_ : *printToggle_;
  Toggle& other = v == View::Stereo ? *printToggle_ : *stereoToggle_;
  self.setOn(on);
  if (!on) other.setOn(true);
  applyViews();
  remember();
  if (v != View::Stereo || !on || tree() == nullptr) return;
  tree()->layoutNow();
  if (!stereo_->visible()) ctx_.setStatus(kNoRoom);
}

void VisualizerWindow::applyViews() {
  stereo_->setVisible(stereoToggle_->on());
  print_->setVisible(printToggle_->on());
  tools_->setVisible(printToggle_->on());
  readout_->viewsChanged();
  for (Toggle* t : {marks_, plane_, turns_[0], turns_[1], turns_[2]}) t->setVisible(printToggle_->on());
  marksMenu_->setVisible(printToggle_->on());
  for (Toggle* t : sounds_) t->setVisible(printToggle_->on());
  sounds_[static_cast<size_t>(Sound::Marks)]->setVisible(printToggle_->on() && summing_);
  split_->invalidateArrange();
  invalidateArrange();
}

// ---- the EQ (VS.4) ---------------------------------------------------------------------------------------------------------

void VisualizerWindow::addTools() {
  tools_ = &add<ToolStrip>();
  PaintSettings last;  // (the tool in hand is not remembered: a window opens finding)
  last.strength = static_cast<double>(ctx_.viewPrefs().visualizerLineDb), last.width = static_cast<double>(ctx_.viewPrefs().visualizerLineWidth);
  tools_->setSettings(last);
  lines_ = std::make_unique<EqLines>(ctx_, *tools_);
  lines_->onEq = [this](doc::DeviceId) {
    choose(lines_->target());
    applyTool();
  };
  brush_ = std::make_unique<EqBrushTool>(ctx_, *tools_);
  brush_->turnWanted = [this] {
    requestFrame();
    if (observing_ == nullptr && tree() != nullptr) (observing_ = tree())->addObserver(this);
  };
  brush_->onEq = [this](const doc::PaintTarget& t) {
    choose(t);
    applyTool();
  };
  lines_->thresholdAt = [this](double hz, double q, uint32_t type, double gainDb) -> std::optional<double> {
    const std::optional<Loudness> loud = loudAt(target(), {dsp::bandHears(type), hz, q, {}}, 0.0, 1e15);
    return loud ? std::optional(thresholdFor(*loud, gainDb, doc::kBandRatio)) : std::nullopt;
  };
  lines_->nowDb = [this](doc::DeviceId band) { return bands_.now(band); };
  brush_->thresholdsFor = [this](const doc::PaintTarget& at, const doc::BrushFit& fit) {
    std::vector<double> out;
    // (measured in a print of its own, or in those of a group's members, which are before its Track Delay)
    const LaneTime time = at.track != target().track || on_.what == PaintedOn::What::One ? timeOf(at.track) : LaneTime{};
    for (const doc::BrushTrack& t : fit.tracks) {
      double most = 0.0;
      for (const doc::Breakpoint& g : t.gain) most = std::max(most, std::fabs(doc::paintUnits(doc::BandRole::Gain, static_cast<double>(g.value))));
      LevelBand band;
      band.at = [&t, &time](double heard) {
        const double tick = time.lane(heard);
        return std::pair{doc::paintUnits(doc::BandRole::Frequency, static_cast<double>(evalAutomation(std::span<const doc::Breakpoint>(t.frequency), tick))),
                         doc::paintUnits(doc::BandRole::Q, static_cast<double>(evalAutomation(std::span<const doc::Breakpoint>(t.q), tick)))};
      };
      const std::optional<Loudness> loud = loudAt(at, band, time.heard(static_cast<double>(fit.from)), time.heard(static_cast<double>(fit.to)));
      out.push_back(loud ? thresholdFor(*loud, most, doc::kBandRatio) : doc::kBandThresholdDb);
    }
    return out;
  };
  tools_->setDynamicOffered(true);
  tools_->onListensTo = [this](Vec2 at) { openSourceMenu(at); };
  tools_->onMode = [this](PlotMode m) {
    if (m == PlotMode::EqLine) put_ = PlotMode::Find;  // (another one instead of the brush that Front put away)
    invalidateArrange();  // (the strip's height)
    applyTool();
    if (m == PlotMode::EqLine) lines_->select(lines_->selected());  // (taken in the turned view while the strip was the brush's)
    if (m != PlotMode::Find && tools_->mode() == m && turn().mode() == TurnMode::Turned)
      ctx_.setStatus(m == PlotMode::EqLine ? "EQ Line: the left button draws on the land, the right one turns it." : "EQ Brush: the left button raises or lowers the land, the right one turns it.");
  };
  tools_->onEq = [this](Vec2 at) { openEqMenu(at); };
  constexpr const char* kTurns[3][3] = {
      {"flat", "Flat", "The spectrogram from above: time runs to the right, pitch upwards. The view to paint in exactly. Drag with the "
       "middle button to move it, with the right one to turn it."},
      {"turned", "3D",
       "The spectrogram as a landscape: its front edge is what sounds now, what came before runs away from it. Drag "
       "with the right button to turn it, from Flat and Front as well, with the middle one to move it, and zoom with the wheel; press 3D again for this view of "
       "it. With EQ Line or EQ Brush in hand the left button raises and lowers the land."},
      {"front", "Front", "The spectrum of what sounds now, from the front, with the EQ over it as its own panel shows it: drag its bands. The right button turns it, "
       "the middle one moves it, the wheel zooms."}};
  for (size_t i = 0; i < 3; ++i) {
    turns_[i] = &add<Toggle>(kTurns[i][0], kTurns[i][1], ToggleStyle::Accent, i == 0);
    turns_[i]->setInfo(kTurns[i][1], kTurns[i][2]);
    turns_[i]->setFocusable(false);
    turns_[i]->onToggle = [this, i](bool) {
      turn().setMode(static_cast<TurnMode>(i));
      applyTurn();  // (the one that is on stays on)
    };
  }
  addSounds();
  marks_ = &add<Toggle>("marks", "Marks", ToggleStyle::Accent, ctx_.viewPrefs().visualizerMarks != MarkLook::Off);
  marks_->setInfo("Marks",
                  "Shows where the EQ acts: every EQ line and brush stroke leaves a mark in the spectrogram, however it is turned, blue for a cut and amber "
                  "for a boost. A dynamic one is hatched and fills up as far as it works. The arrow beside it has other looks.");
  marks_->setFocusable(false);
  marks_->onToggle = [this](bool) {
    applyTool();
    remember();
  };
  look_ = ctx_.viewPrefs().visualizerMarks != MarkLook::Off ? ctx_.viewPrefs().visualizerMarks : ctx_.viewPrefs().visualizerMarkLook;
  marksMenu_ = &add<EqChip>("marks-look", "Marks");
  marksMenu_->set({{}, "How the marks of the EQ lines and strokes look: as a cloud, with an outline, or as lines of equal gain.", false, true});
  marksMenu_->onOpen = [this](Vec2 at) { openMarksMenu(at); };
  plane_ = &add<Toggle>("eq-plane", "EQ Plane", ToggleStyle::Accent, ctx_.viewPrefs().visualizerPlane);
  plane_->setFocusable(false);
  plane_->onToggle = [this](bool on) {
    turn().setPlaneOn(on);
    remember();
  };
  tools_->onSettings = [this](ToolStrip::Phase p) {
    if (turn().on()) turn().markDirty();
    // Let go: whichever has the document's gesture ends it, also if the tool was put away under the hand (the track was frozen).
    const bool over = p == ToolStrip::Phase::End || p == ToolStrip::Phase::Cancel;
    if (over || tools_->mode() == PlotMode::EqLine) lines_->settingsTurned(p);
    if (over || tools_->mode() == PlotMode::EqBrush) brush_->settingsTurned(p);
    if (p != ToolStrip::Phase::End) return;
    remember();
    // Turned with the mouse: the keys are the spectrogram's again (Delete takes the selected line away; in the control it
    // would set its default). A click alone leaves them with the control, to type a value.
    if (const Widget* c = tree() != nullptr ? tree()->captured() : nullptr; c != nullptr && c->parent() == tools_) tree()->setFocus(print_);
  };
  eqSub_ = ctx_.subscribe([this](const doc::StoreEvent& e) {
    if (e.kind == doc::StoreEventKind::Reset) chosen_.clear(), bands_.clear();
    lines_->documentChanged();
    brush_->documentChanged();
    applyTool();  // (frozen, a first instrument, another EQ at the end)
    if (eqsMoved()) applySources();
  });
  handSub_ = ctx_.observe([this](uint32_t bits) {
    if ((bits & view_change::kAutomation) != 0 && eqsMoved()) applySources();
  });
}

// ---- which sound (VS.12) ---------------------------------------------------------------------------------------------------

namespace {
constexpr const char* kSummedInfo =
    "Shows everything as the one sound it is together, as loud as it really is: what two tracks take from each other is not there. The colour is a blend "
    "of the tracks', by how much each one puts into it; grey is sound of none of them, such as a track that is not shown or was changed since.";
constexpr const char* kAfterInfo =
    "Shows the sound behind the effects and the volume of the group, or of the master track at the top level, instead of in front of them. \"Added\" among the "
    "names is what the effects put in themselves, such as a reverb's tail. What leaves them is only listened to while this is on: play the song for it.";
constexpr const char* kEstimateInfo =
    " \xE2\x89\x88 The effects only ever hear the tracks together, so how loud one track is behind them is an estimate: its own sound, times what they do to all of them. "
    "Summed shows the real sound.";
constexpr const char* kMarksInfo =
    "Hatches the places where tracks cancel each other out: clearly more goes in than is left in the sum. It compares them in front of the effects, so an effect, "
    "a volume or a muted track is never taken for it.";
}  // namespace

void VisualizerWindow::addSounds() {
  const ViewPrefs& p = ctx_.viewPrefs();
  const bool on[3] = {p.visualizerSummed, p.visualizerAfter, p.visualizerCancelled};
  constexpr const char* kNames[3][2] = {{"summed", "Summed"}, {"after", "After"}, {"cancelled", "\xC3\x98"}};
  for (size_t i = 0; i < 3; ++i) {
    sounds_[i] = &add<Toggle>(kNames[i][0], kNames[i][1], ToggleStyle::Accent, on[i]);
    sounds_[i]->setFocusable(false);
    sounds_[i]->onToggle = [this, i](bool to) { setSound(static_cast<Sound>(i), to); };
  }
  sounds_[static_cast<size_t>(Sound::Marks)]->setInfo("Cancelled", kMarksInfo);
}

void VisualizerWindow::setSound(Sound s, bool on) {
  sounds_[static_cast<size_t>(s)]->setOn(on);
  refresh();
  remember();
}

bool VisualizerWindow::goesIn(const VisualizerSource& s) const noexcept {
  return !container_.valid() || std::find(chain_.members.begin(), chain_.members.end(), s.source) != chain_.members.end();
}

void VisualizerWindow::readChain() {
  Toggle &summed = soundToggle(Sound::Summed), &after = soundToggle(Sound::After);
  const std::span<const VisualizerSource> all = port_.sources();
  const PaintedOn on = paintedOn(all, shown_, master_);
  // The group they are all in; at the top level the master.
  doc::TrackId into;
  std::string noSum, noAfter;
  if (shown_.empty()) noSum = noAfter = "There is no track to show.";
  else {
    into = all[shown_[0]].parent;
    if (std::any_of(shown_.begin(), shown_.end(), [&](uint32_t i) { return all[i].parent != into; })) {
      noAfter = "These tracks are in different groups, so they go through no effects together. Show the tracks of one group, or all of them.";
      into = {};
    } else if (!into.valid() && ctx_.doc()->master) into = ctx_.doc()->master->id;
    if (on.what == PaintedOn::What::Nothing)
      noSum = "These tracks are no whole group: their sum on its own is not in the song, so it is not analysed. Show the tracks of one group, or all of them.";
    else if (on.what == PaintedOn::What::One || pick_.only().valid() || addedOnly_) noSum = "Only one sound is shown: it is its own sum.";
  }
  const bool wantsSum = summed.on() && noSum.empty(), wantsAfter = after.on() && noAfter.empty();
  container_ = {};
  // The sum of what is shown is recorded whether Summed is on or not: who presses it after playing the song has it. What leaves the
  // chain only while After is on.
  port_.shows(into, after.on());
  const VisualizerChain* c = into.valid() ? port_.chain(into, wantsAfter) : nullptr;
  if (wantsSum || wantsAfter) {
    const bool there = c != nullptr && std::any_of(shown_.begin(), shown_.end(), [&](uint32_t i) { return std::find(c->members.begin(), c->members.end(), all[i].source) != c->members.end(); });
    if (there) chain_ = *c, container_ = into;
    else {
      const std::string none = std::string("None of these tracks goes into ") + (into == ctx_.doc()->master->id ? "the master track." : "its group.");
      if (wantsSum) noSum = none;
      if (wantsAfter) noAfter = none;
    }
  }
  summing_ = wantsSum && container_.valid(), after_ = wantsAfter && container_.valid();
  if (!after_ && std::exchange(addedOnly_, false)) return readChain();  // (it is not one sound any more: there may be a sum)
  summed.setEnabled(noSum.empty());
  summed.setInfo("Summed", noSum.empty() ? kSummedInfo : noSum);
  after.setEnabled(noAfter.empty());
  after.setText(summing_ ? "After" : "\xE2\x89\x88 After");
  after.setInfo("After", noAfter.empty() ? std::string(kAfterInfo) + (summing_ ? "" : kEstimateInfo) : noAfter);
  soundToggle(Sound::Marks).setVisible(printToggle_->on() && summing_);
}

doc::PaintTarget VisualizerWindow::target() const {
  const doc::TrackId track = on_.what == PaintedOn::What::Master ? (ctx_.doc()->master ? ctx_.doc()->master->id : doc::TrackId{}) : on_.track;
  for (const doc::PaintTarget& t : chosen_)
    if (t.track == track) return t;
  return {track};
}

void VisualizerWindow::choose(const doc::PaintTarget& t) {
  std::erase_if(chosen_, [&](const doc::PaintTarget& c) { return c.track == t.track; });
  chosen_.push_back(t);
}

void VisualizerWindow::applyTurn() {
  for (size_t i = 0; i < 3; ++i) turns_[i]->setOn(static_cast<size_t>(turn().mode()) == i);
  const bool front = turn().mode() == TurnMode::Front;
  plane_->setEnabled(turn().mode() == TurnMode::Turned);
  plane_->setInfo("EQ Plane", turn().mode() == TurnMode::Flat ? "Seen from above there is no height to show the EQ in. Press 3D for its plane over the land."
                              : front                         ? "Seen from the front the plane is the EQ's curve itself. Press 3D to see it run back through the song."
                                                              : "Shows the EQ over the land: a hill where it boosts, a dent where it cuts, as deep as its dB, over the sound it acts on. Its front "
                                                                "edge is the EQ's curve: drag its bands there. It is away while the EQ does nothing in the whole song.");
  if (front && tools_->mode() == PlotMode::EqBrush) put_ = PlotMode::EqBrush;
  applyTool();
  if (front || put_ == PlotMode::Find) return;
  put_ = PlotMode::Find;
  if (turn().turnedByLeft()) return;  // (taken out of Front by hand: the same drag once more would paint)
  if (tools_->mode() == PlotMode::Find) tools_->setMode(PlotMode::EqBrush);  // (back in hand, if it can be and no other one was taken)
}

uint32_t VisualizerWindow::numberOf(doc::TrackId track) const noexcept {
  for (const VisualizerSource& s : port_.sources())
    if (s.track == track) return s.source;
  return BandMotion::kMaster;
}

void VisualizerWindow::applyTool() {
  const doc::PaintTarget t = target();
  const std::string refusal = t.track.valid() ? doc::paintRefusal(*ctx_.doc(), t) : on_.refusal;
  tools_->setEq(eqText(t, refusal));
  followBands();
  const bool turned = turn().mode() != TurnMode::Flat;
  tools_->setRefusal(refusal);
  tools_->setRefusal(PlotMode::EqBrush, turn().mode() == TurnMode::Front ? "Seen from the front there is no time to paint in. Press 3D or Flat for the brush; EQ Line works here too." : "");
  if (refusal.empty() && !keepTool_) refused_ = PlotMode::Find;  // (it could be taken again, and was not)
  tools_->setHint(turned ? "Here the left button works on the land, the right one turns it, the middle one, or Shift and the right one, moves it, and the wheel zooms." : "");
  const bool line = tools_->mode() == PlotMode::EqLine, brush = tools_->mode() == PlotMode::EqBrush;
  lines_->setTarget(line || turned ? t : doc::PaintTarget{});
  brush_->setTarget(brush ? t : doc::PaintTarget{});
  const LaneTime time = drawnTime();
  brush_->setTime(time);
  const std::optional<doc::PaintEq> eq = t.track.valid() ? doc::paintEq(*ctx_.doc(), t) : std::nullopt;
  if (line || brush) {
    const bool there = eq && std::any_of(eq->bands.begin(), eq->bands.end(), [](const doc::PaintBand& b) { return b.dynamic; });
    tools_->setDynamicThere(there, std::exchange(roomOf_, t.track) != t.track);
  }
  // Whose dynamic bands, and whether they come after what was printed: the EQ of the one source that is shown is in its print.
  // (After: a group's and the master's are in theirs too.)
  turn().setEdited(turned ? TurnView::Edited{t.track.valid() ? lines_.get() : nullptr, numberOf(t.track), on_.what != PaintedOn::What::One && !after_, time} : TurnView::Edited{});
  print_->setMarks(marks_->on() ? look_ : MarkLook::Off, eq ? eq->id : doc::DeviceId{});
  PlotTool* tool = line ? static_cast<PlotTool*>(lines_.get()) : brush ? brush_.get() : nullptr;
  if (tool != nullptr) tool->previewChanged = [this] { applySources(); };
  print_->setTool(tool);
  if (turn().on()) turn().markDirty();  // (the plane has room for what it does)
}

namespace {
std::string blockName(const doc::Project& p, doc::DeviceId id, const char* none) {
  const doc::Device* d = doc::findDevice(p, id).device;
  return d == nullptr || d->name.empty() ? std::string(none) : d->name;
}
std::string trackName(const doc::Project& p, doc::TrackId t) {
  if (p.master && p.master->id == t) return "Master";
  const doc::Track* at = doc::findTrackPtr(p, t);
  return at != nullptr ? at->name : std::string();
}
// Where in the chain, for a sentence and for the menu.
std::string placeOf(const doc::Project& p, const doc::PaintEq& e) {
  if (e.nested) return "in " + blockName(p, doc::findDevice(p, e.id).device->group, "a group");
  return e.next.valid() ? "before " + blockName(p, e.next, "another device") : "at the end";
}
const char* whyNot(doc::EqForm f) {
  return f == doc::EqForm::Split ? "It works on left and right, or mid and side, apart: set it to Stereo to draw on it."
                                 : "It was rebuilt inside: its bands are not one after the other any more.";
}
}  // namespace

// What the strip says of the EQ. `refusal`: why it cannot be drawn on.
std::optional<EqChip::Text> VisualizerWindow::eqText(const doc::PaintTarget& t, const std::string& refusal) const {
  if (!t.track.valid()) return std::nullopt;
  const doc::Project& p = *ctx_.doc();
  const std::string of = trackName(p, t.track);
  const std::optional<doc::PaintEq> e = doc::paintEq(p, t);
  EqChip::Text out;
  if (!e) {
    out.name = "New EQ \xC2\xB7 " + of;
    out.info = refusal.empty() ? "What you draw makes a new EQ on " + of + ". Click to pick one that is there." : refusal;
    return out;
  }
  out.live = e->active;
  out.name = blockName(p, e->id, "EQ") + " \xC2\xB7 " + of + (e->active ? "" : " (off)");
  out.info = "The EQ that is drawn on: " + placeOf(p, *e) + (e->nested ? " on " : e->next.valid() ? " on " : " of ") + of + ". Click to pick another one, or to make a new one.";
  if (!refusal.empty()) out.info += " " + refusal;
  if (!e->active) out.info += " It is switched off: nothing of it is heard.";
  if (e->form != doc::EqForm::Plain) return out;
  const bool container = on_.what != PaintedOn::What::One && !after_;  // (what it does is in no print)
  if (e->place == doc::EqPlace::Beside)
    out.info += container ? " Only a part of the sound goes through it, so the picture does not show what it does." : " Only a part of the sound goes through it, so the picture shows an edit only once it is played.";
  else if (e->place == doc::EqPlace::Under)
    out.info += container ? " \xE2\x89\x88 What comes after it answers to its sound, and that is not in the picture."
                          : " \xE2\x89\x88 What comes after it answers to its sound, so the picture of an edit is an estimate until it is played.";
  const bool dynamic = std::any_of(e->bands.begin(), e->bands.end(), [](const doc::PaintBand& b) { return b.active && b.dynamic; });
  if (dynamic) out.info += container ? " \xE2\x89\x88 Its dynamic bands answer to the sound: what they do is not in the levels of the flat picture. Marks, 3D and Front show it." : " \xE2\x89\x88 Its dynamic bands answer to the sound: the picture shows what they do once it is played.";
  if (!e->outputKnown || !e->mixKnown || std::any_of(e->bands.begin(), e->bands.end(), [](const doc::PaintBand& b) { return b.active && b.moved; }))
    out.info += " A cable or automation moves a part of it: the picture leaves that part out.";
  out.estimate = !e->exact() || !e->told();
  return out;
}

void VisualizerWindow::openEqMenu(Vec2 at) {
  const doc::PaintTarget now = target();
  if (!now.track.valid()) return;
  const doc::Snapshot p = ctx_.doc();
  const doc::DeviceId current = doc::paintEqOf(*p, now);
  std::vector<MenuItem> items;
  const auto pick = [this](const doc::PaintTarget& t) {
    choose(t);
    applyTool();
    if (tools_->mode() == PlotMode::Find) tools_->setMode(PlotMode::EqLine);
  };
  bool off = false;
  for (const doc::PaintEq& e : doc::paintEqs(*p, now.track)) {
    MenuItem i = MenuItem::item(blockName(*p, e.id, "EQ") + (e.active ? "" : " (off)"), [pick, to = doc::PaintTarget{now.track, e.id}] { pick(to); }, placeOf(*p, e));
    i.checked = e.id == current;
    i.enabled = e.form == doc::EqForm::Plain;
    i.info = i.enabled ? "Draw on this one." : whyNot(e.form);
    off = off || (i.checked && !e.active);
    items.push_back(std::move(i));
  }
  if (off)
    items.push_back(MenuItem::item("Switch On", [this, current] {
      if (const Status st = ctx_.store().dispatch(doc::SetDeviceActive{current, true}); !st.ok()) ctx_.setStatus(st.error().message);
    }));
  if (!items.empty()) items.push_back(MenuItem::sep());
  MenuItem fresh = MenuItem::item("New EQ at the end", [pick, to = doc::PaintTarget{now.track, {}, true}] { pick(to); });
  fresh.checked = !current.valid();
  fresh.enabled = doc::paintRefusal(*p, doc::PaintTarget{now.track, {}, true}).empty();
  fresh.info = "It is made with the first line, after everything else on the track; on the master before a limiter that ends it.";
  items.push_back(std::move(fresh));
  (void)openContextMenu(*this, at, std::move(items));
}

// ---- dynamic bands (VS.11) -------------------------------------------------------------------------------------------------

void VisualizerWindow::followBands() {
  const doc::PaintTarget t = target();
  const std::optional<doc::PaintEq> eq = open_ && looking_ && t.track.valid() ? doc::paintEq(*ctx_.doc(), t) : std::nullopt;
  bands_.follow(numberOf(t.track), eq ? &*eq : nullptr, timeOf(t.track));
  if (bands_.following() && bandTimer_ == 0) bandTimer_ = requestReadoutTimer();
}

void VisualizerWindow::onTimer(uint32_t id) {
  if (id != bandTimer_) return FloatingWindow::onTimer(id);
  bandTimer_ = 0;
  if (!bands_.following()) return;
  if (bands_.poll()) {
    lines_->moved(), turn().wake();
    if (!ctx_.playing()) print_->printsChanged();  // (their marks, up to where it stopped; while it plays the picture looks by itself)
  }
  bandTimer_ = requestReadoutTimer();
}

// How loud the sound is to a band there, where the EQ of `t` hears it (band_level.h): of what is drawn. A stroke that lands when
// something else is shown: of its own track's print. Nothing: there is none (the master's, a group's without one).
std::optional<Loudness> VisualizerWindow::loudAt(const doc::PaintTarget& t, const LevelBand& band, double from, double to) const {
  const bool shown = t.track == target().track;
  if (shown && on_.what != PaintedOn::What::One) return loudUnder(port_.prints(), levels_, band, from, to, ctx_.sampleRate());
  const doc::Track* track = doc::findTrackPtr(*ctx_.doc(), t.track);
  std::vector<LevelSource> own;
  if (!shown)
    for (const VisualizerSource& s : port_.sources())
      if (s.track == t.track) own.push_back({s.source, nullptr, nullptr});
  if (track == nullptr || (!shown && own.empty())) return std::nullopt;
  const std::optional<doc::PaintEq> eq = doc::paintEq(*ctx_.doc(), t);
  return loudUnder(port_.prints(), shown ? levels_ : own, band, from, to, ctx_.sampleRate(), eq && eq->active ? gainHeard(std::make_shared<const EqShape>(*eq, ctx_.sampleRate()), timeOf(t.track)) : nullptr,
                   static_cast<double>(track->mixer.volumeDb));
}

void VisualizerWindow::openSourceMenu(Vec2 at) {
  const doc::PaintBand* b = lines_->selectedBand();
  if (b == nullptr || !b->dynamic) return;
  std::vector<MenuItem> items = panel::cableSourceMenu(*ctx_.doc(), ctx_.deviceLibrary(), b->sidechain, std::string(doc::kMainPort),
                                                       [this, band = *b](std::optional<panel::PickedSource> s) -> std::function<void()> { return [this, band, s] { listenTo(band, s); }; });
  if (items.empty()) return;
  items.front().info = "The line acts when the sound that comes into the EQ is loud at its frequency.";
  (void)openContextMenu(*this, at, std::move(items));
}

// One undo step: the cable, and a Threshold that makes the line act on what it hears from then on (nothing printed of that: it stays).
// A track's print is taken behind its devices and its fader: for its sound before them (Pre FX) it is about right.
void VisualizerWindow::listenTo(const doc::PaintBand& b, const std::optional<panel::PickedSource>& source) {
  const doc::Snapshot p = ctx_.doc();
  const doc::ops::EditResult cable = doc::ops::setCableSource(*p, ctx_.store().ids(), ctx_.deviceLibrary(), b.sidechain, std::string(doc::kMainPort),
                                                              source ? std::optional(source->ends) : std::nullopt);
  if (!cable.ok()) return ctx_.setStatus("Sidechain: " + cable.error().message);
  if (cable->empty()) return;
  const LevelBand band{dsp::bandHears(b.type), b.frequency.at(0.0), b.q.at(0.0), {}};
  std::optional<Loudness> loud;
  if (!source || source->own) {
    loud = loudAt(target(), band, 0.0, 1e15);
  } else {
    for (const VisualizerSource& s : port_.sources())
      if (s.track == source->track) loud = loudUnder(port_.prints(), std::array{LevelSource{s.source, nullptr, nullptr}}, band, 0.0, 1e15, ctx_.sampleRate());
  }
  if (const Status st = ctx_.store().beginGesture("Sidechain"); !st.ok()) return ctx_.setStatus(st.error().message);
  Status st = ctx_.store().dispatch(cable->command);
  if (st.ok() && loud) {
    doc::ops::PaintBandEdit e;
    e.band = b.id;
    e.thresholdDb = thresholdFor(*loud, b.gain.at(0.0), doc::kBandRatio);
    if (const doc::ops::EditResult r = doc::ops::paintBands(*ctx_.doc(), ctx_.store().ids(), target(), std::array{e}, "Sidechain"); r.ok() && !r->empty()) st = ctx_.store().dispatch(r->command);
  }
  const Status end = st.ok() ? ctx_.store().commitGesture() : ctx_.store().cancelGesture();
  if (!st.ok()) ctx_.setStatus("Sidechain: " + st.error().message);
  else if (!end.ok()) ctx_.setStatus(end.error().message);
}

void VisualizerWindow::openMarksMenu(Vec2 at) {
  constexpr const char* kLooks[][2] = {
      {"Cloud", "As much colour as the EQ changes there: it fades to its edges as the band does."},
      {"Outline", "A tint and a line around each, where half of its dB are left."},
      {"Contours", "Lines of equal gain, as the height lines of a map: every dB up to 6, then every 3. In 3D they are the cloud: its peaks would tear the lines."},
      {"Off", "Only the sound itself."}};
  const MarkLook now = marks_->on() ? look_ : MarkLook::Off;
  std::vector<MenuItem> items;
  for (size_t i = 0; i < std::size(kLooks); ++i) {
    const auto look = static_cast<MarkLook>(i);
    if (look == MarkLook::Off) items.push_back(MenuItem::sep());
    MenuItem m = MenuItem::item(kLooks[i][0], [this, look] { setMarks(look); });
    m.checked = look == now, m.info = kLooks[i][1];
    items.push_back(std::move(m));
  }
  (void)openContextMenu(*this, at, std::move(items));
}

void VisualizerWindow::setMarks(MarkLook look) {
  if (look != MarkLook::Off) look_ = look;
  marks_->setOn(look != MarkLook::Off);
  applyTool();
  remember();
}

void VisualizerWindow::picked() { master_ = false, wanted_ = {}; }

void VisualizerWindow::drawOn(doc::TrackId track, doc::DeviceId eq) {
  if (!shown(View::Spectrogram)) setShown(View::Spectrogram, true);
  if (eq.valid()) choose({track, eq});
  if (follow_->on()) select(ctx_.doc()->master && ctx_.doc()->master->id == track ? doc::TrackId{} : track);
  wanted_ = track;
  settle();
}

void VisualizerWindow::settle() {
  if (!wanted_.valid()) return;
  const bool master = ctx_.doc()->master && ctx_.doc()->master->id == wanted_;
  if (follow_->on() && kept_ == nullptr) {  // (it is selected: refresh() shows it)
    const std::span<const VisualizerSource> all = port_.sources();
    if (!master && std::none_of(all.begin(), all.end(), [&](const VisualizerSource& s) { return s.track == wanted_; })) return;
    whole_ = master;
  } else if (!pick_.reveal(port_.sources(), soloed(), master ? doc::TrackId{} : wanted_)) return;
  master_ = master, addedOnly_ = false, wanted_ = {}, hovered_ = {};
  refresh();
  tools_->setMode(PlotMode::EqLine);
  if (turn().mode() == TurnMode::Flat && tools_->mode() != PlotMode::EqLine) ctx_.setStatus("EQ Line: " + doc::paintRefusal(*ctx_.doc(), target()));  // (frozen: it was asked for, so it is said)
}

// Whether the port's list is still the one shown_ is of. If not, `changed` (refresh()) is on its way.
bool VisualizerWindow::listed() const {
  const std::span<const VisualizerSource> all = port_.sources();
  for (size_t i = 0; i < shown_.size(); ++i)
    if (shown_[i] >= all.size() || all[shown_[i]].track != shownTracks_[i]) return false;
  return true;
}

void VisualizerWindow::remember() {
  ViewPrefs p = ctx_.viewPrefs();
  const Geometry& g = geometry();
  p.visualizerX = g.x, p.visualizerY = g.y, p.visualizerW = g.w, p.visualizerH = g.h;
  p.visualizerSplit = split_->position();
  p.visualizerStereo = stereoToggle_->on();
  p.visualizerSpectrogram = printToggle_->on();
  p.visualizerTurn = turn().mode();
  p.visualizerSummed = soundToggle(Sound::Summed).on(), p.visualizerAfter = soundToggle(Sound::After).on(), p.visualizerCancelled = soundToggle(Sound::Marks).on();
  p.visualizerMarks = marks_->on() ? look_ : MarkLook::Off, p.visualizerMarkLook = look_;
  p.visualizerPlane = plane_->on(), p.visualizerAhead = turn().ahead(), p.visualizerFollow = follow_->on();
  p.visualizerResponse = stereo_->response();
  if (tools_->mode() != PlotMode::EqBrush)  // (the brush has its own in the strip)
    p.visualizerLineDb = static_cast<float>(tools_->settings().strength), p.visualizerLineWidth = static_cast<float>(tools_->settings().width);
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
  const CardSolo& card = readout_->solo();
  return ctx_.viewPrefs().visualizerSoloShows && !unsoloed_ ? card.now() : card.before();
}

// Whether drawing would reach further now than on `was`: the hand is still where the line was, and a click there would cut the whole mix.
// Going further in does not, nor does one track instead of another one (to solo or to click along).
bool VisualizerWindow::reachesFurther(doc::TrackId was) const {
  const doc::TrackId now = target().track;
  if (now == was) return false;
  const std::span<const VisualizerSource> all = port_.sources();
  const auto inside = [&](doc::TrackId t, doc::TrackId of) {
    for (size_t up = 0; t.valid() && of.valid() && up <= all.size(); ++up) {
      const auto it = std::find_if(all.begin(), all.end(), [&](const VisualizerSource& s) { return s.track == t; });
      if (it == all.end()) return false;
      if (t = it->parent; t == of) return true;
    }
    return false;
  };
  if (on_.what == PaintedOn::What::One) return inside(was, now);
  return on_.what == PaintedOn::What::Master || (!inside(now, was) && !(was.valid() && ctx_.doc()->master && ctx_.doc()->master->id == was));
}

void VisualizerWindow::refresh() {
  const doc::TrackId was = target().track;
  // Whatever it was that did it: a name, the way back, the card, a solo let go, a track deleted. (put_: turned, it would come back with Flat.)
  const auto putAway = [&] {
    if (!keepTool_ && reachesFurther(was)) put_ = PlotMode::Find, tools_->setMode(PlotMode::Find);
  };
  const std::span<const VisualizerSource> all = port_.sources();
  pick_.prune(all);
  solo_ = soloed();
  takeSelection();
  silenced_ = silenced();
  stereo_->setSilenced(silenced_);
  bool cut = false;
  shown_ = shownSources(all, solo_, pick_, &cut);
  // (What was shown alone is in none of them any more: it went into a group, a return sounds no more. All is shown, for all below.)
  if (pick_.only().valid() && std::none_of(shown_.begin(), shown_.end(), [&](uint32_t i) { return all[i].track == pick_.only(); })) pick_.toggleOnly(pick_.only());
  if (lines_->holding() || brush_->holding()) {
    // Something else is drawn on under a line or a stroke that is held: its gesture ends before anything here is made of the new state.
    // That is an edit itself, and what was done elsewhere since the press goes with it (a solo): what is shown is read again.
    std::vector<uint32_t> drawn = shown_;
    if (pick_.only().valid()) std::erase_if(drawn, [&](uint32_t i) { return all[i].track != pick_.only(); });
    const PaintedOn now = paintedOn(all, drawn, master_ && !pick_.only().valid());
    const doc::TrackId track = now.what == PaintedOn::What::Master ? (ctx_.doc()->master ? ctx_.doc()->master->id : doc::TrackId{}) : now.track;
    if (track != (lines_->holding() ? lines_->target() : brush_->target()).track) {
      (void)lines_->cancel();
      (void)brush_->cancel();
      refresh();
      putAway();
      return;
    }
  }
  readChain();
  std::vector<SourceColours::Source> tracks;
  shownTracks_.clear();
  for (const uint32_t i : shown_) tracks.push_back({all[i].track, all[i].rgb}), shownTracks_.push_back(all[i].track);
  shownColours_ = colours_.assign(tracks);
  std::vector<Legend::Item> items;
  for (size_t i = 0; i < shown_.size(); ++i) {
    const VisualizerSource& s = all[shown_[i]];
    items.push_back({s.track, s.name, shownColours_[i], s.group && hasMembers(all, s.track), s.sounds && goesIn(s)});
  }
  if (after_) items.push_back({kAddedTrack, kAddedName, kAddedColour});
  std::string back;
  for (const VisualizerSource& s : all)
    if (s.track == pick_.splitGroup() && pick_.splitGroup().valid()) back = s.name;
  // The highlight's numbers are about everything shown, also while one is looked at alone.
  std::vector<HighlightReadout::Source> measured;
  for (size_t i = 0; i < shown_.size(); ++i)
    if (goesIn(all[shown_[i]]))
      measured.push_back({all[shown_[i]].source, all[shown_[i]].revision, all[shown_[i]].track, all[shown_[i]].name, shownColours_[i], all[shown_[i]].still,
                          std::find(silenced_.begin(), silenced_.end(), all[shown_[i]].source) != silenced_.end()});
  if (after_) measured.push_back({chain_.added, chain_.afterRevision, kAddedTrack, kAddedName, kAddedColour, chain_.afterStill});
  std::string of = !back.empty() ? "in " + back : !pick_.several().empty() ? "selected only" : std::string();
  if (follow_->on() && (pick_.narrows() || pick_.everything())) back = solo_.empty() ? "All" : "Soloed";  // (what the master shows)
  else if (back.empty()) back = pick_.everything() ? "Soloed" : !pick_.several().empty() ? "All" : "";  // (the way back to them)
  if (of.empty() && !solo_.empty() && !pick_.everything()) {
    of = "soloed only";
    for (const VisualizerSource& s : all)
      if (solo_.size() == 1 && s.track == solo_.front() && s.group && hasMembers(all, s.track)) of = "in " + s.name;
  }
  const doc::TrackId alone = addedOnly_ ? kAddedTrack : pick_.only();
  if (kept_ != nullptr) tellCard();
  else readout_->setSources(std::move(measured), alone, std::move(of), cut);
  legend_->set(std::move(items), std::move(back), alone);
  applySources();
  putAway();
  invalidateArrange();
}

LaneTime VisualizerWindow::timeOf(doc::TrackId track, doc::TrackId through) const {
  double late = 0.0;
  for (const VisualizerSource& s : port_.sources())
    if (s.track == track || (through.valid() && s.track == through)) late += s.late;
  return LaneTime(ctx_.doc()->timeline, late);
}

LaneTime VisualizerWindow::drawnTime() const { return on_.what == PaintedOn::What::One ? timeOf(on_.track) : after_ && summing_ ? timeOf(container_) : LaneTime{}; }

doc::TrackId VisualizerWindow::chainOf(const PaintedOn& on) const {
  return on.what == PaintedOn::What::Master && ctx_.doc()->master ? ctx_.doc()->master->id : on.what == PaintedOn::What::Group ? on.track : doc::TrackId{};
}

PrintPicture::Chain VisualizerWindow::through(const VisualizerChain& c, const SourceEqs& eqs, LaneTime late, PrintPicture::Source& added) {
  PrintPicture::Chain chain;
  chain.gain = c.gain, chain.added = c.added, chain.after = c.after, chain.revision = c.afterRevision;
  if (c.paint != nullptr) chain.now = eqs.of(), chain.then = eqs.then();
  chain.still = c.afterStill;
  chain.late = std::move(late);
  added = {c.added, c.afterRevision, kAddedColour, false, chain.now, chain.then, c.afterStill};
  return chain;
}

void VisualizerWindow::applySources() {
  const std::span<const VisualizerSource> all = port_.sources();
  // Pointed at a name right after an edit: the list may be a newer one already, `changed` (refresh()) is on its way.
  if (!listed()) return;  // (else the tool in hand would get another track's EQ)
  const doc::TrackId only = pick_.only();
  // Of everything shown, also while one is looked at alone: the highlight's numbers are about them all.
  std::vector<PrintPicture::Source> whole(shown_.size());
  for (size_t i = 0; i < shown_.size(); ++i) whole[i].number = all[shown_[i]].source;
  const PaintedOn on = paintedOn(all, shown_, master_);
  eqs_.apply(ctx_.doc(), ctx_.sampleRate(), ctx_.automationOverrides(), all, shown_, after_ ? container_ : chainOf(on), whole);
  eqs_.applyThen(after_ ? chain_.paint : nullptr);
  // VS.12: after the chain, what its EQs did is in what was measured of it, and only their edits since come on top.
  PrintPicture::Chain chain;
  PrintPicture::Source added;
  if (after_) chain = through(chain_, eqs_, summing_ ? timeOf(container_) : LaneTime{}, added);
  if (kept_ != nullptr) weighCard();
  else {
    std::vector<PrintPicture::Source> measured;
    for (size_t i = 0; i < shown_.size(); ++i)
      if (goesIn(all[shown_[i]])) measured.push_back(whole[i]);
    if (after_) measured.push_back(added);
    readout_->setGains(measured, after_ ? nullptr : eqs_.of(), chain);
  }
  if (summing_) {
    chain.sum = after_ ? chain_.after : chain_.before;
    if (!after_) chain.revision = chain_.beforeRevision, chain.still = chain_.beforeStill;
    if (soundToggle(Sound::Marks).on()) chain.in = chain_.before, chain.inRevision = chain_.beforeRevision, chain.inStill = chain_.beforeStill;
  }
  bool lit = after_ && hovered_ == kAddedTrack;
  for (const uint32_t i : shown_) lit = lit || (hovered_.valid() && all[i].track == hovered_);
  drawn_.clear();
  std::vector<PrintPicture::Source> out;
  for (size_t i = 0; i < shown_.size() && !addedOnly_; ++i) {
    const VisualizerSource& s = all[shown_[i]];
    if (only.valid() && s.track != only) continue;
    if (!only.valid() && !goesIn(s)) continue;
    drawn_.push_back(shown_[i]);
    out.push_back({s.source, s.revision, shownColours_[i], lit && !only.valid() && s.track != hovered_, whole[i].now, whole[i].then, s.still});
  }
  on_ = only.valid() ? paintedOn(all, drawn_) : on;
  if (addedOnly_) on_ = {PaintedOn::What::Nothing, {}, "What the effects add has no EQ of its own. Show a track, the tracks of a group, or all of them: click a name."};
  RowGainPtr together = only.valid() || after_ ? nullptr : eqs_.of();
  levels_.clear();
  for (const PrintPicture::Source& s : out) levels_.push_back({s.number, s.now, s.then});
  applyTool();
  // VS.13: whose marks are to be seen: of what is drawn, and of what that goes into where the picture is of it.
  std::vector<EqMarks::Layer> marked;
  const doc::TrackId behind = after_ && summing_ ? container_ : doc::TrackId{};  // (that sum lies where it is heard, after the Track Delay of the group)
  for (size_t i = 0; i < out.size(); ++i)
    if (!out[i].dimmed) marked.push_back({eqs_.marked(all[drawn_[i]].track), out[i].number, timeOf(all[drawn_[i]].track, behind)});
  const doc::TrackId through = after_ ? container_ : only.valid() ? doc::TrackId{} : chainOf(on);
  if (through.valid()) marked.push_back({eqs_.marked(through), numberOf(through), behind.valid() ? timeOf(behind) : LaneTime{}});
  if (PlotTool* t = print_->tool(); t != nullptr)
    if (RowGainPtr p = t->preview()) {
      const bool one = on_.what == PaintedOn::What::One;
      RowGainPtr& to = one ? out[0].now : after_ ? chain.now : together;
      // (after a chain it is with the others' lanes: PrintPicture::Chain::late moves them all)
      to = gainProduct({to, one ? gainHeard(p, timeOf(on_.track)) : p});
      if (EqMarks::Layer* own = marked.empty() ? nullptr : one ? &marked.front() : through.valid() ? &marked.back() : nullptr; own != nullptr) own->gain = gainProduct({own->gain, std::move(p)});  // (in the lanes' ticks: Layer::time)
    }
  // VS.25: the plane is of the EQ in the front edge alone.
  EqMarks::Layer its = marked.empty() ? EqMarks::Layer{} : on_.what == PaintedOn::What::One ? marked.front() : through.valid() ? marked.back() : EqMarks::Layer{};
  const std::optional<doc::PaintEq> eq = its.gain != nullptr ? doc::paintEq(*ctx_.doc(), target()) : std::nullopt;
  its.gain = plane::gainOf(its.gain, eq ? eq->id : doc::DeviceId{});
  turn().setPlane(std::move(its));
  print_->setMarked(std::move(marked));
  // The stereo image: each by itself, through what the spectrogram draws it through; what the chain adds is in none of them.
  if (addedOnly_) {
    std::vector<PrintPicture::Source> faded;
    for (size_t i = 0; i < shown_.size(); ++i) faded.push_back({all[shown_[i]].source, all[shown_[i]].revision, shownColours_[i], true, whole[i].now, whole[i].then, all[shown_[i]].still});
    stereo_->setSources(faded, nullptr, chain);
  } else stereo_->setSources(out, together, chain);
  if (after_ && !only.valid()) added.now = chain.now, added.dimmed = lit && !addedOnly_ && hovered_ != kAddedTrack, out.push_back(added);
  print_->setSources(out, std::move(together), std::move(chain));
}

bool VisualizerWindow::onKey(const KeyEvent& e) {
  // A press on one of the buttons gives the window the keys: they are the picture's (Delete takes the selected line away). Not
  // setKeepsFocus on the buttons: with the focus in the arrangement Delete would take a clip away there.
  if (focused() && print_->visible() && print_->onKey(e)) return true;
  if (e.down && e.key == key::kEscape && (e.mods & mod::kChordMask) == mod::kNone) {
    // A tool in hand first: what is selected, then the tool. (A drag ended before, in the picture.) What is shown stays.
    if (tools_->mode() != PlotMode::Find) {
      if (lines_->selected().valid()) lines_->select({});
      else tools_->setMode(PlotMode::Find);
      return true;
    }
    if (closeResponse() || readout_->clear()) return true;
    if (std::exchange(addedOnly_, false)) {
      refresh();
      return true;
    }
    if (follow_->on()) {
      if (whole_ || pick_.narrows()) return select(whole_ ? doc::TrackId{} : above()), true;
    } else if (pick_.back()) {
      picked();
      refresh();
      return true;
    }
  }
  return FloatingWindow::onKey(e);
}

InfoText VisualizerWindow::info() const {
  return {"Visualizer", "Shows the sound of every track at once, each in its own colour, so you can see where they get in each other's way. "
                        "Draw on it to change the EQ of the track, the group or the whole mix that is shown. It listens only while it is open."};
}

// The buttons are in three groups. What is seen: [Stereo Image] [Spectrogram], in the top row. From where, and with what in it: [Marks]
// [EQ Plane] [Flat] [3D] [Front], at the right of the tools. Which sound it is: [Ø] [Summed] [After], left of the first group. In a window too
// narrow for that the last one, then the second one too, get a line of their own under the first, beside the names, which mostly take
// more lines there anyway. [EQ Plane] goes into the last line before that, by a shorter name: it takes no line of its own.
// All of this goes by the width alone, and the tools' own controls are under the tools: no button moves when one is pressed.
void VisualizerWindow::fitViews(LayoutPass& pass, int32_t left) {
  const int32_t low = pass.px(StereoPane::kMinH), least = printToggle_->on() ? pass.px(PrintPane::kMinH) : low;
  const bool image = stereoToggle_->on() && (!printToggle_->on() || left >= low + pass.px(4.0f) + least);  // (4: the splitter's handle)
  if (image != stereo_->visible()) {
    stereo_->setVisible(image);
    readout_->viewsChanged();
  }
  stereoToggle_->setInfo("Stereo Image", image || !stereoToggle_->on() ? std::string(kStereoInfo) : std::string(kStereoInfo) + " " + kNoRoom);
  const float high = std::max(kMinH, static_cast<float>(rect().h - left + least) / pass.scale());
  if (high == minHeight()) return;
  setMinHeight(high);
  if (parent() != nullptr) parent()->invalidateArrange();  // (the layer gives it that)
}

void VisualizerWindow::arrangeBody(LayoutPass& pass, const IRect& b) {
  constexpr float kButtonGap = 3.0f, kGroupGap = 9.0f, kFollowW = 46.0f;
  const int32_t m = pass.px(8.0f), top = pass.px(2.0f), gap = pass.px(4.0f), row = pass.px(Legend::kRowH), high = pass.px(18.0f);
  struct Button {
    Control* toggle;
    float width, after = kButtonGap;
  };
  const Button seen[] = {{stereoToggle_, 88.0f}, {printToggle_, 88.0f}};
  const Button sounds[] = {{&soundToggle(Sound::Marks), 22.0f}, {&soundToggle(Sound::Summed), 58.0f}, {&soundToggle(Sound::After), 52.0f}};
  const Button all[] = {{marks_, 42.0f, 1.0f}, {marksMenu_, 17.0f, 3.0f}, {plane_, 54.0f, 7.0f}, {turns_[0], 40.0f}, {turns_[1], 32.0f}, {turns_[2], 46.0f}};
  const Button few[] = {{marks_, 42.0f, 1.0f}, {marksMenu_, 17.0f, 7.0f}, {turns_[0], 40.0f}, {turns_[1], 32.0f}, {turns_[2], 46.0f}}, last[] = {{plane_, 36.0f}};
  const auto widthOf = [](std::span<const Button> group) {
    float w = 0.0f;
    for (const Button& x : group) w += x.width + (&x != &group.back() ? x.after : 0.0f);
    return w;
  };
  // Ends at `right`; returns where it begins. `y`: of its row.
  const auto put = [&](std::span<const Button> group, int32_t right, int32_t y) {
    const float w = widthOf(group);
    const int32_t begin = right - pass.px(w);
    float x = 0.0f;  // (added up in logical px, rounded once)
    for (const Button& g : group) {
      const int32_t a = begin + pass.px(x);
      pass.place(*g.toggle, {a, y + (row - high) / 2, begin + pass.px(x + g.width) - a, high});
      x += g.width + g.after;
    }
    return begin;
  };
  const bool shows = tools_->visible();
  const int32_t right = b.right() - m, whole = std::max(0, b.w - 2 * m), line = b.y + top;
  const bool tight = whole < pass.px(ToolStrip::kLeast + widthOf(all) + kGroupGap);
  const std::span<const Button> from = tight ? std::span<const Button>(few) : std::span<const Button>(all);
  plane_->setText(tight ? "Plane" : "EQ Plane");
  const float kept = widthOf(from) + kGroupGap;  // of the tools' row
  const bool under = shows && whole < pass.px(ToolStrip::kLeast + kept), soundsUnder = shows && b.w < pass.px(kSoundsBeside);
  const int32_t rows = 1 + (under ? 1 : 0) + (soundsUnder ? 1 : 0);
  int32_t names = put(seen, right, line);
  if (shows) {
    const int32_t end = tight ? put(last, right, line + (rows - 1) * row) - pass.px(kGroupGap) : right;
    if (soundsUnder) names = std::min(names, put(sounds, end, line + (rows - 1) * row));
    else names = put(sounds, names - pass.px(kGroupGap), line);
    if (under) names = std::min(names, put(from, right, line + row));
  }
  const int32_t x = b.x + m - pass.px(kPadX) / 2, beside = b.x + m + pass.px(kFollowW);
  pass.place(*follow_, {b.x + m, line + (row - high) / 2, beside - b.x - m, high});
  legend_->setIndent(beside + pass.px(kButtonGap) - x);  // (the other lines have all of the width: a narrow window has little)
  const int32_t w = std::max(0, names - pass.px(kButtonGap) - x), h = std::max({legend_->heightFor(w), rows * row, kept_ != nullptr ? kept_->namesH : 0});
  pass.place(*legend_, {x, line, w, h});
  const int32_t toolY = line + h + gap / 2;
  tools_->keepFree(under ? 0.0f : kept);
  const int32_t strip = shows ? std::max(tools_->heightFor(whole, pass.scale()), kept_ != nullptr ? kept_->toolsH : 0) : 0;
  pass.place(*tools_, {b.x + m, toolY, whole, strip});
  if (shows && !under) (void)put(from, right, toolY);
  const int32_t y = line + h + gap + strip;
  fitViews(pass, b.bottom() - 1 - y);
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

namespace {
// A new one over `from`'s tree, at the place it was last; null: there is no port.
visualizer::VisualizerWindow* open(Widget& from, ViewContext& ctx) {
  OverlayLayer* layer = OverlayLayer::of(from);
  UiTree* tree = from.tree();
  VisualizerPort* port = ctx.visualizerPort();
  if (layer == nullptr || tree == nullptr || port == nullptr) return nullptr;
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
  o.onClosed = [raw] {  // (the layer keeps it until the next frame)
    raw->closed();
    raw->readout().endSolo();
  };
  layer->open(std::move(w), std::move(o));
  raw->refresh();
  return raw;
}
}  // namespace

void toggleVisualizer(Widget& from, ViewContext& ctx) {
  if (visualizer::VisualizerWindow* there = visualizer::findVisualizer(from)) OverlayLayer::of(from)->close(*there);
  else (void)open(from, ctx);
}

void openVisualizer(Widget& from, ViewContext& ctx, doc::TrackId track, doc::DeviceId eq) {
  visualizer::VisualizerWindow* w = visualizer::findVisualizer(from);
  if (w != nullptr) OverlayLayer::of(from)->raise(*w);
  else w = open(from, ctx);
  if (w != nullptr) w->drawOn(track, eq);
}

void installVisualizer(Shell& shell) {
  ViewContext& ctx = shell.context();
  ctx.setViewAction("view.toggleVisualizer", [&shell, &ctx] { toggleVisualizer(shell.overlay(), ctx); },
                    [&ctx] { return ctx.visualizerPort() != nullptr; });
}

}  // namespace pq::views
