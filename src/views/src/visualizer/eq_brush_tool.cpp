#include "eq_brush_tool.h"

#include <immintrin.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <system_error>
#include <utility>

#include "../panel/cable_source.h"
#include "eq_marks.h"
#include "eq_shape.h"
#include "pq/core/fast_math.h"
#include "pq/document/commands.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/modules_eq.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/lines.h"

namespace pq::views::visualizer {

using namespace pq::ui;

namespace {

constexpr Rgba kCut = rgba(120, 175, 255), kBoost = rgba(255, 190, 90), kErase = rgba(240, 240, 240), kHalo = rgba(0, 0, 0, 130);
Rgba colourOf(double db) noexcept { return db < 0.0 ? kCut : kBoost; }

double pxPerOct(const PlotMap& map) noexcept {
  return static_cast<double>(dsp::sourceRowOf(40.0f) - dsp::sourceRowOf(20.0f)) / (map.row1 - map.row0) * std::max(1, map.rect.h);
}
double octavesOfRows(double rows) noexcept { return rows / static_cast<double>(dsp::sourceRowOf(40.0f) - dsp::sourceRowOf(20.0f)); }

IRect boxOf(double x0, double y0, double x1, double y1) noexcept {
  const auto i = [](double v) { return static_cast<int32_t>(std::clamp(v, -1.0e6, 1.0e6)); };
  const int32_t a = i(std::floor(x0)), b = i(std::floor(y0));
  return {a, b, i(std::ceil(x1)) - a, i(std::ceil(y1)) - b};
}
// The columns over [from, to], the whole height.
IRect columnsOf(double from, double to, const PlotMap& map, double margin) noexcept {
  return boxOf(map.xOf(from) - margin, map.rect.y, map.xOf(to) + margin, map.rect.bottom());
}

RowGainPtr shapeOf(const std::optional<doc::PaintEq>& eq, double rate) { return eq ? std::make_shared<const EqShape>(*eq, rate) : nullptr; }

}  // namespace

EqBrushTool::EqBrushTool(ViewContext& ctx, ToolStrip& strip) : ctx_(ctx), strip_(strip) {
  ctx_.store().setLateEdits(this);
  devices_ = ctx_.observe([this](uint32_t bits) {
    if ((bits & view_change::kDevices) != 0) recall();
  });
}

EqBrushTool::~EqBrushTool() {
  silence();  // (a window that is closed has seen to it before: closed())
  if (ctx_.store().lateEdits() == this) ctx_.store().setLateEdits(nullptr);
  recall();
}

// ---- the document ----------------------------------------------------------------------------------------------------------

void EqBrushTool::setTarget(const doc::PaintTarget& t) {
  if (t == target_) return;
  const bool had = std::exchange(target_, t).track.valid(), has = t.track.valid();  // (first: what follows tells the window, and that asks for this track again)
  (void)cancel();
  if (selected_) select(nullptr);
  if (has != had) {
    PaintSettings& keep = had ? mine_ : lines_;
    keep = strip_.settings();
    PaintSettings to = has ? mine_ : lines_;
    to.shape = keep.shape, to.slope = keep.slope, to.range = keep.range;  // (VS.42: one choice for both tools)
    strip_.setSettings(to);
  }
  if (has && !had) strip_.setKind(std::nullopt), answer();  // (a line may have been selected: the strip is the brush's now)
  if (!has && had) strip_.setPerPass(false), strip_.setKind(std::nullopt);
  hover_.reset();
  documentChanged();
  showPaint();  // (strokes that wait show on their own track)
}

void EqBrushTool::setTime(const LaneTime& t) {
  if (t == time_) return;
  time_ = t;
  redraw();
}

void EqBrushTool::documentChanged() {
  if (live_) {
    if (own_) return;  // (what is under the stroke is what it was)
    if (const doc::Snapshot& now = ctx_.store().stepBase(); now != live_->base) live_->under = live_->base = now;  // (else another track is shown, and that is all)
    live_->eq = doc::paintEq(*live_->under, target_);
  }
  const doc::PaintEq* now = !live_ ? ctx_.paintEq(target_) : live_->eq ? &*live_->eq : nullptr;
  const auto one = [](const doc::PaintBand& a, const doc::PaintBand& b) { return a.id == b.id && a.strokes == b.strokes; };
  if (now == nullptr ? !eq_ : eq_ && *now == *eq_ && now->id == eq_->id && std::equal(now->bands.begin(), now->bands.end(), eq_->bands.begin(), eq_->bands.end(), one)) return;
  if (open_ && !own_ && eq_ && (!now || now->id != eq_->id)) {  // the EQ is gone with the stroke that the strip is changing (as EqLines has it)
    if (lost) lost();
    (void)cancel();
    return documentChanged();
  }
  if (now != nullptr) eq_ = *now;
  else eq_.reset();
  strokes_ = eq_ ? doc::paintedStrokes(*eq_) : std::vector<doc::PaintedStroke>{};
  // The same strokes as before, with the values they have now; gone: none.
  const auto again = [&](std::optional<doc::PaintedStroke>& s) {
    if (!s) return;
    const auto it = std::find_if(strokes_.begin(), strokes_.end(), [&](const doc::PaintedStroke& o) { return o.same(*s); });
    if (it != strokes_.end()) s = *it;
    else s.reset();
  };
  const bool had = selected_.has_value();
  again(selected_);
  if (had) answer();
  again(hover_);
  if (state_ == State::Drawing) is_ = shapeOf(eq_, ctx_.sampleRate()), showPath();
  if (!selected_ && (state_ == State::Pressed || state_ == State::Moving)) (void)cancel();
  if (stroke_ != nullptr && stroke_->erases > 0.0 && !eq_) (void)cancel();  // (nothing is left to erase)
  overLine_ = {};
  if (eraser() != nullptr) {  // (somebody else's edit, under it)
    erased_ = eq_ ? std::make_shared<const EqShape>(*eq_, ctx_.sampleRate()) : nullptr;
    showPaint();
  }
  redraw();
}

// VS.49: at the pointer what the first sentence says, or `word`: the status line is far from where one paints.
void EqBrushTool::refuse(std::string_view label, const std::string& why, std::string_view word, const Waiting* waited) {
  ctx_.setStatus(std::string(label) + ": " + why);
  // (It does not wait any more. Those that do were painted after it, and the pointer is where the last of them ended.)
  if (waited != nullptr && (state_ != State::Idle || vain_ || !waiting_.empty() || !word_.empty() || waited->target.track != target_.track)) return;
  word_ = word.empty() ? why.substr(0, why.find_first_of(".:")) : std::string(word);
  wordAt_ = pointer_;
  if (wordChanged) wordChanged();
}

void EqBrushTool::hush() {
  if (word_.empty()) return;
  word_.clear();
  if (wordChanged) wordChanged();
}

const doc::Project& EqBrushTool::settled() {
  const doc::Snapshot& all = ctx_.settledDoc();
  hush();  // (said of one of them)
  return *all;
}

bool EqBrushTool::dispatch(const doc::ops::EditResult& r, const char* label, const Waiting* waited, StrokeMade* made) {
  if (!r.ok()) return refuse(label, r.error().message, {}, waited), false;
  if (r->empty()) return true;
  const bool heard = waited != nullptr && isLive(*waited);
  const bool had = target_.eq.valid() && doc::findDevice(heard ? *live_->under : *ctx_.doc(), target_.eq).device != nullptr;
  const ViewContext::NoTouch still(ctx_);  // (a new band's knobs, while automation is recorded: no lanes but the stroke's)
  own_ = true;
  std::shared_ptr<const doc::CablePlan> before;  // of the document as it is
  if (made != nullptr) before = ctx_.setNext(made->applied->after, ctx_.deviceLibrary(), std::move(made->plan), std::move(made->lowered));  // (recall(): that library made them)
  if (heard) {
    Status last = made != nullptr ? ctx_.store().dispatchReplacing(std::move(*made->applied)) : ctx_.store().dispatchReplacing(r->command);
    if (last.ok()) live_.reset(), last = ctx_.store().commitLate(waited->place, doc::label(r->command));  // (reset first: with the gesture's end the picture is of what is there)
    if (last.ok() && had && !r->devices.empty() && doc::findDevice(*ctx_.doc(), target_.eq).device == nullptr) {
      target_ = {target_.track, r->devices.front(), target_.fresh};
      if (onEq) onEq(target_);
    }
    own_ = false;
    if (before != nullptr) freeAway(std::move(before));
    if (last.ok()) documentChanged();
    else refuse(label, last.error().message, {}, waited);
    return last.ok();
  }
  const Status st = made != nullptr     ? ctx_.store().dispatchLate(std::move(*made->applied), waited->place)
                    : waited != nullptr ? ctx_.store().dispatchLate(r->command, waited->place)
                                        : ctx_.store().dispatch(r->command);
  if (st.ok()) {
    // VS.46: what is in hand was put into the EQ before it.
    if (had && !r->devices.empty() && doc::findDevice(*ctx_.doc(), target_.eq).device == nullptr) {
      target_ = {target_.track, r->devices.front(), target_.fresh};
      if (onEq) onEq(target_);
    }
    documentChanged();  // (the window tells it too; not everybody has a window)
  }
  own_ = false;
  if (before != nullptr) freeAway(std::move(before));  // (nobody asks for it any more)
  if (!st.ok()) refuse(label, st.error().message, {}, waited);
  return st.ok();
}

// A plan is as many small objects as the song has cables and blocks: 1 to 2 ms, in the very frame the stroke lands in.
void EqBrushTool::freeAway(std::shared_ptr<const doc::CablePlan> plan) {
  try {
    dropped_.push_back(std::async(std::launch::async, [plan = std::move(plan)]() mutable {
      plan.reset();  // (here: what the future keeps of this goes where that does)
      return StrokeMade{};
    }));
  } catch (const std::system_error&) {  // no thread to be had: it went here
  }
}

// VS.24: who paints a stroke, or moves or changes one, is to hear it: where a control of a painted band was moved by hand (in the circuit,
// by a mapped controller) its strokes are off, and are on again now. All of this EQ's, as which band a stroke is in is nobody's business;
// the user's own bands and automation stay as they are.
void EqBrushTool::letStrokesOn(const doc::PaintTarget& t) {
  if (!ctx_.anyAutomationOverridden()) return;
  const doc::PaintEq* eq = ctx_.paintEq(t);
  if (eq == nullptr) return;
  std::vector<doc::ParamRef> lanes;
  for (const doc::PaintBand& b : eq->bands)
    if (b.strokes)
      for (const doc::PaintParam* p : {&b.gain, &b.frequency, &b.q, &b.threshold})
        if (p->lane) lanes.push_back(p->lane->param);
  if (ctx_.reenableAutomation(lanes)) ctx_.setStatus("EQ Brush: the strokes of this EQ are on again. They were off since a control of theirs was moved by hand.");
}

const doc::PaintedStroke* EqBrushTool::strokeUnder(Vec2 p, const PlotMap& map) const noexcept {
  return eq_ ? doc::strokeAt(*eq_, strokes_, map.tickAt(p.x), static_cast<double>(map.hzAt(p.y))) : nullptr;
}

void EqBrushTool::hoverStroke(const doc::PaintedStroke* s) {
  if (s == nullptr ? !hover_ : hover_ && hover_->same(*s)) return;
  if (s != nullptr) hover_ = *s;
  else hover_.reset();
  redraw();
}

// What the strip says of the stroke that is selected: its strength is all of its dB, its threshold can be set, and what its bands listen
// to is told. None: the strength is that of one pass again, and the eraser is in hand if it was.
void EqBrushTool::answer() {
  if (const Says now = selected_ ? Says::Stroke : strip_.settings().shape != kBell ? Says::Shelf : Says::Pass; now != says_) {
    PaintSettings to = strip_.settings();
    if (says_ != Says::Stroke) (says_ == Says::Pass ? pass_ : shelf_) = to.strength;
    says_ = now;
    if (now != Says::Stroke) {
      to.strength = now == Says::Pass ? pass_ : shelf_;
      if (std::exchange(rubs_, false)) to.erase = true;
      strip_.setSettings(to);
    }
  }
  strip_.setPerPass(target_.track.valid() && says_ == Says::Pass);
  if (!selected_ || !selected_->threshold()) return strip_.setAnswers(false);
  panel::CableSourceText from;
  if (eq_)
    for (const doc::PaintBand& b : eq_->bands)  // (all of its bands listen to the same)
      if (b.id == selected_->parts.front().band) from = panel::cableSourceText(*ctx_.doc(), ctx_.deviceLibrary(), b.sidechain, {});
  strip_.setAnswers(true, EqChip::Text{from.any ? from.text : std::string(ToolStrip::kNoSidechain),
                                       from.any ? "The stroke that is selected acts when " + from.text + " is loud there: the sidechain that was picked in the EQ's panel for the band it is in."
                                                : std::string("The stroke that is selected acts when the sound that comes into the EQ is loud there."),
                                       false, from.any});
}

void EqBrushTool::select(const doc::PaintedStroke* s) {
  const std::optional<double> threshold = s != nullptr ? s->threshold() : std::nullopt;
  if (s == nullptr) {
    const bool had = std::exchange(selected_, std::nullopt).has_value();
    if (target_.track.valid()) strip_.setKind(std::nullopt);
    answer();
    if (had) redraw();
    return;
  }
  selected_ = *s;
  answer();
  const uint32_t type = eq_ ? doc::strokeType(*eq_, *selected_) : kBell;
  strip_.setKind(type);
  PaintSettings to = strip_.settings();
  rubs_ = rubs_ || to.erase, to.erase = false;
  if (doc::bandTypeHasGain(type)) {
    to.boost = selected_->db() > 0.0;
    to.strength = std::clamp(std::fabs(selected_->db()), PaintSettings::kMinDb, PaintSettings::kMaxDb);
  } else {
    to.slope = PaintSettings::kStageDb * stagesOf(*selected_);
    if (const std::optional<doc::EqPath> path = doc::bandPassOf(*eq_, *selected_)) to.range = path->width;
  }
  if (type == kBell) to.dynamic = threshold.has_value();
  if (threshold) to.threshold = *threshold;
  strip_.setSettings(to);
  redraw();
}

// Of the strokes that lie where `was` lies, moved: the one that is nearest to it in pitch.
void EqBrushTool::selectNear(const doc::PaintedStroke& was, Ticks by, double octaves, bool dynamic) {
  const doc::PaintedStroke* now = nullptr;
  double best = 1e300;
  for (const doc::PaintedStroke& s : strokes_) {
    // (More parts: where another one begins and ends too, the two are one stroke.)
    if (s.from != was.from + by || s.to != was.to + by || s.parts.size() < was.parts.size() || s.threshold().has_value() != dynamic) continue;
    for (const doc::PaintedStroke::Part& p : s.parts)
      if (const double d = std::fabs(std::log2(p.hz / was.parts[0].hz) - octaves); d < best) best = d, now = &s;
  }
  select(now);
}

std::vector<double> EqBrushTool::thresholdsOf(const doc::PaintTarget& t, const doc::BrushFit& fit) const {
  return thresholdsFor ? thresholdsFor(t, fit) : std::vector<double>(fit.tracks.size(), doc::kBandThresholdDb);
}

void EqBrushTool::setSelecting(bool on) {
  if (on == selecting_) return;
  selecting_ = on;
  if (!selecting()) hoverStroke(nullptr);
  redraw();
}

void EqBrushTool::show(RowGainPtr p) {
  if (p == preview_) return;
  preview_ = std::move(p);
  if (previewChanged) previewChanged();
}

// ---- the strip ---------------------------------------------------------------------------------------------------------------

void EqBrushTool::end(bool keep) {
  if (!std::exchange(open_, false)) return;
  if (ctx_.store().inGesture())  // (else another project was opened: it went with the old one)
    if (const Status st = keep ? ctx_.store().commitGesture() : ctx_.store().cancelGesture(); !st.ok()) ctx_.setStatus(st.error().message);
  documentChanged();
}

bool EqBrushTool::opened(const char* label) {
  if (open_) return true;
  if (ctx_.store().inGesture() || !ctx_.store().beginGesture(label).ok()) return false;  // (strokes that wait land first)
  open_ = true;
  return selected_.has_value();
}

uint32_t EqBrushTool::stagesOf(const doc::PaintedStroke& s) const noexcept {
  if (eq_ && !s.parts.empty())
    for (const doc::PaintBand& b : eq_->bands)
      if (b.id == s.parts.front().band) return b.stages;
  return 1;
}

void EqBrushTool::shapePicked() {
  if (state_ != State::Idle) return;
  notches_ = 0.0;
  rubs_ = false, overLine_ = {};  // (it is to be drawn: the eraser is put down)
  select(nullptr);
  redraw();  // (what the pointer shows)
}

// VS.42: the selected stroke is a filter without a gain: its slope, a Band Pass' width.
void EqBrushTool::turnFilter(uint32_t type) {
  const PaintSettings now = strip_.settings();
  const doc::PaintedStroke was = *selected_;
  std::optional<doc::EqPath> path = type == kBandPass ? doc::bandPassOf(*eq_, was) : std::nullopt;
  if (path && std::fabs(path->width - now.range) >= 0.005) {
    if (!opened("EQ Stroke Width")) return;
    path->width = now.range, path->stages = now.stages();
    if (!dispatch(doc::ops::paintPath(*ctx_.doc(), ctx_.store().ids(), target_, *path), "EQ Stroke Width")) return;
  } else {
    if (now.stages() == stagesOf(was) || !opened("EQ Stroke Slope")) return;
    if (!dispatch(doc::ops::setStrokeStages(*ctx_.doc(), ctx_.store().ids(), target_, was, now.stages()), "EQ Stroke Slope")) return;
  }
  selectNear(was, 0, 0.0, false);
  letStrokesOn(target_);
}

void EqBrushTool::settingsTurned(ToolStrip::Phase p) {
  redraw();  // (the ring)
  if (p == ToolStrip::Phase::End || p == ToolStrip::Phase::Cancel) {
    end(p == ToolStrip::Phase::End);
    return;
  }
  if (strip_.settings().erase && selected_) select(nullptr);  // (it is no kind of stroke)
  // (nothing selected: only the next stroke's; the store's gesture begins with the first change)
  if (p == ToolStrip::Phase::Begin || !selected_ || state_ != State::Idle) return;
  if (const uint32_t type = strip_.kind(); !doc::bandTypeHasGain(type)) return turnFilter(type);
  const PaintSettings& now = strip_.settings();
  const double db = now.db();
  const std::optional<double> threshold = selected_->threshold();
  const bool strength = std::fabs(selected_->db() - db) >= 0.01, kind = strip_.kind() == kBell && now.dynamic != threshold.has_value();
  if (!strength && !kind && !(threshold && std::fabs(*threshold - now.threshold) >= 0.01)) return;
  if (!opened("EQ Stroke Strength")) return;
  if (strength) {
    if (dispatch(doc::ops::setStrokeDb(*ctx_.doc(), ctx_.store().ids(), target_, *selected_, db), "EQ Stroke Strength")) letStrokesOn(target_);
    return;
  }
  const doc::PaintedStroke was = *selected_;
  std::vector<double> to;
  if (now.dynamic) {
    doc::BrushFit fit{was.from, was.to, {}};
    for (const doc::PaintedStroke::Part& part : was.parts) {
      if (threshold) to.push_back(std::clamp(part.threshold.value_or(*threshold) + now.threshold - *threshold, doc::kBandThresholdMinDb, 0.0));
      else  // (as a stroke that stands where it is the loudest)
        fit.tracks.push_back({{{was.from, static_cast<float>(doc::paintPosition(doc::BandRole::Frequency, part.hz)), 0.0f, {}}},
                              {{was.from, static_cast<float>(doc::paintPosition(doc::BandRole::Q, part.q)), 0.0f, {}}},
                              {{was.from, static_cast<float>(doc::paintPosition(doc::BandRole::Gain, part.db)), 0.0f, {}}}});
    }
    if (kind) to = thresholdsOf(target_, fit);
  }
  if (dispatch(doc::ops::setStrokeThreshold(*ctx_.doc(), ctx_.store().ids(), target_, was, to), "EQ Stroke Threshold")) selectNear(was, 0, 0.0, now.dynamic), letStrokesOn(target_);
}

// ---- the brush ---------------------------------------------------------------------------------------------------------------

doc::EqBrush EqBrushTool::brushAt(const PlotMap& map) const noexcept {
  const PaintSettings& s = strip_.settings();
  const double r = s.size * map.scale, back = std::max(doc::EqBrush{}.back, kPass / s.size);
  if (s.erase) return doc::eraserBrush(r * map.ticksPerPx, r / pxPerOct(map), s.softness, back);
  return {r * map.ticksPerPx, r / pxPerOct(map), s.softness, s.db(), back};
}

Rgba EqBrushTool::ringColour() const noexcept { return erasing() ? kErase : colourOf(strip_.settings().db()); }

// ---- the eraser ----------------------------------------------------------------------------------------------------------------

const GrowingStroke* EqBrushTool::eraser() const noexcept {
  if (stroke_ != nullptr) return stroke_->erases > 0.0 ? stroke_.get() : nullptr;
  for (const Waiting& w : waiting_)
    if (w.stroke->erases > 0.0 && w.target.track == target_.track) return w.stroke.get();
  return nullptr;
}

const doc::PaintBand* EqBrushTool::lineUnder(Vec2 p, const PlotMap& map) const noexcept {
  if (!eq_ || !eq_->active || marks == MarkLook::Off) return nullptr;
  const doc::PaintBand* out = nullptr;
  float best = kGrab * map.scale;
  for (const doc::PaintBand& b : eq_->bands) {
    if (b.strokes || !b.active || !b.still() || (doc::bandTypeHasGain(b.type) && std::fabs(b.gain.at(0.0)) < 0.05)) continue;
    if (const float d = std::fabs(map.yOfHz(static_cast<float>(b.frequency.at(0.0))) - p.y); d <= best) best = d, out = &b;
  }
  return out;
}

EqBrushTool::Lit EqBrushTool::litAt(Vec2 p, const PlotMap& map) const noexcept {
  if (const doc::PaintBand* const line = lineUnder(p, map); line != nullptr) return {line->id == overLine_ ? line : nullptr, nullptr};
  const doc::PaintedStroke* const s = hover_ ? strokeUnder(p, map) : nullptr;
  return {nullptr, s != nullptr && hover_->same(*s) ? s : nullptr};
}

// The button was let go where it was pressed: the whole line or stroke that was lit there goes. False: none was, or it is not there any more;
// what lies under the brush is erased.
bool EqBrushTool::clicked() {
  const doc::DeviceId line = std::exchange(clickLine_, {});
  const std::optional<doc::PaintedStroke> stroke = std::exchange(clickStroke_, std::nullopt);
  if (swept_ || stroke_->mask.to() - stroke_->mask.from() > 3.0 * stroke_->mask.brush().radiusTicks) return false;  // (the song ran on under it)
  const bool aLine = line.valid() && eq_ && std::any_of(eq_->bands.begin(), eq_->bands.end(), [&](const doc::PaintBand& b) { return b.id == line && !b.strokes; });
  const auto s = std::find_if(strokes_.begin(), strokes_.end(), [&](const doc::PaintedStroke& o) { return stroke && o.same(*stroke); });
  if (!aLine && s == strokes_.end()) return false;
  stroke_.reset();
  if (aLine) {
    doc::ops::PaintBandEdit gone;
    gone.band = line, gone.remove = true;
    (void)dispatch(doc::ops::paintBands(settled(), ctx_.store().ids(), target_, std::span(&gone, 1), "Remove EQ Line"), "Remove EQ Line");
  } else {
    remove(*s);
  }
  showPaint();
  redraw();
  return true;
}

IRect EqBrushTool::ringRect(Vec2 p, const PlotMap& map) const noexcept {
  if (draws()) return pathHandRect(map, p, strip_.settings());
  const double r = strip_.settings().size * map.scale + 3.0 * map.scale;
  return boxOf(p.x - r, p.y - r, p.x + r, p.y + r);
}

void EqBrushTool::ringTo(std::optional<Vec2> p, const PlotMap& map) {
  if (ring_ && p && ring_->x == p->x && ring_->y == p->y) return;
  if (damage) {
    if (ring_) damage(ringRect(*ring_, map));
    if (p) damage(ringRect(*p, map));
  }
  ring_ = p;
}

void EqBrushTool::resize(double size, double softness, const PlotMap& map) {
  PaintSettings s = strip_.settings();
  if (ring_ && damage) damage(ringRect(*ring_, map));
  s.size = std::clamp(size, PaintSettings::kMinSize, PaintSettings::kMaxSize);
  s.softness = std::clamp(softness, 0.0, 1.0);
  strip_.setSettings(s);
  if (ring_ && damage) damage(ringRect(*ring_, map));
}

// ---- a line (VS.42) ------------------------------------------------------------------------------------------------------------

bool EqBrushTool::beginPath(const PointerEvent& e, const PlotMap& map) {
  finish(), hush();  // (its line goes over the strokes that are there: all of them)
  // Before anything is drawn in vain: is there room for it here?
  const PaintSettings& s = strip_.settings();
  const double at = std::max(0.0, map.tickAt(e.pos.x)), hz = std::clamp(static_cast<double>(map.hzAt(e.pos.y)), doc::kPathLowHz, doc::kPathHighHz);
  if (const doc::PathTry would = doc::tryPath(eq_, pathWith(s, {{{at, hz}, {at + static_cast<double>(2 * doc::kPathLeast), hz}}})); !would.why.empty()) {
    refuse(kLabel, would.why);
    return false;
  }
  hover_.reset();
  is_ = shapeOf(eq_, ctx_.sampleRate());
  pen_.down(e.pos, map);
  state_ = State::Drawing;
  return true;
}

// What the EQ would be with the line as it is now. Once a frame, whatever the mouse reports.
void EqBrushTool::showPath() {
  due_ = false;
  doc::PathTry would = doc::tryPath(eq_, pathWith(strip_.settings(), pen_.pieces()));
  if (!would.why.empty()) refuse(kLabel, would.why);
  else hush();
  will_ = std::move(would.eq);
  show(will_ ? std::make_shared<const GainInstead>(shapeOf(will_, ctx_.sampleRate()), is_) : nullptr);
  redraw();
}

void EqBrushTool::finishPath() {
  will_.reset(), is_.reset();
  due_ = false;
  const std::string label = "Draw " + shapeName(strip_.settings().shape);
  const doc::ops::EditResult r = doc::ops::paintPath(settled(), ctx_.store().ids(), target_, pathWith(strip_.settings(), pen_.pieces()));
  if (dispatch(r, label.c_str())) {
    if (r->empty()) {
      refuse(label, "hold the button and draw along the song. The line is where the filter is at each moment.", "Hold the button and draw along the song");
    } else {
      doc::PaintTarget t = target_;
      if (!r->devices.empty()) took(r->devices.front(), t);
      letStrokesOn(t);
    }
  }
  showPaint();
  redraw();
}

// ---- paint -------------------------------------------------------------------------------------------------------------------

void EqBrushTool::paintTo(const PointerEvent& e, const PlotMap& map) {
  doc::BrushMask& mask = stroke_->mask;
  const double reach = mask.brush().radiusTicks, back = mask.brush().back * reach;
  bool leapt = std::exchange(run_, map.run) != map.run;  // (the picture says so itself)
  // The hand went over a loop's seam: on the side where it is now it comes from there, as it went.
  const int64_t over = map.turn - std::exchange(turn_, map.turn);
  if (over == 1 && std::isfinite(map.begins)) heldTick_ -= map.before;
  else if (over == -1 && std::isfinite(map.ends)) heldTick_ -= map.after;
  else if (over != 0) leapt = true;
  const float x = std::clamp(e.pos.x, static_cast<float>(map.rect.x), static_cast<float>(map.rect.right()));
  const float y = std::clamp(e.pos.y, static_cast<float>(map.rect.y), static_cast<float>(map.rect.bottom()));
  const double to = map.heardAt(x), hz1 = static_cast<double>(map.hzAt(y));
  // It was where there is no land (in 3D), and has come back in another place: what lies between was not painted.
  if (std::exchange(gone_, false) && (std::fabs(to - heldTick_) > back || std::fabs(std::log2(hz1 / heldHz_)) > mask.brush().back * mask.brush().radiusOct)) leapt = true;
  // The picture may go on under the pointer while the song plays (an event need not mean that the pointer moved): that is a way painted
  // like any other, each place once. Where the song leaps (a place is clicked, a page is turned) nothing was gone over: what the brush is put
  // down on there is another pass.
  const double went = leapt ? 0.0 : map.heardAt(heldX_) - heldTick_;
  wentBack_ = went < 0.0 ? wentBack_ - went : 0.0;
  const bool glides = wentBack_ > back;
  if (leapt || glides || went > kLeap * map.ticksPerPx * map.rect.w) mask.lift(), came_ = false;
  const double from = came_ ? heldTick_ : to, hz0 = came_ ? heldHz_ : hz1;
  heldX_ = x, heldTick_ = to, heldHz_ = hz1;
  if (glides) return;
  came_ = true;
  bool more = false;
  // The part of the way from which the ring reaches into the ticks [a, b] of round `turn` of a loop, which is `by` further on in the song. This
  // round and the ones beside it have a pen each: where the ring lies over the seam both sides are painted at once, and each place has one pass,
  // also when the hand goes on over it. Up to the song's start, no further.
  const auto part = [&](double a, double b, double by, int64_t turn) {
    constexpr int64_t kPens = doc::BrushMask::kPens;
    const int pen = static_cast<int>((turn % kPens + kPens) % kPens);
    if (std::exchange(penTurn_[static_cast<size_t>(pen)], turn) != turn) mask.lift(pen);
    a = std::max(a - reach, map.time.heard(0.0) - by), b += reach;
    if (std::max(from, to) >= a && std::min(from, to) <= b) {
      const bool heard = live_ && live_->stroke == stroke_;
      for (const double t : {std::clamp(from, a, b), std::clamp(to, a, b)}) {
        const double at = std::max(0.0, map.time.lane(t + by));
        if (heard) live_->bells.moves(mask, at, pen);
        mask.moveTo(at, from == to ? hz1 : hz0 * std::pow(hz1 / hz0, (t - from) / (to - from)), pen);
      }
      if (const doc::BrushMask::Range r = mask.takeChanged(); r.to > r.from) {
        if (heard) live_->bells.painted(r);
        const TickSpan now = stroke_->step(r);
        if (damage) damage(columnsOf(now.from, now.to, map, cell_ + 1.0));  // (a cell of the tint may reach out of it)
        more = true;
      }
    }
    if (to < a - back || to > b + back) mask.lift(pen);  // (it is gone from there: when it comes again that is another pass)
  };
  if (map.begins > -HUGE_VAL) part(-HUGE_VAL, map.begins, map.before, map.turn - 1);
  if (map.ends < HUGE_VAL) part(map.ends, HUGE_VAL, map.after, map.turn + 1);
  part(map.begins, map.ends, 0.0, map.turn);
  if (more) showPaint();
  if (more && !deaf_ && !(stroke_->erases > 0.0) && turnWanted) turnWanted();  // (hear)
}

// Everything painted on this track that is not in the document. (With an eraser there is nothing else: Down.)
void EqBrushTool::showPaint() {
  if (const GrowingStroke* const e = eraser(); e != nullptr) {
    if (erased_ == nullptr || e->mask.empty()) return show(nullptr);
    std::shared_ptr<const GrowingStroke> of = stroke_;
    for (const Waiting& w : waiting_)
      if (w.stroke.get() == e) of = w.stroke;
    auto now = std::make_shared<const ErasedGain>(std::move(of), erased_);
    if (preview_ == nullptr || !now->differs(*preview_).empty()) show(std::move(now));
    return;
  }
  std::vector<std::shared_ptr<const GrowingStroke>> strokes;
  for (const Waiting& w : waiting_)
    if (w.target.track == target_.track && !w.stroke->dynamic) strokes.push_back(w.stroke);
  if (stroke_ != nullptr && !stroke_->dynamic) strokes.push_back(stroke_);
  if (strokes.empty()) return show(nullptr);
  auto now = std::make_shared<const BrushGain>(strokes);
  if (preview_ == nullptr || !now->differs(*preview_).empty()) show(std::move(now));
}

void EqBrushTool::finishPaint() {
  if (stroke_->mask.empty()) return stroke_.reset(), showPaint();  // (all of it before the song's start: it was never heard. What is, is the one before it)
  Waiting& w = waiting_.emplace_back();
  w.stroke = std::exchange(stroke_, nullptr), w.cell = cell_, w.target = target_, w.place = ctx_.store().nextPlace();
  if (waiting_.size() == 1) waitsSince_ = 0.0;
  if (isLive(w)) {  // (it is the only one: the gesture began when none waited)
    if (live_->step.valid()) live_->work->stop.store(true, std::memory_order_relaxed), dropped_.push_back(std::move(live_->step));
    if (!ctx_.store().leaveGesture().ok()) silence();
  }
  turn();  // (the clock starts with the next frame)
}

// ---- strokes that wait ---------------------------------------------------------------------------------------------------------

// Of a stroke for `t`, by what is heard where it ends up: VS.46: the EQ may be put into one before it.
std::vector<double> EqBrushTool::thresholdsAt(const doc::PaintTarget& t, const doc::BrushFit& fit) const {
  const std::optional<doc::PaintHome> home = live_ ? ctx_.trackEqs(*live_->under, t.track)->home(t) : ctx_.paintHome(t);  // (as the picture has it)
  return thresholdsOf(home ? doc::PaintTarget{t.track, home->eq.id, t.fresh} : t, fit);
}

// What was found for it is no use when the EQ is another one by now.
void EqBrushTool::upToDate(Waiting& w) {
  const doc::Snapshot& now = documentOf(w);
  if (w.in == now) return;
  std::optional<doc::PaintEq> eq = isLive(w) ? doc::paintEq(*now, live_->target) : eqOf(w.target);
  if (std::exchange(w.in, now) != nullptr && w.on == eq) return;
  w.on = std::move(eq);
  if (isLive(w)) w.rest = restOf(doc::paintEq(*live_->under, w.target));  // (its own one, whatever is shown by now, without the bands at rest: they are no others' doing)
  else w.rest = restOf(w.on);
  w.job.reset(), w.erase.reset(), w.found = false;
  w.fit = nullptr, w.thresholds.reset();
}

// Fitted over the strokes that are there now, with as many bands as the EQ has free. False: none is, the stroke is dropped.
bool EqBrushTool::start(Waiting& w, int quick) {
  upToDate(w);
  if (w.fit != nullptr || (quick == 0 && (w.job || w.erase))) return true;
  w.found = false;
  if (w.stroke->erases > 0.0) {
    w.erase.emplace(w.in, w.on, w.stroke->mask, w.stroke->erases, quick);
    return true;
  }
  w.job.emplace(*w.in, w.on, w.stroke->mask, w.stroke->dynamic, w.rest[w.stroke->dynamic ? 1 : 0], quick);
  if (w.job->room()) return true;
  noRoom(noRoomFor(w.on, *w.stroke));
  return false;
}

// What strokes left over that made the EQ what it is now; nothing when anything else had a hand in it.
EqBrushTool::Rests EqBrushTool::restOf(const std::optional<doc::PaintEq>& eq) const {
  if (eq)
    for (auto l = lefts_.rbegin(); l != lefts_.rend(); ++l)
      if (l->eq.id == eq->id && l->eq == *eq) return l->rest;
  return {};
}

void EqBrushTool::noRoom(const std::string& why) {
  const Waiting gone = std::move(waiting_.front());
  waiting_.erase(waiting_.begin());
  if (isLive(gone)) silence();
  showPaint();
  refuse(kLabel, why, {}, &gone);  // (last: the box at the pointer is read anew, and is without its paint by now)
  redraw();
}

// The first of them, on another thread.
void EqBrushTool::ask(Waiting& w) {
  upToDate(w);
  w.work = std::make_shared<StrokeWork>();
  StrokeJob job{documentOf(w), ctx_.store().ids(), targetOf(w), w.stroke, w.on, w.rest[w.stroke->dynamic ? 1 : 0], w.fit, w.thresholds, ctx_.deviceLibrary(), ctx_.viewLoweringShown(), w.work, heardOf(w.stroke)};
  try {
    w.made = std::async(std::launch::async, [job = std::move(job)] { return makeStroke(job); });
  } catch (const std::system_error&) {  // no thread to be had
    w.misses = kMisses;
  }
}

// What came of it, waiting for it if it is not through. True: the first of them does not wait any more, it is in the document or
// was refused.
bool EqBrushTool::take() {
  Waiting& w = waiting_.front();
  StrokeMade made = w.made.get();
  const doc::DocumentStore& store = ctx_.store();
  const bool same = made.document == documentOf(w);
  if (!made.noRoom.empty() && same) {
    noRoom(made.noRoom);
    return true;
  }
  if (made.fit != nullptr) w.fit = made.fit;
  if (made.applied && (isLive(w) ? store.takesStep(*made.applied) : store.takes(*made.applied))) {
    Waiting first = std::move(w);
    waiting_.erase(waiting_.begin());
    landed(std::move(first), *made.edit, &made);
    return true;
  }
  if (made.edit && !made.applied && same) {  // nothing to do, or refused
    Waiting first = std::move(w);
    waiting_.erase(waiting_.begin());
    landed(std::move(first), *made.edit, nullptr);
    return true;
  }
  if (made.fit != nullptr && !made.edit) {  // (a dynamic stroke: found, and now its thresholds)
    if (w.stroke->dynamic && !w.thresholds) w.thresholds = thresholdsAt(w.target, w.fit->fit);
  } else {
    ++w.misses;
  }
  return false;
}

// Another device library: what runs reads the one before. (Then the strokes are asked for again.)
void EqBrushTool::recall() {
  if (live_ && live_->step.valid()) {
    live_->work->stop.store(true, std::memory_order_relaxed);
    (void)live_->step.get();
    live_->asked = live_->laid;
  }
  for (Waiting& w : waiting_)
    if (w.made.valid()) w.work->stop.store(true, std::memory_order_relaxed);
  for (Waiting& w : waiting_)
    if (w.made.valid()) (void)w.made.get();
  dropped_.clear();  // (a future of std::async waits as it goes)
}

void EqBrushTool::turn(double now) {
  now_ = now;
  if (due_ && state_ == State::Drawing) showPath();
  if (state_ == State::Painting) hear();
  const auto more = [&] { if (turnWanted) turnWanted(); };
  std::erase_if(dropped_, [](std::future<StrokeMade>& f) { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
  if (waiting_.empty()) {
    if (!dropped_.empty()) more();  // (they hold a document)
    return;
  }
  // Those that take long breathe.
  if (waitsSince_ == 0.0) waitsSince_ = now;
  const double waited = now - waitsSince_ - kPatience;
  const float breath = waited > 0.0 ? 0.675f + 0.325f * static_cast<float>(std::cos(2.0 * std::numbers::pi * waited / kBreath)) : 1.0f;
  if (std::fabs(breath - breath_) > 0.06f) {
    breath_ = breath;
    redraw();
  }
  // VS.27: away from here. (While a gesture is open its document is no use: nothing goes in before the end of it.)
  const bool held = ctx_.store().inGesture();
  if (Waiting& first = waiting_.front(); first.made.valid()) {
    if (held || first.made.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return more();
    (void)take();
    if (waiting_.empty()) return;
  }
  if (Waiting& first = waiting_.front(); ctx_.backgroundEdits() && turnMs < kNoLimit && first.misses < kMisses && !first.job && !first.erase) {
    if (!held || first.fit == nullptr) ask(first);
    return more();
  }
  if (!start(waiting_.front())) {
    if (!waiting_.empty()) more();
    return;
  }
  Waiting& w = waiting_.front();
  if (!w.found && w.fit == nullptr) {
    const auto from = std::chrono::steady_clock::now();
    w.found = w.erase ? w.erase->step(turnMs) : w.job->step(turnMs);
    // (The edit takes its time too: it has a turn of its own unless this one was short.)
    if (!w.found || std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count() > 0.5 * turnMs) return more();
  }
  if (held) return more();
  land();
  if (!waiting_.empty()) more();
}

// The first of them into the document.
void EqBrushTool::land() {
  Waiting w = std::move(waiting_.front());
  waiting_.erase(waiting_.begin());
  if (w.fit == nullptr) {
    StrokeFound found;
    if (w.erase) found.erased = w.erase->take();
    else found.fit = w.job->take(), found.under = w.job->under(), found.folded = w.job->folded();
    w.fit = std::make_shared<const StrokeFound>(std::move(found));
  }
  if (w.stroke->dynamic && !w.thresholds) w.thresholds = thresholdsAt(w.target, w.fit->fit);
  const std::optional<StrokeHeard> heard = heardOf(w.stroke);
  const doc::ops::EditResult r = strokeEdit(*documentOf(w), ctx_.store().ids(), targetOf(w), *w.fit, w.thresholds, heard ? &*heard : nullptr);
  landed(std::move(w), r, nullptr);
}

// The stroke that was the first of them: its edit, and (`made`) what that made of this document already.
void EqBrushTool::landed(Waiting w, const doc::ops::EditResult& r, StrokeMade* made) {
  waitsSince_ = waiting_.empty() ? 0.0 : now_;
  breath_ = 1.0f;
  if (w.stroke->erases > 0.0) {
    if (dispatch(r, kEraser, &w, made)) {
      if (r->empty()) {
        // (VS.42: a High, Low or Band Pass has no strength of which it could take a share.)
        const bool filter = w.target.track == target_.track && eq_ && std::any_of(strokes_.begin(), strokes_.end(), [&](const doc::PaintedStroke& s) {
          return static_cast<double>(s.from) < w.stroke->mask.to() && (s.endless || static_cast<double>(s.to) > w.stroke->mask.from()) && !doc::bandTypeHasGain(doc::strokeType(*eq_, s));
        });
        refuse(kEraser, filter ? "no cut or boost is under it. A filter that was drawn goes as a whole, with a click." : "nothing that was painted is under it.",
               filter ? "A click takes a filter as a whole" : "Nothing is painted here", &w);
      }
      else letStrokesOn(w.target);
    }
    showPaint();
    redraw();
    return;
  }
  const bool did = dispatch(r, kLabel, &w, made);
  if (isLive(w)) silence();  // (nothing came of it)
  if (did) {
    if (w.fit->folded && !r->empty()) {
      const std::string all = "all " + std::to_string(doc::kMaxBandsPerChain) + " bands of this EQ are in use here", off = std::to_string(static_cast<int>(std::ceil(w.fit->fit.heardDb)));
      refuse(kLabel, all + ": to make room two that are much alike became one. What is heard is up to " + off + " dB from what was painted.", "All " + std::to_string(doc::kMaxBandsPerChain) + " bands in use: two became one", &w);
    }
    if (r->empty()) refuse(kLabel, "that stroke does next to nothing. Set more dB per pass or a larger brush, or go over it more often.", "Too weak to hear: nothing is painted", &w);
    if (!r->devices.empty() && r->devices.front().valid()) w.on = eqOf({w.target.track, r->devices.front()});
    else w.on = eqOf(w.target);
    if (w.on) {
      constexpr size_t kLefts = 32;
      w.rest[w.stroke->dynamic ? 1 : 0].put(w.fit->fit.rest);
      if (lefts_.size() == kLefts) lefts_.erase(lefts_.begin());
      lefts_.push_back({std::move(*w.on), std::move(w.rest)});
    }
    if (!r->devices.empty()) took(r->devices.front(), w.target);
    letStrokesOn(w.target);
  }
  // The EQ does it now; no frame was drawn in between.
  if (state_ == State::Moving) {
    is_ = shapeOf(eq_, ctx_.sampleRate());
    showMove();
  } else {
    showPaint();
  }
  redraw();
}

void EqBrushTool::took(doc::DeviceId eq, doc::PaintTarget& t) {
  if (!eq.valid() || eq == t.eq) return;
  const doc::PaintTarget was = std::exchange(t, doc::PaintTarget{t.track, eq, t.fresh});
  madeEq(t);
  if (target_ == was) {
    target_ = t;
    documentChanged();
  }
  if (onEq) onEq(t);
}

void EqBrushTool::madeEq(const doc::PaintTarget& t) {
  for (Waiting& w : waiting_)  // (fresh: only the EQ it names itself will do)
    if (w.target.track == t.track && w.target.fresh == t.fresh && ctx_.paintEq({t.track, w.target.eq, true}) == nullptr) w.target = t;
}

// What is being made for it on another thread is not wanted any more.
void EqBrushTool::letGo(Waiting& w) {
  w.work->stop.store(true, std::memory_order_relaxed);
  dropped_.push_back(std::move(w.made));
  if (turnWanted) turnWanted();
}

void EqBrushTool::dropLate() {
  if (Waiting& w = waiting_.back(); w.made.valid()) letGo(w);
  const bool heard = isLive(waiting_.back());
  waiting_.pop_back();
  if (heard) silence();
  if (waiting_.empty()) breath_ = 1.0f;
  showPaint();
  redraw();
}

void EqBrushTool::finish() {
  using Clock = std::chrono::steady_clock;
  const auto begun = Clock::now();
  const int quick = waiting_.size() > 2 ? 4 : waiting_.size() > 1 ? 2 : 1;
  while (!waiting_.empty()) {
    if (Waiting& f = waiting_.front(); f.made.valid()) {
      // On another thread: no longer than here. Once its bells are found what is left is as much as it would be here.
      const auto through = [&] {
        const double ms = finishMs - std::chrono::duration<double, std::milli>(Clock::now() - begun).count();
        return !(ms < kNoLimit) || f.made.wait_for(std::chrono::microseconds(std::llround(1000.0 * std::max(0.0, ms)))) == std::future_status::ready;
      };
      f.work->hurry.store(true, std::memory_order_relaxed);
      if (!through() && !f.work->found.load(std::memory_order_acquire)) letGo(f);
      else if (take()) continue;
    }
    if (!start(waiting_.front())) continue;
    Waiting& w = waiting_.front();
    const auto left = [&] { return finishMs - std::chrono::duration<double, std::milli>(Clock::now() - begun).count(); };
    if (!w.found && w.fit == nullptr && left() > 0.0) w.found = w.erase ? w.erase->step(left()) : w.job->step(left());
    if (!w.found && w.fit == nullptr) {
      if (!start(w, quick)) continue;  // (not after the start above: the EQ has room for it)
      constexpr double kAll = std::numeric_limits<double>::infinity();
      w.found = w.erase ? w.erase->step(kAll) : w.job->step(kAll);
    }
    land();
  }
}

// ---- a stroke that is heard while it is painted (VS.49) -------------------------------------------------------------------------

// `s` is the one: what its end is to know of what is heard.
std::optional<StrokeHeard> EqBrushTool::heardOf(const std::shared_ptr<GrowingStroke>& s) {
  if (!live_ || live_->stroke != s) return std::nullopt;
  StrokeHeard out;
  out.last = true, out.made = live_->made;
  if (const PlayheadSnapshot at = ctx_.transport().playhead(); at.playing && !at.countingIn)
    if (const doc::PaintEq* const now = ctx_.paintEq(live_->target)) out.now = std::make_shared<const doc::PaintEq>(*now), out.tick = time_.lane(static_cast<double>(at.tick));
  return out;
}

void EqBrushTool::silence() {
  if (!live_) return;
  if (live_->step.valid()) live_->work->stop.store(true, std::memory_order_relaxed), dropped_.push_back(std::move(live_->step));
  live_.reset();  // (first: whoever hears of the gesture's end finds the document as it is)
  if (ctx_.store().gestureOpen())  // (else another project was opened: it went with the old one)
    if (const Status st = ctx_.store().cancelGesture(); !st.ok()) ctx_.setStatus(st.error().message);
  documentChanged();
  showPaint();
}

// The bands it takes are made: into the document with them. False: they are to be asked for again, or they cannot be, and the stroke is laid when it is whole.
bool EqBrushTool::readied(StrokeMade made) {
  if (made.document != ctx_.doc() || !made.edit) return false;  // (somebody else's edit came between)
  const bool full = made.edit->ok() && (*made.edit)->empty();  // every band is in use: it is heard as well as those there are can do it, until it is whole
  Status st = made.edit->ok() ? Status{Ok{}} : Status{made.edit->error()};
  if (st.ok() && !full) {
    if (!made.applied || !ctx_.store().takesAway(*made.applied, made.base)) return false;
    std::shared_ptr<const doc::CablePlan> before = ctx_.setNext(made.applied->after, ctx_.deviceLibrary(), std::move(made.plan), std::move(made.lowered));  // (recall(): that library made them)
    const ViewContext::NoTouch still(ctx_);
    own_ = true;
    st = ctx_.store().dispatchAway(std::move(*made.applied), std::move(made.base));
    own_ = false;
    if (before != nullptr) freeAway(std::move(before));
    if (!live_) return false;  // (who heard of it has ended the stroke)
  }
  if (!st.ok()) return deaf_ = true, silence(), false;
  const doc::ops::StrokeNeed need = std::exchange(live_->need, {});
  if (full) live_->full = true;
  if (const std::vector<doc::DeviceId>& is = (*made.edit)->devices; !full && !is.empty()) {
    live_->target = {live_->target.track, is.front(), live_->target.fresh};
    live_->made.bands.insert(live_->made.bands.end(), is.begin() + 1, is.end());
    live_->made.lanes.insert(live_->made.lanes.end(), need.lanes.begin(), need.lanes.end());
  }
  live_->base = ctx_.store().stepBase();
  begun();
  return live_.has_value();
}

// It has the bands it takes.
void EqBrushTool::begun() {
  const doc::PaintTarget t = live_->target;
  letStrokesOn(t);
  if (live_) live_->bells.add(doc::liveBands(doc::paintEq(*ctx_.store().stepBase(), t), live_->at, live_->stroke->dynamic));
}

// The stroke as far as it goes, into what is heard: what was asked for goes in if it is through, and the next is asked for: the bands it takes, then one step
// after the other.
void EqBrushTool::hear() {
  if (deaf_ || stroke_ == nullptr || stroke_->erases > 0.0 || stroke_->mask.empty()) return;
  using Clock = std::chrono::steady_clock;
  const bool away = ctx_.backgroundEdits() && turnMs < kNoLimit;
  const auto more = [&] { if (turnWanted) turnWanted(); };
  // (The one before is looked for: what there is, bands and gesture, is that one's. Or somebody else's gesture is open.)
  if (live_ ? live_->stroke != stroke_ : !waiting_.empty() || ctx_.store().inGesture()) return more();
  if (!live_) {
    if (!ctx_.store().beginGesture(kLabel).ok()) return;
    live_.emplace(stroke_->mask.brush());
    live_->bells.painted({stroke_->mask.from(), stroke_->mask.to()});
    live_->at = static_cast<Ticks>(std::max(0.0, 0.5 * (stroke_->mask.from() + stroke_->mask.to())));
    live_->stroke = stroke_, live_->target = target_, live_->under = live_->base = ctx_.doc(), live_->eq = eq_;
    live_->need = doc::ops::strokeNeeds(eq_, std::max<Ticks>(0, std::llround(stroke_->mask.from())), std::llround(stroke_->mask.to()), kReach, stroke_->dynamic, kReserve);
    if (!live_->need.any()) begun();
  }
  const auto through = [&](StrokeMade made) { return live_->need.any() ? readied(std::move(made)) : laid(std::move(made)); };
  if (live_ && live_->step.valid()) {
    if (live_->step.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return more();
    if (!through(live_->step.get())) return more();
  }
  for (int tries = 0; live_; ++tries) {
    if (live_->tight && !live_->full) {
      if (std::chrono::duration<double>(Clock::now() - *live_->tight).count() < tightFor) more();  // (the hand may be somewhere else by then)
      else live_->tight.reset(), live_->full = true, live_->need = {kReserve, {}};
    }
    StrokeHeard next;
    const bool reserve = live_->need.any();
    if (reserve) {
      next.need = live_->need;
      next.like.hz = std::clamp(heldHz_, doc::BrushMask::kLowHz, doc::BrushMask::kHighHz), next.like.q = stroke_->mask.brush().q();
      if (stroke_->dynamic) next.like.thresholdDb = live_->thresholdDb.value_or(doc::kBandThresholdDb);
      if (ctx_.store().replacing()) next.base = ctx_.store().stepBase();
    } else {
      if (live_->laid == stroke_->painted.size()) return;
      if (away && std::chrono::duration<double>(Clock::now() - live_->begun).count() < std::max(kStep, 0.002 * live_->ms)) return more();
      live_->asked = stroke_->painted.size();
      next.bells = live_->bells.next(stroke_->mask);
      if (!live_->bells.tight()) live_->tight.reset();
      else if (!live_->tight) live_->tight = Clock::now();
      if (next.bells.empty()) return void(live_->laid = live_->asked);
      if (stroke_->dynamic && !live_->thresholdDb) {  // (that of what is under it as it begins)
        doc::BrushFit begins;
        for (const doc::LiveBells::Track& t : next.bells)
          if (!t.frequency.empty()) begins.tracks.push_back({t.frequency, t.q, t.gain}), begins.from = t.from, begins.to = t.to;
        const std::vector<double> db = thresholdsAt(target_, begins);
        live_->thresholdDb = db.empty() ? doc::kBandThresholdDb : db.front();
      }
      next.thresholdDb = live_->thresholdDb;
      live_->begun = Clock::now();
    }
    live_->work = std::make_shared<StrokeWork>();
    if (!away) live_->work->hurry.store(true, std::memory_order_relaxed);  // (whoever wants the plan makes it)
    StrokeJob job{ctx_.doc(), ctx_.store().ids(), live_->target, nullptr, std::nullopt, {}, nullptr, std::nullopt, ctx_.deviceLibrary(), reserve ? ctx_.viewLoweringShown() : nullptr, live_->work, std::move(next)};
    if (!away) {
      if (!through(makeStroke(job)) && tries > 3) return;
      continue;
    }
    try {
      live_->step = std::async(std::launch::async, [job = std::move(job)] { return makeStroke(job); });
    } catch (const std::system_error&) {  // no thread to be had
      return;
    }
    return more();
  }
}

// False: it is to be asked for again.
bool EqBrushTool::laid(StrokeMade made) {
  live_->ms = made.ms;
  if (made.applied) {
    if (made.document != ctx_.doc()) return false;  // (somebody else's edit came between)
    // It was made of what is heard now. To the store it is, with all the steps before it, one that takes their place.
    made.applied->before = ctx_.store().stepBase();
    made.applied->changes.merge(live_->touched);
    made.applied->changes.normalize();
    doc::ChangeSet touched = made.applied->changes;
    if (!ctx_.store().takesStep(*made.applied)) return false;
    const ViewContext::NoTouch still(ctx_);
    own_ = true;
    const Status st = ctx_.store().dispatchReplacing(std::move(*made.applied));
    own_ = false;
    if (!st.ok() || !live_) return false;  // (none: who heard of it has ended the stroke)
    ++stepped_;
    live_->touched = std::move(touched);
  }
  live_->bells.laid();
  live_->laid = live_->asked;
  return true;
}

// ---- the strokes ---------------------------------------------------------------------------------------------------------------

void EqBrushTool::moveTo(const PointerEvent& e, const PlotMap& map) {
  double ticks = map.tickAt(e.pos.x) - pressTick_, rows = map.rowAt(e.pos.y) - pressRow_;
  if ((e.mods & mod::kShift) != 0) (std::fabs(e.pos.x - press_.pos.x) >= std::fabs(e.pos.y - press_.pos.y) ? rows : ticks) = 0.0;
  const Ticks by = std::max<Ticks>(std::llround(ticks), -selected_->from);
  const double oct = octavesOfRows(rows);
  if (by == movedBy_ && oct == movedOct_) return;
  movedBy_ = by;
  movedOct_ = oct;
  showMove();
}

// What the document would be: the same edit as at the end, not sent.
void EqBrushTool::showMove() {
  const doc::ops::EditResult r = doc::ops::moveStroke(*ctx_.doc(), ctx_.store().ids(), target_, *selected_, movedBy_, movedOct_);
  if (!r.ok()) {
    refuse("Move EQ Stroke", r.error().message);
    return;
  }
  hush();
  will_ = eq_;
  if (!r->empty()) {
    doc::ChangeSet changes;
    const Result<doc::Snapshot> after = doc::apply(ctx_.doc(), r->command, changes);
    if (!after.ok()) return;
    will_ = doc::paintEq(**after, target_);
  }
  show(std::make_shared<const GainInstead>(shapeOf(will_, ctx_.sampleRate()), is_));
  redraw();
}

void EqBrushTool::finishMove() {
  const doc::PaintedStroke was = *selected_;
  const Ticks by = std::exchange(movedBy_, 0);
  const double oct = std::exchange(movedOct_, 0.0);
  will_.reset();
  is_.reset();
  if (by != 0 || oct != 0.0) {
    if (dispatch(doc::ops::moveStroke(settled(), ctx_.store().ids(), target_, was, by, oct), "Move EQ Stroke")) {
      selectNear(was, by, oct, was.threshold().has_value());  // (the one that ends up nearest to where it was put)
      letStrokesOn(target_);
    }
  }
  showPaint();
  redraw();
}

void EqBrushTool::remove(doc::PaintedStroke s) {  // (a copy: the list is read again on the way)
  (void)dispatch(doc::ops::deleteStroke(settled(), ctx_.store().ids(), target_, s), "Delete EQ Stroke");
}

// ---- the pointer -------------------------------------------------------------------------------------------------------------

bool EqBrushTool::pointer(const PointerEvent& e, const PlotMap& picture) {
  if (!target_.track.valid() || picture.rect.empty()) return false;
  const PlotMap map = inLanes(picture);
  const bool wasSelecting = selecting();
  ctrl_ = (e.mods & mod::kCtrl) != 0;
  if (state_ == State::Idle && wasSelecting != selecting()) redraw();
  pointer_ = e.pos;
  if (vain_) wordAt_ = e.pos;  // (it goes along until the button is up)
  else if (state_ == State::Idle && wordAt_ && std::hypot(e.pos.x - wordAt_->x, e.pos.y - wordAt_->y) > kWordReach * map.scale) hush();
  switch (e.type) {
    case PointerType::Down: {
      if (state_ != State::Idle || vain_) return true;  // (another button during a gesture)
      hush();
      if (e.button == PointerButton::Right) {
        const doc::PaintedStroke* s = strokeUnder(e.pos, map);
        if (s == nullptr) return false;
        remove(*s);
        return true;
      }
      if (e.button != PointerButton::Left) return false;
      press_ = e;
      if (selecting()) {
        ringTo(std::nullopt, map);
        select(strokeUnder(e.pos, map));
        if (!selected_) return true;
        pressTick_ = map.tickAt(e.pos.x);
        pressRow_ = map.rowAt(e.pos.y);
        movedBy_ = 0;
        movedOct_ = 0.0;
        state_ = State::Pressed;
        return true;
      }
      ringTo(e.pos, map);
      if ((e.mods & mod::kAlt) != 0 && !draws()) {
        before_ = strip_.settings();
        state_ = State::Sizing;
        return true;
      }
      if (std::string why = doc::paintRefusal(*ctx_.doc(), target_); !why.empty()) {
        refuse(erasing() ? kEraser : kLabel, why);
        return vain_ = true;
      }
      select(nullptr);  // (the strength is a pass's again, and what was in hand)
      const bool erase = erasing();
      if (erase) {  // (before anything lands: that puts the light out)
        const Lit lit = litAt(e.pos, map);
        clickLine_ = lit.line != nullptr ? lit.line->id : doc::DeviceId{};
        clickStroke_ = lit.stroke != nullptr ? std::optional(*lit.stroke) : std::nullopt;
      }
      if (draws()) return vain_ = !beginPath(e, map), true;
      if (erase || std::any_of(waiting_.begin(), waiting_.end(), [](const Waiting& w) { return w.stroke->erases > 0.0; })) finish(), hush();
      const doc::EqBrush brush = brushAt(map);
      const double at = std::max(0.0, map.tickAt(e.pos.x));
      const Ticks from = std::max<Ticks>(0, std::llround(at - brush.radiusTicks)), to = std::llround(at + brush.radiusTicks);
      if (const bool dynamic = strip_.settings().dynamic; !erase && doc::strokeRoom(eq_, from, to, dynamic) == 0 && !doc::strokesToAddTo(*ctx_.doc(), *eq_, from, to, dynamic)) {
        refuse(kLabel, doc::noStrokeRoom(eq_, from, to, dynamic));  // (before anything is painted in vain)
        return vain_ = true;
      }
      stroke_ = std::make_shared<GrowingStroke>(brush);
      deaf_ = false;
      stroke_->dynamic = !erase && strip_.settings().dynamic;
      swept_ = false;
      if (erase) stroke_->erase(strip_.settings().rub), erased_ = eq_ ? std::make_shared<const EqShape>(*eq_, ctx_.sampleRate()) : nullptr;
      run_ = map.run, turn_ = map.turn;
      cell_ = std::clamp(std::round(strip_.settings().size * map.scale / 4.0), 2.0, 10.0);
      state_ = State::Painting;
      heldX_ = e.pos.x, heldTick_ = map.heardAt(heldX_), wentBack_ = 0.0, came_ = gone_ = false;
      paintTo(e, map);
      return true;
    }
    case PointerType::Move:
      switch (state_) {
        case State::Idle:
          ringTo(selecting() ? std::nullopt : std::optional<Vec2>(e.pos), map);
          if (const doc::PaintBand* const line = erasing() ? lineUnder(e.pos, map) : nullptr; overLine_ != (line != nullptr ? line->id : doc::DeviceId{})) {
            overLine_ = line != nullptr ? line->id : doc::DeviceId{};
            redraw();
          }
          hoverStroke(selecting() || (erasing() && !overLine_.valid()) ? strokeUnder(e.pos, map) : nullptr);
          return false;  // (the pane's own business goes on)
        case State::Painting:
          swept_ = swept_ || std::hypot(e.pos.x - press_.pos.x, e.pos.y - press_.pos.y) > kSlop * map.scale;
          if (swept_ && (hover_ || overLine_.valid())) hoverStroke(nullptr), overLine_ = {}, redraw();
          ringTo(e.pos, map);
          paintTo(e, map);
          break;
        case State::Drawing:
          ringTo(e.pos, map);
          if (!pen_.to(e.pos, map) || std::exchange(due_, true)) break;
          if (turnWanted) turnWanted();
          else showPath();
          break;
        case State::Sizing:  // (the ring stays where it was taken hold of)
          resize(before_.size + static_cast<double>(e.pos.x - press_.pos.x) / map.scale,
                 before_.softness + static_cast<double>(press_.pos.y - e.pos.y) / map.scale * kSoftPerPx, map);
          break;
        case State::Pressed:
          if (std::hypot(e.pos.x - press_.pos.x, e.pos.y - press_.pos.y) < kSlop * map.scale) break;
          state_ = State::Moving;
          pressTick_ = map.tickAt(press_.pos.x);  // (the picture may have run on since the press: not a way of the hand)
          is_ = shapeOf(eq_, ctx_.sampleRate());
          [[fallthrough]];
        case State::Moving: moveTo(e, map); break;
      }
      return true;
    case PointerType::Up:
      if (e.button == PointerButton::Left) vain_ = false;
      if (state_ == State::Idle) return false;
      if (e.button != PointerButton::Left) return true;
      switch (std::exchange(state_, State::Idle)) {
        case State::Painting:
          if (!(stroke_->erases > 0.0) || !clicked()) finishPaint();
          break;
        case State::Drawing: finishPath(); break;
        case State::Moving: finishMove(); break;
        case State::Sizing: ringTo(e.pos, map); break;
        default: break;
      }
      return true;
    case PointerType::Wheel: {
      if (state_ == State::Painting || state_ == State::Drawing) return true;  // (a stroke has one brush)
      if (e.wheel.y == 0.0f || (e.mods & mod::kChordMask) != mod::kNone || selecting() || state_ != State::Idle) return false;
      if (draws()) {
        select(nullptr);  // (it is about what is drawn next)
        PaintSettings to = strip_.settings();
        if (to.shape == kBandPass) {
          to.range *= std::exp2(kSizePerNotch * static_cast<double>(e.wheel.y));
        } else {
          notches_ += static_cast<double>(e.wheel.y);
          const double whole = std::trunc(notches_);
          notches_ -= whole;
          if (doc::bandTypeHasGain(to.shape)) to.strength = std::clamp(to.strength + whole, PaintSettings::kMinDb, PaintSettings::kMaxDb);
          else to.slope += PaintSettings::kStageDb * whole;
        }
        strip_.setSettings(to);
        redraw();
        return true;
      }
      const PaintSettings& s = strip_.settings();
      resize(s.size * std::exp2(kSizePerNotch * static_cast<double>(e.wheel.y)), s.softness, map);
      return true;
    }
    default: return false;
  }
}

void EqBrushTool::leave() {
  ctrl_ = false;
  gone_ = state_ == State::Painting;
  pointer_.reset();
  if (state_ == State::Idle && !vain_) hush();
  if (state_ == State::Drawing) pen_.away();
  if (!ring_ && !hover_ && !overLine_.valid()) return;
  ring_.reset();
  hover_.reset();
  overLine_ = {};
  redraw();
}

bool EqBrushTool::cancel() {
  const State was = std::exchange(state_, State::Idle);
  const bool any = was != State::Idle || open_;
  if (was == State::Sizing) strip_.setSettings(before_);
  if (live_ && live_->stroke == stroke_) silence();  // (else it is one that was let go)
  stroke_.reset();
  will_.reset();
  is_.reset();
  due_ = false;
  movedBy_ = 0;
  movedOct_ = 0.0;
  vain_ = false;
  hush();
  end(false);
  showPaint();
  if (any) redraw();
  return any;
}

bool EqBrushTool::key(const KeyEvent& e) {
  if (e.key == key::kLCtrl || e.key == key::kRCtrl) {
    if (ctrl_ != e.down && state_ == State::Idle) {
      ctrl_ = e.down;
      if (selecting()) ring_.reset(), overLine_ = {};
      else hover_.reset();
      redraw();
    }
    return false;
  }
  if (!e.down || state_ != State::Idle || (e.mods & mod::kChordMask) != mod::kNone || !selected_) return false;
  if (e.key == key::kEscape) {
    select(nullptr);
    return true;
  }
  if (e.key != key::kDelete && e.key != key::kBackspace) return false;
  remove(*selected_);
  return true;
}

Cursor EqBrushTool::cursorAt(Vec2 p, const PlotMap& map) const {
  if (!target_.track.valid()) return Cursor::Arrow;
  if (state_ == State::Pressed || state_ == State::Moving) return Cursor::Move;
  if (state_ == State::Idle && selecting()) return strokeUnder(p, inLanes(map)) != nullptr ? Cursor::Move : Cursor::Arrow;
  return Cursor::Crosshair;
}

// ---- the picture -------------------------------------------------------------------------------------------------------------

// Paint as a tint over the ticks [from, to]: a mesh of cells, `column(tick, db)` gives the dB of every row at a tick; `fullDb` is
// as strong as it gets. The mesh is fixed to the picture, not to what is drawn again of it: a part drawn alone has the pixels
// it has in the whole.
template <class Db>
void EqBrushTool::tint(PaintContext& ctx, const PlotMap& map, double from, double to, double cellPx, double fullDb, float strength, Db&& column) const {
  const IRect clip = intersect(map.rect, ctx.clip);
  const double c = cellPx, left = map.rect.x, top = map.rect.y;
  const auto cell = [&](double v, double origin) { return static_cast<int32_t>(std::floor((v - origin) / c)); };
  const double x0 = std::max(static_cast<double>(clip.x), static_cast<double>(map.xOf(from))), x1 = std::min(static_cast<double>(clip.right()), static_cast<double>(map.xOf(to)));
  if (clip.empty() || !(x1 > x0) || !(std::fabs(fullDb) > 0.0)) return;
  const int32_t i0 = cell(x0, left), i1 = cell(x1, left) + 1, k0 = cell(clip.y, top), k1 = cell(clip.bottom(), top) + 1;
  const Rgba colour = colourOf(fullDb);
  const double most = strength * (45.0 + 45.0 * std::min(1.0, std::fabs(fullDb) / PaintSettings::kMaxDb));  // (the picture under it shows what is left)
  alignas(32) std::array<float, kRows> db;
  std::vector<uint8_t> was(static_cast<size_t>(k1 - k0 + 1)), now(was.size());
  const auto read = [&](int32_t i, std::vector<uint8_t>& out) {
    column(map.tickAt(static_cast<float>(left + i * c)), db);
    for (int32_t k = k0; k <= k1; ++k) {
      const double row = std::clamp(map.rowAt(static_cast<float>(top + k * c)) - 0.5, 0.0, static_cast<double>(kRows - 1));
      const auto r = static_cast<size_t>(row);
      const double f = row - static_cast<double>(r), v = db[r] + (db[std::min<size_t>(r + 1, kRows - 1)] - db[r]) * f;
      // (its skirts, a tenth and less, are not worth a tint that has no end)
      out[static_cast<size_t>(k - k0)] = static_cast<uint8_t>(std::lround(most * std::clamp((std::fabs(v / fullDb) - 0.1) / 0.9, 0.0, 1.0)));
    }
  };
  read(i0, was);
  for (int32_t i = i0; i < i1; ++i) {
    read(i + 1, now);
    const auto px0 = static_cast<float>(left + i * c), px1 = static_cast<float>(left + (i + 1) * c);
    for (size_t k = 0; k + 1 < now.size(); ++k) {
      if ((was[k] | was[k + 1] | now[k] | now[k + 1]) == 0) continue;
      const auto y0 = static_cast<float>(top + (k0 + static_cast<double>(k)) * c), y1 = static_cast<float>(top + (k0 + static_cast<double>(k) + 1.0) * c);
      ctx.dl.addRectFilledMultiColor({px0, y0, px1, y1}, withAlpha(colour, was[k]), withAlpha(colour, now[k]), withAlpha(colour, now[k + 1]), withAlpha(colour, was[k + 1]));
    }
    std::swap(was, now);
  }
}

// VS.16: how much is painted there: what the strokes do, and the paint that is not in them yet. While the hand paints: of the kind it
// paints, always one line, that goes up with every pass.
void EqBrushTool::told(Vec2 p, const PlotMap& picture, std::vector<std::string>& lines) const {
  if (!target_.track.valid() || picture.rect.empty()) return;
  if (state_ == State::Drawing) lines.push_back(pathText(strip_.settings(), pen_.hz()));
  if (vain_ || state_ == State::Drawing || state_ == State::Moving) {
    if (!word_.empty()) lines.push_back(word_);
    return;
  }
  const PlotMap map = inLanes(picture);
  const double tick = map.tickAt(p.x), hz = static_cast<double>(map.hzAt(p.y));
  double now = 0.0, most = 0.0;  // all the time; of the dynamic ones the most
  if (const GrowingStroke* const e = eraser(); e != nullptr) {  // VS.41: what it leaves
    if (!eq_) return;
    const ErasedAt at(*e, tick);
    const auto r = static_cast<size_t>(std::clamp(map.rowAt(p.y), 0.0, static_cast<double>(kRows - 1)));
    alignas(32) std::array<float, kRows> is, left;
    bool some[2] = {};
    for (const doc::PaintedStroke& s : strokes_)
      if (s.covers(tick))
        for (const doc::PaintedStroke::Part& part : s.parts)
          for (const doc::PaintBand& b : eq_->bands)
            if (b.id == part.band) at.of(b, ctx_.sampleRate() * eq_->oversample, is.data(), left.data()), (b.dynamic ? most : now) += static_cast<double>(left[r]), some[b.dynamic ? 1 : 0] = some[b.dynamic ? 1 : 0] || std::fabs(is[r]) >= 0.05f;
    for (const bool dynamic : {false, true}) {
      if (dynamic ? !some[1] : !some[0] && some[1]) continue;
      const double db = dynamic ? most : now;
      const bool none = std::fabs(db) < 0.05;
      char text[48];
      std::snprintf(text, sizeof text, "%s%s%.1f dB left", dynamic ? "up to " : "", none ? "" : db < 0.0 ? "\xE2\x88\x92" : "+", std::fabs(db));
      lines.emplace_back(text);
    }
    return;
  }
  if (eq_)
    for (const doc::PaintedStroke& s : strokes_) (s.threshold() ? most : now) += doc::strokeDb(*eq_, s, tick, hz);
  for (const Waiting& w : waiting_)
    if (w.target.track == target_.track) (w.stroke->dynamic ? most : now) += w.stroke->mask.db(tick, hz);
  if (stroke_ != nullptr) (stroke_->dynamic ? most : now) += stroke_->mask.db(tick, hz);
  const bool painting = state_ == State::Painting;
  for (const bool dynamic : {false, true}) {
    const double db = dynamic ? most : now;
    const bool none = std::fabs(db) < 0.05;
    if (painting ? dynamic != stroke_->dynamic : none) continue;
    char text[48];
    std::snprintf(text, sizeof text, "%s%s%.1f dB%s", dynamic ? "up to " : "", none ? "" : db < 0.0 ? "\xE2\x88\x92" : "+", std::fabs(db), painting ? "" : " painted");
    lines.emplace_back(text);
  }
  if (painting && std::fabs(stroke_->mask.db(tick, hz)) >= doc::BrushMask::kMostDb - 0.05) lines.emplace_back("One stroke holds no more: let go and go over it again");
}

// Else what is lit looks as when Ctrl selects it.
PlotTool::Word EqBrushTool::says(Vec2 p, const PlotMap& picture) const {
  if (state_ != State::Idle || picture.rect.empty()) return {};
  if (!word_.empty() && wordAt_) return {word_, rgba(255, 190, 90)};
  if (!erasing()) return {};
  const Lit lit = litAt(p, inLanes(picture));
  if (lit.line == nullptr && lit.stroke == nullptr) return {};
  return {lit.line != nullptr ? "Click: removes this line" : "Click: removes this stroke", withAlpha(kErase, 235)};
}

// VS.13: over the turned picture: the middle of every stroke, and the brush.
void EqBrushTool::lines(const PlotMap& picture, const std::function<void(const Line&)>& draw) const {
  if (picture.rect.empty() || !target_.track.valid()) return;
  const PlotMap map = inLanes(picture);
  const float left = static_cast<float>(map.rect.x), right = static_cast<float>(map.rect.right());
  const bool moving = state_ == State::Moving && will_.has_value(), other = moving || (state_ == State::Drawing && will_.has_value());
  const doc::PaintEq* eq = other ? &*will_ : eq_ ? &*eq_ : nullptr;
  const std::vector<doc::PaintedStroke> would = other ? doc::paintedStrokes(*will_) : std::vector<doc::PaintedStroke>{};
  std::vector<Vec2> line;
  if (const std::optional<float> y = overLineAt(map); y) line = {{left, *y}, {right, *y}}, draw({line, withAlpha(kErase, 235), 2.0f * map.scale, true});
  if (eq != nullptr)
    for (const doc::PaintedStroke& s : other ? would : strokes_) {
      const bool chosen = moving ? s.from == selected_->from + movedBy_ && s.to == selected_->to + movedBy_ : selected_ && selected_->same(s);
      const bool lit = chosen || (hover_ && hover_->same(s));
      if (!lined(lit)) continue;
      for (const doc::PaintedStroke::Part& part : s.parts)
        for (const doc::PaintBand& b : eq->bands) {
          const float x0 = std::max(left, map.xOf(static_cast<double>(part.first))), x1 = s.endless ? right : std::min(right, map.xOf(static_cast<double>(part.last)));
          if (b.id != part.band || !(x1 > x0)) continue;
          line.clear();
          const float step = b.frequency.lane ? 4.0f * map.scale : x1 - x0;
          for (float x = x0; x < x1; x += step) line.push_back({x, map.yOfHz(static_cast<float>(b.frequency.at(map.tickAt(x))))});
          line.push_back({x1, map.yOfHz(static_cast<float>(b.frequency.at(map.tickAt(x1))))});
          draw({line, withAlpha(colourOf(part.db), lit ? 245 : selecting() ? 190 : 120), (chosen ? 2.0f : 1.25f) * map.scale, lit || selecting()});
        }
    }
  if (state_ == State::Drawing) pathLines(map, strip_.settings(), pen_.pieces(), draw);
  if (!ring_ || (state_ == State::Idle ? selecting() : state_ == State::Pressed || state_ == State::Moving)) return;
  const PaintSettings& s = strip_.settings();
  if (draws()) return pathHandLines(map, *ring_, s, draw);
  const float r = static_cast<float>(s.size) * map.scale;
  const auto circle = [&](float radius, uint8_t alpha, float width, bool under) {
    constexpr int kPoints = 72;
    line.clear();
    for (int i = 0; i <= kPoints; ++i) {
      const float a = 6.2831853f * static_cast<float>(i) / kPoints;
      line.push_back({ring_->x + radius * std::cos(a), ring_->y + radius * std::sin(a)});
    }
    draw({line, withAlpha(ringColour(), alpha), width * map.scale, under});
  };
  circle(r, 235, 1.5f, true);
  if (s.softness > 0.02 && (!soft() || erasing())) circle(r * innerRing(), 110, 1.0f, false);
}

void EqBrushTool::held(const std::function<void(const Held&)>& f) const {
  if (!target_.track.valid() || !eq_) return;
  if (state_ == State::Moving && will_.has_value() && selected_) {
    for (const doc::PaintedStroke& s : doc::paintedStrokes(*will_))
      if (s.from == selected_->from + movedBy_ && s.to == selected_->to + movedBy_) f({s.parts.front().band, static_cast<double>(s.from), true});
    return;
  }
  for (const doc::PaintedStroke& s : strokes_)
    if (const bool chosen = selected_ && selected_->same(s); chosen || (hover_ && hover_->same(s))) f({s.parts.front().band, static_cast<double>(s.from), chosen});
}

// What a click would leave there, as the marks show it: the brush's own fall-off, over time and over frequency.
void EqBrushTool::paintDisc(PaintContext& ctx, const PlotMap& map) const {
  constexpr int kRings = 14, kSpokes = 48;
  const doc::EqBrush b = brushAt(map);
  if (!(b.radiusTicks > 0.0) || !(b.radiusOct > 0.0) || b.db == 0.0) return;
  doc::BrushMask dab(b);
  constexpr double kHz = 640.0;
  dab.moveTo(0.0, kHz);
  std::array<Vec2, 1 + kRings * kSpokes> at;
  std::array<Rgba, 1 + kRings * kSpokes> ink;
  std::array<uint32_t, 3 * kSpokes + 6 * (kRings - 1) * kSpokes> tri;
  const Rgba colour = colourOf(b.db);
  const float r = static_cast<float>(strip_.settings().size) * map.scale;
  const auto alpha = [&](double x, double y) {
    const double share = std::clamp(dab.db(x * b.radiusTicks, kHz * std::exp2(-y * b.radiusOct)) / b.db, 0.0, 1.0);
    return withAlpha(colour, static_cast<uint8_t>(std::lround(255.0 * 0.55 * cloudOf(share, std::fabs(b.db)))));
  };
  at[0] = *ring_, ink[0] = alpha(0.0, 0.0);
  size_t n = 1, t = 0;
  for (int j = 1; j <= kRings; ++j)
    for (int k = 0; k < kSpokes; ++k, ++n) {
      const double a = 6.283185307 * k / kSpokes, d = static_cast<double>(j) / kRings, x = d * std::cos(a), y = d * std::sin(a);
      at[n] = {ring_->x + r * static_cast<float>(x), ring_->y + r * static_cast<float>(y)}, ink[n] = alpha(x, y);
      const auto me = static_cast<uint32_t>(n), next = static_cast<uint32_t>(k + 1 < kSpokes ? n + 1 : n + 1 - kSpokes);
      if (j == 1) tri[t++] = 0, tri[t++] = me, tri[t++] = next;
      else for (const uint32_t v : {me - kSpokes, me, next, me - kSpokes, next, next - kSpokes}) tri[t++] = v;
    }
  FacePainter(ctx.dl, {{0.0f, 0.0f}, 1.0f}).mesh(at, ink, tri);
}

void EqBrushTool::paint(PaintContext& ctx, const PlotMap& picture) {
  const IRect clip = intersect(picture.rect, ctx.clip);
  if (clip.empty() || !target_.track.valid()) return;
  const PlotMap map = inLanes(picture);
  DrawList& dl = ctx.dl;
  dl.pushClip(clip.toRect());
  const double tick0 = map.tickAt(static_cast<float>(clip.x) - 4.0f), tick1 = map.tickAt(static_cast<float>(clip.right()) + 4.0f);
  const bool moving = state_ == State::Moving && will_.has_value(), other = moving || (state_ == State::Drawing && will_.has_value());
  const doc::PaintEq* eq = other ? &*will_ : eq_ ? &*eq_ : nullptr;

  // The strokes that are there. (While one is moved: as they would be, the moved one found by its ends.)
  const std::vector<doc::PaintedStroke> would = other ? doc::paintedStrokes(*will_) : std::vector<doc::PaintedStroke>{};
  std::vector<Vec2> line;
  if (eq != nullptr)
    for (const doc::PaintedStroke& s : other ? would : strokes_) {
      if (!s.endless && (static_cast<double>(s.to) < tick0 || static_cast<double>(s.from) > tick1)) continue;
      const bool chosen = moving ? s.from == selected_->from + movedBy_ && s.to == selected_->to + movedBy_ : selected_ && selected_->same(s);
      const bool lit = chosen || (hover_ && hover_->same(s));
      const double from = static_cast<double>(s.from), to = s.endless ? tick1 : static_cast<double>(s.to), db = s.db();
      if (!lined(lit)) continue;  // (held())
      if (lit && !soft())
        tint(ctx, map, from, to, std::max(4.0, std::round(8.0 * map.scale)), db, chosen ? 1.0f : 0.6f, [&](double tick, std::span<float> out) {
          std::fill(out.begin(), out.end(), 0.0f);
          if (!s.covers(tick)) return;
          alignas(32) std::array<float, kRows> power;
          power.fill(1.0f);
          for (const doc::PaintedStroke::Part& part : s.parts)
            for (const doc::PaintBand& b : eq->bands)
              if (b.id == part.band) timesBand(b, tick, ctx_.sampleRate() * eq->oversample, power.data());
          for (uint32_t r = 0; r < kRows; r += 8)
            _mm256_storeu_ps(out.data() + r, _mm256_mul_ps(_mm256_set1_ps(3.01029996f), fastLog2(_mm256_load_ps(power.data() + r))));
        });
      for (const doc::PaintedStroke::Part& part : s.parts)
        for (const doc::PaintBand& b : eq->bands) {
          if (b.id != part.band) continue;
          const float start = map.xOf(static_cast<double>(part.first)), x0 = std::max(static_cast<float>(clip.x) - 4.0f, start);
          const float x1 = std::min(static_cast<float>(clip.right()) + 4.0f, map.xOf(s.endless ? to : static_cast<double>(part.last)));
          const float step = b.frequency.lane ? 3.0f * map.scale : std::max(1.0f, x1 - x0);  // (a straight one: its two ends)
          // A dynamic one: in dashes, which stay where they are however much of it is drawn.
          const float dash = b.dynamic ? 6.0f * map.scale : std::max(1.0f, x1 - x0), period = b.dynamic ? 10.0f * map.scale : dash, first = b.dynamic ? start : x0;
          for (float d = first + std::floor((x0 - first) / period) * period; d < x1; d += period) {
            const float a = std::max(d, x0), z = std::min(d + dash, x1);
            line.clear();
            for (float x = a; x < z; x += step) line.push_back({x, map.yOfHz(static_cast<float>(b.frequency.at(map.tickAt(x))))});
            line.push_back({z, map.yOfHz(static_cast<float>(b.frequency.at(map.tickAt(z))))});
            if (line.size() < 2 || !(line.back().x > line.front().x)) continue;
            strokePolyline(dl, line, withAlpha(kHalo, lit ? 130 : 80), (lit ? 4.0f : 3.0f) * map.scale);
            strokePolyline(dl, line, withAlpha(colourOf(part.db), lit ? 245 : selecting() ? 190 : 120), (chosen ? 2.0f : 1.25f) * map.scale);
          }
        }
    }

  // What is painted and not in the document yet.
  const bool marked = marks != MarkLook::Off;
  const auto paint = [&](const GrowingStroke& s, double cell, float strength) {
    if (!s.mask.empty()) tint(ctx, map, s.mask.from(), s.mask.to(), cell, s.measure, strength, [&](double tick, std::span<float> out) { s.mask.column(tick, out); });
  };
  for (const Waiting& w : waiting_)
    if (w.target.track == target_.track && !w.erase && !(w.stroke->erases > 0.0) && (!marked || breath_ < 1.0f)) paint(*w.stroke, w.cell, marked ? 1.0f - breath_ : breath_);
  if (stroke_ != nullptr && !(stroke_->erases > 0.0) && !marked) paint(*stroke_, cell_, 1.0f);  // (else the picture has their marks)
  if (const std::optional<float> y = overLineAt(map); y) {  // (what a click of the eraser would take)
    const auto x = static_cast<float>(clip.x), w = static_cast<float>(clip.w), h = std::max(1.0f, map.scale);
    dl.addRectFilled({x, *y - 2.0f * h, x + w, *y + 2.0f * h}, kHalo);
    dl.addRectFilled({x, *y - h, x + w, *y + h}, withAlpha(kErase, 235));
  }

  if (state_ == State::Drawing)
    pathLines(map, strip_.settings(), pen_.pieces(), [&](const Line& l) {
      strokePolyline(dl, l.points, kHalo, l.width + 2.0f * map.scale);
      strokePolyline(dl, l.points, l.colour, l.width);
    });
  // The brush: its edge, and where it is half as strong. Of a line: where the filter would be.
  const bool shown = ring_ && (state_ == State::Idle ? !selecting() : state_ != State::Pressed && state_ != State::Moving);
  if (shown && draws()) {
    paintPathHand(ctx, map, *ring_, strip_.settings());
  } else if (shown) {
    const PaintSettings& s = strip_.settings();
    const float r = static_cast<float>(s.size) * map.scale, inner = r * innerRing(), w = std::max(1.0f, map.scale);
    const Rgba colour = ringColour();
    const bool erase = erasing();
    if (soft() && stroke_ == nullptr && !erase) paintDisc(ctx, map);  // (painting, the picture shows it)
    dl.addCircleStroke(*ring_, r, kHalo, 3.0f * w);
    dl.addCircleStroke(*ring_, r, withAlpha(colour, soft() ? 190 : 235), (soft() ? 1.0f : 1.25f) * w);
    if (s.softness > 0.02 && (!soft() || erase)) dl.addCircleStroke(*ring_, inner, withAlpha(colour, 110), w);
  }
  dl.popClip();
}

}  // namespace pq::views::visualizer
