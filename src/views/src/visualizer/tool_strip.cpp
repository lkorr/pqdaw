#include "tool_strip.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <utility>

#include "../common/paint.h"
#include "eq_lines.h"
#include "pq/document/modules_eq.h"
#include "pq/ui/theme.h"

namespace pq::views::visualizer {

using namespace pq::ui;

namespace {
constexpr const char* kNames[3] = {"Find", "EQ Line", "EQ Brush"};
constexpr const char* kHelp[3] = {
    "Point at a sound to read what it is: whose, how loud, which pitch. Paint over it to highlight it, or draw around it with Region: a card says which "
    "tracks are in it, and how much of each. A click sets where playback starts.",
    ("Click in the spectrogram to cut or boost that frequency over the whole song. Drag a line to move it, turn the wheel over it to make it "
     "wider or narrower, right-click to remove it. The lines are the bands of the EQ that is named beside the tools."),
    "Paint in the spectrogram to cut or boost a sound where and when it is: every pass over a place adds to it. The strokes are automation of the EQ "
    "that is named beside the tools. Erase takes them away again."};
constexpr const char* kPerPass = "Per pass";
constexpr const char* kDynamicHelp =
    "What is drawn acts only while the sound there is louder than its threshold: the more, the louder it is, up to its strength. The threshold "
    "is set from the sound that is printed there. A held sound has no loud moments: there it does about 2 dB all the time.";
constexpr const char* kPerPassHelp =
    "What going over a place once gives, a click too. Go to and fro, or paint there again later, and it adds up: small steps, like an eraser that takes "
    "away a little at a time. While a stroke is selected this is the whole strength of that stroke.";
ValueSpec spec(double lo, double hi, double def, double step, double px, int decimals, const char* unit) {
  ValueSpec s;
  s.min = lo, s.max = hi, s.def = def, s.step = step, s.dragPixels = px, s.decimals = decimals, s.unit = unit;
  return s;
}
// VS.16: the slider of a pass's strength: a tenth of a dB at one end, 24 at the other, as much way from 0.5 to 1 as from 1 to 2.
double passDb(double at) noexcept { return std::round(10.0 * PaintSettings::kMinDb * std::pow(PaintSettings::kMaxDb / PaintSettings::kMinDb, at)) / 10.0; }
double passAt(double db) noexcept { return std::log(std::max(db, PaintSettings::kMinDb) / PaintSettings::kMinDb) / std::log(PaintSettings::kMaxDb / PaintSettings::kMinDb); }
// logical px: the parts of the strip, left to right, with their names and without.
constexpr float kFind = 44.0f, kLine = 56.0f, kBrush = 62.0f;  // (in one frame: ui::paintChoices)
struct Wide {
  float gap, chip, mode[2], side[3], strength, width, size, softness, thresholdName, threshold, listensTo, slider, shape, slope;
};
constexpr float kStrengthName = 50.0f, kSlider = 96.0f, kSnugSlider = 56.0f, kDb = 54.0f, kWidthName = 34.0f, kSizeName = 26.0f, kSoftnessName = 48.0f, kSlopeName = 30.0f;
constexpr float kFindBrush = 42.0f, kFindRegion = 48.0f, kFindControls = kFindBrush + kFindRegion + 14.0f + kSizeName + 2.0f + 48.0f;
constexpr Wide kNamed{14.0f, 150.0f, {46.0f, 58.0f}, {38.0f, 44.0f, 44.0f}, kStrengthName + 2.0f + kSlider + 6.0f + kDb, 58.0f, 48.0f, 48.0f, 54.0f, 58.0f, 96.0f, kSlider, ShapeChip::kNamed, 72.0f};
// (With their names in a window of 640 px, Erase and the shape beside them: as close as the texts let them, the slider short. But Static and
// Dynamic as wide as with more room: a press on one of them can lead from there to here, and no button moves by it.)
constexpr Wide kSnug{7.0f, 150.0f, {46.0f, 58.0f}, {33.0f, 40.0f, 40.0f}, kStrengthName + 2.0f + kSnugSlider + 6.0f + kDb, 58.0f, 44.0f, 44.0f, 54.0f, 58.0f, 96.0f, kSnugSlider, ShapeChip::kBare, 72.0f};
constexpr Wide kBare{5.0f, 118.0f, {42.0f, 54.0f}, {33.0f, 40.0f, 40.0f}, 56.0f, 52.0f, 42.0f, 42.0f, 18.0f, 54.0f, 96.0f, 0.0f, ShapeChip::kBare, 62.0f};
constexpr const Wide* kSizes[3] = {&kNamed, &kSnug, &kBare};  // [ToolStrip::Fit::size]
float toolsWidth(bool line, bool brush) { return kFind + (line ? kLine : 0.0f) + (brush ? kBrush : 0.0f); }
float modes(const Wide& w, bool dynamic) { return dynamic ? w.mode[0] + w.mode[1] + w.gap : 0.0f; }
float controls(const Wide& w, bool named, bool brush) {
  const float line = (named ? kWidthName + 2.0f : 0.0f) + w.width;
  const float stroke = (named ? kSizeName + kSoftnessName + 4.0f + 10.0f : 4.0f) + w.size + w.softness;
  return w.shape + w.gap + w.side[0] + w.side[1] + (brush ? w.side[2] : 0.0f) + w.gap + w.strength + w.gap + (brush ? std::max(line, stroke) : line);  // (a Bell's: the most there are)
}
float listening(const Wide& w) { return w.gap + w.thresholdName + 2.0f + w.threshold + 4.0f + w.listensTo; }
}  // namespace

// ---- the EQ ------------------------------------------------------------------------------------------------------------------

void EqChip::set(Text t) {
  if (t == text_) return;
  text_ = std::move(t);
  setInfo(title_, text_.info);
  markDirty();
}

void paintSwatchEdge(PaintContext& ctx, const IRect& swatch, Rgba colour, Rgba ground) {
  const Theme* th = ctx.res.theme;
  if (th != nullptr && contrastRatio(colour, ground) < 3.0) paint::box(ctx.dl, swatch, 0.0f, 0, withAlpha(th->text.primary, 115));
}

void EqChip::setQuiet(bool on) {
  if (std::exchange(quiet_, on) != on) markDirty();
}

void EqChip::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (th == nullptr || ctx.res.uiFonts == nullptr) return;
  const IRect r = rect();
  const VisualState v = visualState();
  Rgba fill = th->field.fill;
  if (v.pressed) fill = paint::pressOf(fill);
  else if (v.hover && !v.disabled) fill = paint::hoverOf(fill);
  paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), fill, th->field.border);
  const float tx = static_cast<float>(r.right()) - ctx.scale.exact(9.0f), ty = static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h), h = ctx.scale.exact(3.0f);
  ctx.dl.addTriangleFilled({tx - h, ty - h * 0.6f}, {tx + h, ty - h * 0.6f}, {tx, ty + h * 0.8f}, v.disabled ? th->text.disabled : th->text.secondary);
  int32_t right = ctx.scale.px(16.0f);
  const FontId font = ctx.res.uiFonts->small;
  if (text_.estimate) right += paint::text(ctx, font, r, "\xE2\x89\x88", th->text.secondary, TextAlign::Right, 0, right) + ctx.scale.px(4.0f);
  const bool dim = v.disabled || (quiet_ && !v.hover);
  int32_t left = ctx.scale.px(6.0f);
  if (!text_.track.empty()) {
    if (text_.colour != 0) {
      const int32_t q = ctx.scale.px(8.0f);
      const IRect at{r.x + left, r.y + (r.h - q) / 2, q, q};
      const Rgba colour = dim ? withAlpha(text_.colour, 128) : text_.colour;
      ctx.dl.addRectFilled(at.toRect(), colour);
      paintSwatchEdge(ctx, at, colour, fill);
      left += q + ctx.scale.px(5.0f);
    }
    left += paint::text(ctx, ctx.res.uiFonts->bodyStrong, r, text_.track, dim ? th->text.disabled : text_.live ? th->text.primary : th->text.secondary, TextAlign::Left, left, right) + ctx.scale.px(6.0f);
  }
  paint::text(ctx, font, r, text_.name, dim ? th->text.disabled : text_.live && text_.track.empty() ? th->text.primary : th->text.secondary, TextAlign::Left, left, right);
}

bool EqChip::onPointer(const PointerEvent& e) {
  if (e.type == PointerType::Down && (e.button == PointerButton::Left || e.button == PointerButton::Right)) {
    if (onOpen) onOpen({static_cast<float>(rect().x), static_cast<float>(rect().bottom())});
    return true;
  }
  return false;
}

// ---- the strip ---------------------------------------------------------------------------------------------------------------

ToolStrip::ToolStrip() : Widget("tools") {
  setLayout(LayoutKind::Custom);
  setHittable(false);
  const PaintSettings d;
  for (size_t i = 0; i < 3; ++i) {
    Toggle& t = add<Toggle>(i == 0 ? "find" : i == 1 ? "eq-line" : "eq-brush", kNames[i], ToggleStyle::Tool, i == 0);
    t.setFocusable(false);
    t.onToggle = [this, i](bool on) {
      // The one in hand pressed again: back to finding.
      const PlotMode m = on ? static_cast<PlotMode>(i) : PlotMode::Find;
      const bool other = m != mode_;
      mode_ = m;
      fitRoom();
      show();
      if (other && onMode) onMode(mode_);
    };
    tools_[i] = &t;
  }
  eq_ = &add<EqChip>("eq");
  eq_->onOpen = [this](Vec2 at) {
    if (onEq) onEq(at);
  };
  eq_->setVisible(false);
  // One of two: the other one is off when it is on.
  auto half = [&](const char* name, const char* text, bool PaintSettings::*field, bool value, const char* help) {
    Toggle& t = add<Toggle>(name, text, ToggleStyle::Choice, settings_.*field == value);
    t.setFocusable(false);
    t.setInfo(text, help);
    t.onToggle = [this, field, value](bool) {
      const bool other = settings_.*field != value;
      if (other) turn(Phase::Begin);
      settings_.*field = value;
      show();
      if (other) turn(Phase::Change), turn(Phase::End);
      fitRoom();  // (what was selected may have been the last that is dynamic)
    };
    return &t;
  };
  static_ = half("static", "Static", &PaintSettings::dynamic, false, "What is drawn takes the sound down or brings it up all the time.");
  dynamic_ = half("dynamic", "Dynamic", &PaintSettings::dynamic, true, kDynamicHelp);
  shape_ = &add<ShapeChip>("shape");
  shape_->onPick = [this](uint32_t type) {
    settings_.shape = type, settings_.erase = false;  // (to be drawn: the eraser is put down)
    show();
    if (onShape) onShape(type);
  };
  // One of three: the brush cuts, boosts or erases. With a shape that has no strength (VS.42) Erase is alone, on or off.
  auto brushes = [&](const char* name, const char* text, bool boost, bool erase, const char* help) {
    Toggle& t = add<Toggle>(name, text, ToggleStyle::Choice, false);
    t.setFocusable(false);
    t.setInfo(text, help);
    t.onToggle = [this, boost, erase](bool) {
      // (Beside a shape without a strength there is no Cut to go back to: a second press puts the eraser down.)
      const bool rub = erase && !(erasing() && !doc::bandTypeHasGain(kind()));
      const bool other = erasing() != rub || (!erase && settings_.boost != boost);
      if (other) turn(Phase::Begin);
      settings_.erase = rub;
      if (!erase) settings_.boost = boost;  // (which of them it was, for the next one)
      show();
      if (other) turn(Phase::Change), turn(Phase::End);
    };
    return &t;
  };
  cut_ = brushes("cut", "Cut", false, false, "What is drawn takes the sound down there.");
  boost_ = brushes("boost", "Boost", true, false, "What is drawn brings the sound up there.");
  erase_ = brushes("erase", "Erase", false, true,
               "The brush takes away what was painted on this EQ, in all of its bands at once: cuts and boosts, static and dynamic ones. The EQ's lines, and "
               "High, Low and Band Passes that were drawn, stay as they are when it goes over them. A click removes the one stroke or line that is lit under it.");
  auto label = [&](const char* name, const char* text) { return &add<Label>(name, text, FontRoleId::Small, TextTone::Secondary, TextAlign::Left); };
  strengthName_ = label("strength-name", "Strength");
  strength_ = &add<Fader>("strength", spec(PaintSettings::kMinDb, PaintSettings::kMaxDb, d.strength, 0.1, 90.0, 1, "dB"), Fader::Orientation::Horizontal);
  strengthBox_ = &add<DragBox>("strength-box", spec(PaintSettings::kMinDb, PaintSettings::kMaxDb, d.strength, 0.1, 200.0, 1, "dB"));
  for (ValueControl* c : {static_cast<ValueControl*>(strength_), static_cast<ValueControl*>(strengthBox_)})
    c->setInfo("Strength", "How far the sound is taken down or brought up: of the line that is selected, and of what is drawn next. Off while a "
                           "line without a strength is selected, a low cut for example.");
  pass_ = &add<Fader>("strength-pass", spec(0.0, 1.0, passAt(PaintSettings::kPerPassDb), 0.0, 90.0, 3, ""), Fader::Orientation::Horizontal);
  pass_->setInfo(kPerPass, kPerPassHelp);
  pass_->formatter = [](double v) { return formatValue(passDb(v), spec(PaintSettings::kMinDb, PaintSettings::kMaxDb, 1.0, 0.1, 90.0, 1, "dB")); };
  pass_->parser = [](std::string_view text) -> std::optional<double> {
    const std::optional<double> db = parseValue(text, spec(PaintSettings::kMinDb, PaintSettings::kMaxDb, 1.0, 0.1, 90.0, 1, "dB"));
    return db ? std::optional(passAt(std::fabs(*db))) : std::nullopt;
  };
  rub_ = &add<Fader>("strength-erase", spec(100.0 * PaintSettings::kMinRub, 100.0, 100.0 * d.rub, 5.0, 90.0, 0, "%"), Fader::Orientation::Horizontal);
  rubBox_ = &add<DragBox>("strength-erase-box", spec(100.0 * PaintSettings::kMinRub, 100.0, 100.0 * d.rub, 5.0, 200.0, 0, "%"));
  for (ValueControl* c : {static_cast<ValueControl*>(rub_), static_cast<ValueControl*>(rubBox_)})
    c->setInfo("Strength", "How much of what was painted the eraser takes when it goes over a place once. 100 %: all of it. Less: it fades with every pass.");
  strengthText_ = label("strength-text", "");
  widthName_ = label("width-name", "Width");
  width_ = &add<DragBox>("width", spec(PaintSettings::kMinWidth, PaintSettings::kMaxWidth, d.width, 0.01, 300.0, 2, "oct"));
  width_->setInfo("Width", "How many octaves a line is wide: of the line that is selected, and of what is drawn next. The wheel over a line changes it too.");
  range_ = &add<DragBox>("range", spec(PaintSettings::kMinRange, PaintSettings::kMaxRange, d.range, 0.01, 300.0, 2, "oct"));
  range_->setInfo("Width", "How many octaves a Band Pass lets through, from one side to the other: of the one that is selected, and of what is drawn next.");
  slopeName_ = label("slope-name", "Slope");
  slope_ = &add<DragBox>("slope", spec(PaintSettings::kStageDb, PaintSettings::kMaxSlope, d.slope, PaintSettings::kStageDb, 400.0, 0, "dB/oct"));
  slope_->setInfo("Slope", "How steeply the sound is taken away beyond the filter's frequency: of the one that is selected, and of what is drawn next. The wheel changes it too.");
  sizeName_ = label("size-name", "Size");
  size_ = &add<DragBox>("size", spec(PaintSettings::kMinSize, PaintSettings::kMaxSize, d.size, 1.0, 200.0, 0, "px"));
  size_->setInfo("Size", "The brush's radius on the screen: zoom in to paint finer.");
  softnessName_ = label("softness-name", "Softness");
  softness_ = &add<DragBox>("softness", spec(0.0, 100.0, 100.0 * d.softness, 1.0, 200.0, 0, "%"));
  softness_->setInfo("Softness", "How much of the brush's radius fades out: 100 % from its middle on, 0 % only at its rim.");
  thresholdName_ = label("threshold-name", "Threshold");
  thresholdShort_ = label("threshold-short", "Thr");
  threshold_ = &add<DragBox>("threshold", spec(PaintSettings::kMinThreshold, 0.0, d.threshold, 0.5, 240.0, 1, "dB"));
  threshold_->setInfo("Threshold", "How loud the sound must be there for the line that is selected to act. Auto: what is drawn next gets its own, from the sound under it.");
  threshold_->formatter = [this](double v) { return answers_ ? formatValue(v, threshold_->spec()) : std::string("Auto"); };
  listensTo_ = &add<EqChip>("listens-to", "Sidechain");
  listensTo_->onOpen = [this](Vec2 at) {
    if (listens_ && onListensTo) onListensTo(at);
  };
  // Find's own.
  auto way = [&](const char* name, const char* text, bool region, const char* help) {
    Toggle& t = add<Toggle>(name, text, ToggleStyle::Choice, find_.region == region);
    t.setFocusable(false);
    t.setInfo(text, help);
    t.onToggle = [this, region](bool) {
      const bool other = std::exchange(find_.region, region) != region;
      show();
      if (other && onFind) onFind(Phase::Change), onFind(Phase::End);
    };
    return &t;
  };
  findBrush_ = way("find-brush", "Brush", false,
                   "Paint over a sound to read which tracks are in it. Every drag paints anew; hold Shift to add to what is there. Alt + drag changes the brush's size.");
  findRegion_ = way("find-region", "Region", true, "Draw a loop around a sound to read which tracks are in it, or hold Shift and drag a box. A drag inside it moves it.");
  findSizeName_ = label("find-size-name", "Size");
  findSize_ = &add<DragBox>("find-size", spec(PaintSettings::kMinSize, PaintSettings::kMaxSize, find_.size, 1.0, 200.0, 0, "px"));
  findSize_->setInfo("Size", "The radius of the brush that finds, on the screen. Alt + drag in the picture changes it too.");
  findSize_->onGestureBegin = [this] {
    if (onFind) onFind(Phase::Begin);
  };
  findSize_->onChange = [this](double v) {
    find_.size = std::round(v);
    if (onFind) onFind(Phase::Change);
  };
  findSize_->onGestureEnd = [this] {
    if (onFind) onFind(Phase::End);
  };
  findSize_->onGestureCancel = [this] {
    find_.size = std::round(findSize_->value());
    if (onFind) onFind(Phase::Cancel);
  };
  wire(*threshold_, &PaintSettings::threshold, 1.0);
  wire(*strength_, &PaintSettings::strength, 1.0);
  wire(*strengthBox_, &PaintSettings::strength, 1.0);
  wire(*pass_, &PaintSettings::strength, 1.0);
  wire(*rub_, &PaintSettings::rub, 0.01);
  wire(*rubBox_, &PaintSettings::rub, 0.01);
  const auto turned = [this] {  // (it stands at a place of its way, not at a dB)
    settings_.strength = passDb(pass_->value());
    show();
  };
  pass_->onChange = [this, turned](double) {
    turned();
    turn(Phase::Change);
  };
  pass_->onGestureCancel = [this, turned] {
    turned();
    turn(Phase::Cancel);
  };
  wire(*width_, &PaintSettings::width, 1.0);
  wire(*range_, &PaintSettings::range, 1.0);
  wire(*slope_, &PaintSettings::slope, 1.0);
  wire(*size_, &PaintSettings::size, 1.0);
  wire(*softness_, &PaintSettings::softness, 0.01);
  answers_ = true, setAnswers(false);  // (nothing is selected yet, and the two say so)
}

void ToolStrip::turn(Phase p) {
  if (onSettings) onSettings(p);
}

void ToolStrip::wire(ValueControl& c, double PaintSettings::*field, double perUnit) {
  c.onGestureBegin = [this] { turn(Phase::Begin); };
  c.onChange = [this, field, perUnit](double v) {
    settings_.*field = v * perUnit;
    show();
    turn(Phase::Change);
  };
  c.onGestureEnd = [this] { turn(Phase::End); };
  c.onGestureCancel = [this, field, perUnit, &c] {
    settings_.*field = c.value() * perUnit;
    show();
    turn(Phase::Cancel);
  };
}

void ToolStrip::setMode(PlotMode m) {
  if (m != PlotMode::Find && (!whyNot(static_cast<size_t>(m)).empty() || !offered_[static_cast<size_t>(m)])) m = PlotMode::Find;
  if (m == mode_) return;
  mode_ = m;
  fitRoom();
  show();
  if (onMode) onMode(mode_);
}

void ToolStrip::setRefusal(std::string why) {
  if (why == refusal_) return;
  refusal_ = std::move(why);
  show();
  if (!refusal_.empty()) setMode(PlotMode::Find);
}
void ToolStrip::setRefusal(PlotMode m, std::string why) {
  std::string& own = own_[static_cast<size_t>(m)];
  if (m == PlotMode::Find || why == own) return;
  own = std::move(why);
  show();
  if (!own.empty() && mode_ == m) setMode(PlotMode::Find);
}
void ToolStrip::setHint(std::string hint) {
  if (hint == hint_) return;
  hint_ = std::move(hint);
  show();
}

void ToolStrip::setOffered(PlotMode m, bool on) {
  if (std::exchange(offered_[static_cast<size_t>(m)], on) == on) return;
  show();
  if (!on && m == mode_) setMode(PlotMode::Find);
}

void ToolStrip::setDynamicOffered(bool on) {
  if (std::exchange(dynamicOffered_, on) != on) show();
}

void ToolStrip::setDynamicThere(bool on, bool other) {
  dynamicThere_ = on;
  if (on || other) fitRoom();
}

void ToolStrip::fitRoom() {
  const bool room = needsRoom();
  if (std::exchange(roomForDynamic_, room) != room) invalidateLayout();
}

void ToolStrip::setKind(std::optional<uint32_t> type) {
  if (std::exchange(kind_, type) != type) show();
}

void ToolStrip::setPerPass(bool on) {
  if (std::exchange(perPass_, on) == on) return;
  strengthBox_->setInfo(on ? kPerPass : "Strength", on ? kPerPassHelp : strength_->info().body);
  show();
}

void ToolStrip::setAnswers(bool threshold, std::optional<EqChip::Text> sidechain, bool choose) {
  listensTo_->set(sidechain ? std::move(*sidechain)
                            : EqChip::Text{kNoSidechain, "What is drawn next acts when the sound that comes into the EQ is loud there. A line that is selected can listen to another track instead.",
                                           false, false});
  const bool says = std::exchange(answers_, threshold) != threshold, picks = std::exchange(listens_, choose) != choose;
  if (says) threshold_->setSpec(threshold_->spec());  // (its text: the number or Auto)
  if (says || picks) show();
}

void ToolStrip::setEq(std::optional<EqChip::Text> eq) {
  if (eq.has_value() != eq_->visible()) eq_->setVisible(eq.has_value()), invalidateArrange();
  if (eq) eq_->set(std::move(*eq));
}

void ToolStrip::setSettings(const PaintSettings& s) {
  if (s == settings_) return;
  settings_ = s;
  settings_.strength = std::clamp(s.strength, PaintSettings::kMinDb, PaintSettings::kMaxDb);
  settings_.width = std::clamp(s.width, PaintSettings::kMinWidth, PaintSettings::kMaxWidth);
  settings_.threshold = std::clamp(s.threshold, PaintSettings::kMinThreshold, 0.0);
  settings_.slope = std::clamp(s.slope, PaintSettings::kStageDb, PaintSettings::kMaxSlope);
  settings_.range = std::clamp(s.range, PaintSettings::kMinRange, PaintSettings::kMaxRange);
  show();
}

void ToolStrip::setFind(const FindSettings& f) {
  FindSettings to = f;
  to.size = std::clamp(std::round(f.size), PaintSettings::kMinSize, PaintSettings::kMaxSize);
  if (to == find_) return;
  find_ = to;
  show();
}

void ToolStrip::show() {
  const bool line = mode_ == PlotMode::EqLine, brush = mode_ == PlotMode::EqBrush, eq = line || brush, erase = erasing();
  for (size_t i = 0; i < 3; ++i) {
    tools_[i]->setOn(static_cast<size_t>(mode_) == i);
    tools_[i]->setVisible(offered_[i]);
    const std::string& why = whyNot(i);
    tools_[i]->setEnabled(i == 0 || why.empty());
    tools_[i]->setInfo(kNames[i], i != 0 && !why.empty() ? why : i == 0 || hint_.empty() ? std::string(kHelp[i]) : std::string(kHelp[i]) + " " + hint_);
  }
  eq_->setQuiet(!eq);
  // VS.42: the controls are those of the kind that is selected, or drawn next. A filter that is drawn over time is not dynamic.
  const uint32_t now = kind();
  const bool gains = doc::bandTypeHasGain(now), dabs = brush && (now == kBell || erase), can = gains && (now == kBell || !brush), dynamic = settings_.dynamic && can,
             answering = can && !erase;  // (the eraser takes both kinds)
  shape_->set(now), shape_->setVisible(eq);
  static_->setOn(!dynamic), dynamic_->setOn(dynamic);
  dynamic_->setInfo("Dynamic", can ? kDynamicHelp : gains ? "A shelf that is drawn over time is not dynamic. One over the whole song can be: EQ Line." : "Only what has a strength can be dynamic: a Bell or a shelf.");
  static_->setVisible(eq && dynamicOffered_), dynamic_->setVisible(eq && dynamicOffered_);
  cut_->setOn(!erase && !settings_.boost), boost_->setOn(!erase && settings_.boost), erase_->setOn(erase);
  strengthName_->setText(perPass_ && !erase ? kPerPass : "Strength");
  strength_->setValue(settings_.strength), strengthBox_->setValue(settings_.strength);
  if (passDb(pass_->value()) != settings_.strength) pass_->setValue(passAt(settings_.strength));
  width_->setValue(settings_.width);
  // (A line of the EQ's own Band Pass has half a stage's slope on either side, and is as wide as its Q lets it; one that is drawn is two filters.)
  const auto upTo = [](DragBox& c, double most) {
    if (c.spec().max == most) return;
    ValueSpec to = c.spec();
    to.max = most;
    c.setSpec(std::move(to));
  };
  const bool own = line && now == kBandPass;
  upTo(*slope_, own ? 0.5 * PaintSettings::kMaxSlope : PaintSettings::kMaxSlope);
  slope_->setValue(settings_.slope);
  upTo(*range_, own ? widestPass(static_cast<uint32_t>(std::lround(slope_->value() / (0.5 * PaintSettings::kStageDb)))) : PaintSettings::kMaxRange);
  range_->setValue(settings_.range);
  size_->setValue(settings_.size);
  softness_->setValue(100.0 * settings_.softness);
  threshold_->setValue(settings_.threshold);
  rub_->setValue(100.0 * settings_.rub), rubBox_->setValue(100.0 * settings_.rub);
  char text[32];
  if (erase) std::snprintf(text, sizeof text, "%.0f %%", 100.0 * settings_.rub);
  else std::snprintf(text, sizeof text, "%s%.1f dB", settings_.boost ? "+" : "\xE2\x88\x92", settings_.strength);
  if (strengthText_->text() != text) strengthText_->setText(text);
  for (Widget* w : {static_cast<Widget*>(cut_), static_cast<Widget*>(boost_), static_cast<Widget*>(strength_), static_cast<Widget*>(strengthBox_),
                    static_cast<Widget*>(strengthName_), static_cast<Widget*>(strengthText_)})
    w->setVisible(eq && gains);
  strength_->setVisible(eq && gains && !perPass_ && !erase), pass_->setVisible(eq && gains && perPass_ && !erase), strengthBox_->setVisible(eq && gains && !erase);
  strengthName_->setVisible(eq && (gains || erase)), strengthText_->setVisible(eq && (gains || erase));
  erase_->setVisible(brush), rub_->setVisible(erase), rubBox_->setVisible(erase);
  erase_->setStyle(gains ? ToggleStyle::Choice : ToggleStyle::Accent);  // (alone it is one that is switched on and off)
  static_->setEnabled(answering), dynamic_->setEnabled(answering);
  // (A shelf's Q is not worth a control: the wheel over its line has it.)
  const bool octaves = line && (now == kBell || (!gains && now > kBandPass)), range = eq && !erase && now == kBandPass, slope = eq && !erase && now <= kBandPass;
  widthName_->setVisible(octaves || range), width_->setVisible(octaves), range_->setVisible(range);
  slopeName_->setVisible(slope), slope_->setVisible(slope);
  sizeName_->setVisible(dabs), size_->setVisible(dabs);
  softnessName_->setVisible(dabs), softness_->setVisible(dabs);
  const bool listening = eq && dynamicOffered_ && dynamic && !erase;
  for (Widget* w : {static_cast<Widget*>(thresholdName_), static_cast<Widget*>(thresholdShort_), static_cast<Widget*>(threshold_), static_cast<Widget*>(listensTo_)}) w->setVisible(listening);
  threshold_->setEnabled(answers_), listensTo_->setEnabled(listens_);
  findBrush_->setOn(!find_.region), findRegion_->setOn(find_.region);
  findSize_->setValue(find_.size);
  findBrush_->setVisible(!eq), findRegion_->setVisible(!eq);
  findSizeName_->setVisible(!eq && !find_.region), findSize_->setVisible(!eq && !find_.region);
  if (!roomForDynamic_) fitRoom();  // (it can take a row more)
  invalidateArrange();
}

// Names before rows: numbers alone are only for a window in which the named controls do not even fit under the tools.
ToolStrip::Fit ToolStrip::fitOf(float width) const noexcept {
  const bool brush = offered_[2];
  const float first = width - free_, tools = toolsWidth(offered_[1], brush);
  const float lead = tools + kNamed.gap + kNamed.chip + kNamed.gap;
  const auto all = [&](uint8_t size) { return modes(*kSizes[size], dynamicOffered_) + controls(*kSizes[size], size < 2, brush); };
  Fit f;
  f.below = lead + all(1) > first;
  const float room = f.below ? width : first - lead;
  while (f.size < 2 && all(f.size) > room) ++f.size;
  f.wide = lead - kNamed.gap <= first;
  f.split = mode_ == PlotMode::EqBrush && all(2) > room;
  if (roomForDynamic_) {
    // (Closer rather than a row more.)
    uint8_t whole = f.size;
    while (whole < 2 && all(whole) + listening(*kSizes[whole]) > room) ++whole;
    f.own = whole == 2 && (f.named() || all(2) + listening(kBare) > room);
    if (!f.own) f.size = whole;
  }
  return f;
}

float ToolStrip::least() noexcept { return toolsWidth(true, true) + kBare.gap + kBare.chip; }

bool ToolStrip::findBelow(float width) const noexcept {
  return toolsWidth(offered_[1], offered_[2]) + kNamed.gap + kNamed.chip + kNamed.gap + kFindControls > width - free_;
}

int32_t ToolStrip::heightFor(int32_t width, float scale) const noexcept {
  const float wide = static_cast<float>(width) / scale;
  const int rows = mode_ == PlotMode::Find ? 1 + findBelow(wide) : fitOf(wide).rows();
  return rows * static_cast<int32_t>(std::lround(kH * scale));
}

void ToolStrip::arrange(LayoutPass& pass) {
  const IRect r = rect();
  const Fit fit = fitOf(static_cast<float>(r.w) / pass.scale());
  const Wide &lead = fit.wide ? kNamed : kBare, &w = *kSizes[fit.size], &last = fit.own ? kNamed : w;
  const int32_t row = pass.px(kH), h = pass.px(18.0f);
  int32_t y = r.y + (row - h) / 2;
  float x = 0.0f;  // logical: what is added up is rounded once
  // In reading order; what does not fit any more is left out rather than cut.
  auto put = [&](Widget& c, float width, float after) {
    if (!c.visible()) return;
    const int32_t a = r.x + pass.px(x), b = r.x + pass.px(x + width);
    const bool fits = b <= r.right();
    pass.place(c, {a, y, fits ? b - a : 0, fits ? h : 0});
    x += width + after;
  };
  auto none = [&](Widget& c) { pass.place(c, {r.x, r.y, 0, 0}); };
  put(*tools_[0], kFind, 0.0f);
  put(*tools_[1], kLine, 0.0f);
  put(*tools_[2], kBrush, 0.0f);
  x += lead.gap;
  put(*eq_, lead.chip, lead.gap);
  if (!eq_->visible()) x += lead.chip + lead.gap;  // (its place in the row is kept also while there is none)
  if (mode_ == PlotMode::Find ? findBelow(static_cast<float>(r.w) / pass.scale()) : fit.below) x = 0.0f, y += row;
  put(*findBrush_, kFindBrush, 0.0f);
  put(*findRegion_, kFindRegion, kNamed.gap);
  put(*findSizeName_, kSizeName, 2.0f);
  put(*findSize_, 48.0f, 0.0f);
  put(*static_, w.mode[0], 0.0f);
  put(*dynamic_, w.mode[1], w.gap);
  put(*shape_, w.shape, w.gap);
  put(*cut_, w.side[0], 0.0f);
  put(*boost_, w.side[1], erase_->visible() ? 0.0f : w.gap);
  put(*erase_, w.side[2], w.gap);
  Fader& slider = erasing() ? *rub_ : perPass_ ? *pass_ : *strength_;
  if (fit.named()) {
    none(*strengthBox_), none(*rubBox_);
    put(*strengthName_, kStrengthName, 2.0f);
    for (Fader* f : {strength_, pass_, rub_})
      if (f != &slider) none(*f);
    put(slider, w.slider, 6.0f);
    put(*strengthText_, kDb, w.gap);
    put(*widthName_, kWidthName, 2.0f);
  } else {
    for (Widget* c : {static_cast<Widget*>(strengthName_), static_cast<Widget*>(strength_), static_cast<Widget*>(pass_), static_cast<Widget*>(rub_), static_cast<Widget*>(strengthText_), static_cast<Widget*>(widthName_),
                      static_cast<Widget*>(sizeName_), static_cast<Widget*>(softnessName_), static_cast<Widget*>(slopeName_)})
      none(*c);
    DragBox& box = erasing() ? *rubBox_ : *strengthBox_;
    none(erasing() ? *strengthBox_ : *rubBox_);
    put(box, w.strength, w.gap);
  }
  put(*width_, w.width, w.gap);
  put(*range_, w.width, w.gap);
  if (fit.named()) put(*slopeName_, kSlopeName, 2.0f);
  put(*slope_, w.slope, w.gap);
  if (fit.split) x = 0.0f, y += row;
  if (fit.named()) put(*sizeName_, kSizeName, 2.0f);
  put(*size_, w.size, fit.named() ? 10.0f : 4.0f);
  if (fit.named()) put(*softnessName_, kSoftnessName, 2.0f);
  put(*softness_, w.softness, w.gap);
  if (fit.own && !fit.split) x = 0.0f, y += row;
  const bool spelled = &last != &kBare;
  none(spelled ? *thresholdShort_ : *thresholdName_);
  put(spelled ? *thresholdName_ : *thresholdShort_, last.thresholdName, 2.0f);
  put(*threshold_, last.threshold, 4.0f);
  put(*listensTo_, last.listensTo, 0.0f);
}

void ToolStrip::paint(PaintContext& ctx) {
  paintChoices(ctx, std::array<const Toggle*, 3>{tools_[0], tools_[1], tools_[2]});
  paintChoices(ctx, std::array<const Toggle*, 2>{findBrush_, findRegion_});
  paintChoices(ctx, std::array<const Toggle*, 2>{static_, dynamic_});
  if (cut_->visible()) paintChoices(ctx, std::array<const Toggle*, 3>{cut_, boost_, erase_});
}

}  // namespace pq::views::visualizer
