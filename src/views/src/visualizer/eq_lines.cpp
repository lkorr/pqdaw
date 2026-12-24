#include "eq_lines.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>

#include "../common/paint.h"
#include "../panel/cable_source.h"
#include "eq_shape.h"
#include "pq/dsp/svf_design.h"

namespace pq::views::visualizer {

using namespace pq::ui;

namespace {

constexpr double kMinHz = 20.0, kMaxHz = 20000.0;

enum class Reach : uint8_t { Bell, Below, Above };  // what a type changes: around its frequency, below it, above it
Reach reachOf(uint32_t type) noexcept {
  switch (static_cast<dsp::SvfMode>(type)) {
    case dsp::SvfMode::Highpass:
    case dsp::SvfMode::LowShelf: return Reach::Below;
    case dsp::SvfMode::Lowpass:
    case dsp::SvfMode::HighShelf: return Reach::Above;
    default: return Reach::Bell;
  }
}

std::string frequency(double hz) {
  char t[32];
  if (hz < 1000.0) std::snprintf(t, sizeof t, "%.0f Hz", hz);
  else std::snprintf(t, sizeof t, hz < 10000.0 ? "%.2f kHz" : "%.1f kHz", hz / 1000.0);
  return t;
}
std::string decibels(double db) {
  char t[32];
  std::snprintf(t, sizeof t, "%s%.1f dB", db < 0.0 ? "\xE2\x88\x92" : "+", std::fabs(db));
  return t;
}

// How much there is of its fill.
uint8_t fillOf(double db, bool gains, bool lit, float on) noexcept {
  const double much = gains ? std::min(1.0, std::fabs(db) / PaintSettings::kMaxDb) : 0.7;
  return static_cast<uint8_t>(std::lround(static_cast<double>(on) * (14.0 + 46.0 * much + (lit ? 14.0 : 0.0))));
}

Rgba tintOf(const doc::PaintBand& b) noexcept {
  constexpr Rgba kCut = rgba(120, 175, 255), kBoost = rgba(255, 190, 90), kPlain = rgba(200, 200, 200);
  if (!doc::bandTypeHasGain(b.type)) return b.type == static_cast<uint32_t>(dsp::SvfMode::Allpass) ? kPlain : kCut;
  const double db = b.gain.at(0.0);
  return db < 0.0 ? kCut : db > 0.0 ? kBoost : kPlain;
}

// Its lower and upper edge, device px (top < bottom), within the picture's.
std::pair<float, float> edges(const doc::PaintBand& b, const PlotMap& map) noexcept {
  const double hz = b.frequency.at(0.0), half = std::exp2(0.5 * widthOfQ(b.q.at(0.0)));
  const Reach r = reachOf(b.type);
  const float top = r == Reach::Above ? static_cast<float>(map.rect.y) : map.yOfHz(static_cast<float>(r == Reach::Below ? hz : hz * half));
  const float bottom = r == Reach::Below ? static_cast<float>(map.rect.bottom()) : map.yOfHz(static_cast<float>(r == Reach::Above ? hz : hz / half));
  return {top, bottom};
}

}  // namespace

double widthOfQ(double q) noexcept { return 2.0 * std::asinh(0.5 / std::max(q, 1e-3)) / std::log(2.0); }
double qOfWidth(double octaves) noexcept { return 0.5 / std::sinh(0.5 * std::log(2.0) * std::max(octaves, 1e-3)); }

// ---- the document ----------------------------------------------------------------------------------------------------------

void EqLines::setTarget(const doc::PaintTarget& t) {
  if (t == target_) return;
  (void)cancel();
  target_ = t;
  documentChanged();  // (what was selected in another EQ is not in this one)
}

void EqLines::documentChanged() {
  std::optional<doc::PaintEq> now = target_.track.valid() ? doc::paintEq(*ctx_.doc(), target_) : std::nullopt;
  const auto ids = [](const std::optional<doc::PaintEq>& e) { return e ? e->id : doc::DeviceId{}; };
  if (now == eq_ && ids(now) == ids(eq_)) return;
  eq_ = std::move(now);
  if (band(hover_) == nullptr) hover_ = {};
  if (selected_.valid()) select(selected_);  // (its values may be others; or it is gone)
  redraw();
}

const doc::PaintBand* EqLines::band(doc::DeviceId id) const noexcept {
  if (!id.valid() || !eq_) return nullptr;
  for (const doc::PaintBand& b : eq_->bands)
    if (b.id == id) return &b;
  return nullptr;
}

bool EqLines::shown(const doc::PaintBand& b) const noexcept {
  return b.still() && (b.id == selected_ || !bandActs(b).empty());
}

const doc::PaintBand* EqLines::hit(float y, const PlotMap& map) const noexcept {
  const doc::PaintBand* out = nullptr;
  float best = kGrab * map.scale;
  if (eq_ && eq_->form == doc::EqForm::Plain)
    for (const doc::PaintBand& b : eq_->bands) {
      if (!shown(b)) continue;
      const float d = std::fabs(map.yOfHz(static_cast<float>(b.frequency.at(0.0))) - y);
      if (d < best || (d == best && b.id == selected_)) best = d, out = &b;
    }
  return out;
}

void EqLines::select(doc::DeviceId id) {
  const doc::PaintBand* b = band(id);
  if (b != nullptr && !b->still()) b = nullptr;  // (VS.24: a stroke has gone into it, or somebody's automation: no line any more)
  if (const doc::DeviceId now = b != nullptr ? id : doc::DeviceId{}; std::exchange(selected_, now) != now) redraw(), drawn_ = {};
  const bool gains = b == nullptr || doc::bandTypeHasGain(b->type);
  if (strip_.mode() == PlotMode::EqBrush) return;  // (a band taken in the turned view's front edge: the strip is the brush's)
  strip_.setHasGain(gains);
  std::optional<EqChip::Text> source;
  if (b != nullptr && b->dynamic) {
    const panel::CableSourceText from = panel::cableSourceText(*ctx_.doc(), ctx_.deviceLibrary(), b->sidechain, {});
    source = EqChip::Text{from.any ? from.text : std::string(ToolStrip::kNoSidechain),
                          from.any ? "The line that is selected acts when " + from.text + " is loud at its frequency. Click to pick another sidechain."
                                   : std::string("The line that is selected acts when the sound that comes into the EQ is loud at its frequency. Click to let it listen to another track."),
                          false, from.any};
  }
  strip_.setAnswers(source.has_value(), source, source.has_value());
  if (b == nullptr) return;
  PaintSettings s = strip_.settings();
  if (gains) {
    const double db = b->gain.at(0.0);
    if (std::fabs(db) >= PaintSettings::kMinDb - 0.05) s.boost = db > 0.0, s.strength = std::fabs(db);
  }
  s.width = widthOfQ(b->q.at(0.0));
  s.dynamic = b->dynamic;
  if (b->dynamic) s.threshold = b->threshold.at(0.0);
  strip_.setSettings(s);
  seen_ = strip_.settings();
}

double EqLines::does(const doc::PaintBand& b) const {
  if (!doc::bandTypeHasGain(b.type)) return 0.0;
  return b.dynamic ? nowDb ? static_cast<double>(nowDb(b.id)) : 0.0 : b.gain.at(0.0);
}

std::optional<double> EqLines::threshold(const doc::PaintBand* b, double hz, double q, double db) const {
  return thresholdAt ? thresholdAt(hz, q, b != nullptr ? b->type : 4u, db) : std::nullopt;
}

void EqLines::moved() {
  if (!eq_ || !damage) return;
  for (const Drawn& d : dynamic_)
    if (const doc::PaintBand* b = band(d.band); b != nullptr && std::abs(int{fillOf(does(*b), true, b->id == hover_ || b->id == selected_, eq_->active && b->active ? 1.0f : 0.35f)} - int{d.fill}) > 1)
      damage(d.at);
}

bool EqLines::edit(const doc::ops::PaintBandEdit& e, const char* label, uint64_t key) {
  // VS.24: held as a line while a stroke that was let go before went into it: its knobs would switch the stroke off.
  if (const doc::PaintBand* b = band(e.band); b != nullptr && !b->still() && !e.remove) {
    ctx_.setStatus(std::string(label) + ": this band has automation now, its knobs are not what plays.");
    return false;
  }
  const ViewContext::NoTouch still(ctx_);
  const doc::ops::EditResult r = doc::ops::paintBands(*ctx_.doc(), ctx_.store().ids(), target_, std::span(&e, 1), label);
  if (!r.ok()) {
    ctx_.setStatus(std::string(label) + ": " + r.error().message);
    return false;
  }
  if (!r->empty()) {
    const Status st = key != 0 ? ctx_.store().dispatchCoalescing(r->command, key) : ctx_.store().dispatch(r->command);
    if (!st.ok()) {
      ctx_.setStatus(std::string(label) + ": " + st.error().message);
      return false;
    }
  }
  if (r->devices[0] != target_.eq) {
    target_.eq = r->devices[0];
    if (onEq) onEq(target_.eq);
  }
  documentChanged();  // (the window tells it too; not everybody has a window)
  if (!e.remove && !e.band.valid() && r->devices.size() > 1) select(r->devices[1]), drawn_ = selected_;
  return true;
}

bool EqLines::begin(const char* label) {
  if (open_ || ctx_.store().inGesture()) return open_;
  open_ = ctx_.store().beginGesture(label).ok();
  return open_;
}

void EqLines::end(bool keep) {
  if (!std::exchange(open_, false)) return;
  const Status st = keep ? ctx_.store().commitGesture() : ctx_.store().cancelGesture();
  if (!st.ok()) ctx_.setStatus(st.error().message);
  documentChanged();
}

bool EqLines::remove(doc::DeviceId id) {
  doc::ops::PaintBandEdit e;
  e.band = id;
  e.remove = true;
  return edit(e, "Remove EQ Line");
}

// ---- the strip ---------------------------------------------------------------------------------------------------------------

void EqLines::settingsTurned(ToolStrip::Phase p) {
  const PaintSettings was = std::exchange(seen_, strip_.settings());
  wheelKey_ = 0;
  const doc::PaintBand* b = band(selected_);
  if (p == ToolStrip::Phase::End || p == ToolStrip::Phase::Cancel) {
    if (!dragged_.valid()) end(p == ToolStrip::Phase::End);
    return;
  }
  if (b == nullptr || dragged_.valid()) return;  // (only what is drawn next)
  if (p == ToolStrip::Phase::Begin) return;      // (the store's gesture begins with the first change)
  const PaintSettings& s = strip_.settings();
  if (b->id == drawn_ && s.boost != was.boost) {
    select({});
    return;
  }
  doc::ops::PaintBandEdit e;
  e.band = b->id;
  // What was turned, not what the strip cannot show of the band: a gain under its least strength, a Q beyond its widths.
  if (doc::bandTypeHasGain(b->type)) {
    if (s.strength != was.strength) e.gainDb = s.db();
    else if (s.boost != was.boost) e.gainDb = s.boost ? std::fabs(b->gain.at(0.0)) : -std::fabs(b->gain.at(0.0));
    if (s.dynamic != b->dynamic) {
      e.dynamic = s.dynamic;
      if (s.dynamic && !b->threshold.block.valid()) e.thresholdDb = threshold(b, b->frequency.at(0.0), b->q.at(0.0), b->gain.at(0.0));
    } else if (b->dynamic && s.threshold != was.threshold) {
      e.thresholdDb = s.threshold;
    }
  }
  if (s.width != was.width) e.q = qOfWidth(s.width);
  if (!e.gainDb && !e.q && !e.dynamic && !e.thresholdDb) return;
  if (begin("EQ Line")) (void)edit(e, "EQ Line");
}

// ---- the pointer -------------------------------------------------------------------------------------------------------------

void EqLines::hoverAt(Vec2 p, const PlotMap& map) {
  const doc::PaintBand* b = hit(p.y, map);
  const doc::DeviceId id = b != nullptr ? b->id : doc::DeviceId{};
  if (id != wheeled_) wheelKey_ = 0;
  if (id == hover_) return;
  hover_ = id;
  redraw();
}

bool EqLines::pointer(const PointerEvent& e, const PlotMap& map) {
  if (!target_.track.valid()) return false;
  switch (e.type) {
    case PointerType::Down: {
      if (dragged_.valid()) return true;  // (another button during a drag)
      wheelKey_ = 0;
      const doc::PaintBand* b = hit(e.pos.y, map);
      if (e.button == PointerButton::Right) {
        if (b == nullptr) return false;
        (void)remove(b->id);
        hoverAt(e.pos, map);
        return true;
      }
      if (e.button != PointerButton::Left) return false;
      if (b == nullptr) {
        const PaintSettings& s = strip_.settings();
        doc::ops::PaintBandEdit add;
        add.hz = std::clamp(static_cast<double>(map.hzAt(e.pos.y)), kMinHz, kMaxHz);
        add.q = qOfWidth(s.width);
        add.gainDb = s.db();
        if (s.dynamic) add.dynamic = true, add.thresholdDb = threshold(nullptr, *add.hz, *add.q, *add.gainDb);
        if (!begin("EQ Line")) return true;
        if (!edit(add, "EQ Line")) {
          end(false);
          return true;
        }
      } else {
        select(b->id);
        drawn_ = {};
      }
      dragged_ = hover_ = selected_;
      resting_ = b != nullptr, placing_ = b == nullptr;
      lastY_ = e.pos.y;
      if (const doc::PaintBand* now = band(dragged_); now != nullptr) row_ = dsp::sourceRowOf(static_cast<float>(now->frequency.at(0.0)));
      return true;
    }
    case PointerType::Move: {
      if (!dragged_.valid()) {
        hoverAt(e.pos, map);
        return false;  // (the pane's own business goes on)
      }
      const doc::PaintBand* b = band(dragged_);
      if (b == nullptr || e.pos.y == lastY_) return true;
      if (resting_) {
        if (std::fabs(e.pos.y - lastY_) < kSlip * map.scale) return true;
        resting_ = false;  // (and all of the way counts: the line is where the pointer has it)
      }
      const double way = map.rowAt(e.pos.y) - map.rowAt(lastY_);
      lastY_ = e.pos.y;
      row_ = std::clamp(row_ + way * ((e.mods & mod::kShift) != 0 ? 0.1 : 1.0), 0.0, static_cast<double>(dsp::SourceColumn::kRows));
      doc::ops::PaintBandEdit move;
      move.band = dragged_;
      move.hz = std::clamp(static_cast<double>(dsp::sourceRowHz(static_cast<float>(row_))), kMinHz, kMaxHz);
      if (placing_ && b->dynamic) move.thresholdDb = threshold(b, *move.hz, b->q.at(0.0), b->gain.at(0.0));
      if (begin("Move EQ Line")) (void)edit(move, "Move EQ Line");
      return true;
    }
    case PointerType::Up:
      if (!dragged_.valid()) return false;
      if (e.button == PointerButton::Left) {
        dragged_ = {};
        end(true);
        hoverAt(e.pos, map);
      }
      return true;
    case PointerType::Wheel: {
      const doc::PaintBand* b = dragged_.valid() ? band(dragged_) : hit(e.pos.y, map);
      if (b == nullptr || e.wheel.y == 0.0f || (e.mods & (mod::kCtrl | mod::kAlt | mod::kShift | mod::kSuper)) != 0) return false;
      const doc::DeviceId id = b->id;
      // A new run also where the width is not what the last step made of it: an undo, the EQ's own panel.
      if (wheelKey_ == 0 || wheeled_ != id || std::fabs(widthOfQ(b->q.at(0.0)) / wheelWidth_ - 1.0) > 0.01) {
        // (steps never read back: what the knob rounds does not add up)
        wheelKey_ = uint64_t{0x4551} << 32 | ctx_.store().ids().device().value;
        wheeled_ = id;
        wheelWidth_ = widthOfQ(b->q.at(0.0));
      }
      wheelWidth_ = std::clamp(wheelWidth_ * std::exp2(kWidthPerNotch * static_cast<double>(e.wheel.y)), PaintSettings::kMinWidth, PaintSettings::kMaxWidth);
      doc::ops::PaintBandEdit w;
      w.band = id;
      w.q = qOfWidth(wheelWidth_);
      if (dragged_.valid()) {
        if (begin("EQ Line")) (void)edit(w, "EQ Line");
      } else {
        (void)edit(w, "EQ Line Width", wheelKey_);
      }
      select(id);
      return true;
    }
    default: return false;
  }
}

void EqLines::leave() {
  wheelKey_ = 0;
  if (std::exchange(hover_, {}).valid()) redraw();
}

bool EqLines::cancel() {
  const bool any = dragged_.valid() || open_;
  dragged_ = {};
  end(false);
  return any;
}

bool EqLines::key(const KeyEvent& e) {
  if (!e.down || dragged_.valid() || (e.mods & mod::kChordMask) != mod::kNone || (e.key != key::kDelete && e.key != key::kBackspace)) return false;
  if (band(selected_) == nullptr) return false;
  (void)remove(selected_);
  return true;
}

Cursor EqLines::cursorAt(Vec2 p, const PlotMap& map) const {
  if (dragged_.valid() || hit(p.y, map) != nullptr) return Cursor::ResizeNS;
  return target_.track.valid() ? Cursor::Crosshair : Cursor::Arrow;
}

// ---- the picture -------------------------------------------------------------------------------------------------------------

// VS.13: over the turned picture: a line across all of its time.
void EqLines::lines(const PlotMap& map, const std::function<void(const Line&)>& draw) const {
  if (!eq_ || eq_->form != doc::EqForm::Plain || map.rect.empty()) return;
  for (const doc::PaintBand& b : eq_->bands) {
    if (!shown(b)) continue;
    const float y = map.yOfHz(static_cast<float>(b.frequency.at(0.0)));
    if (y < static_cast<float>(map.rect.y) || y > static_cast<float>(map.rect.bottom())) continue;
    const bool lit = b.id == hover_ || b.id == selected_;
    const float on = eq_->active && b.active ? 1.0f : 0.35f;
    const Vec2 ends[2] = {{static_cast<float>(map.rect.x), y}, {static_cast<float>(map.rect.right()), y}};
    draw({ends, withAlpha(tintOf(b), static_cast<uint8_t>(std::lround(on * (lit ? 240.0f : 150.0f)))), (b.id == selected_ ? 2.0f : 1.25f) * map.scale, true, b.dynamic, true});
  }
}

void EqLines::paint(PaintContext& ctx, const PlotMap& map) {
  dynamic_.clear();
  if (!eq_ || eq_->form != doc::EqForm::Plain || map.rect.empty()) return;
  const float x0 = static_cast<float>(map.rect.x), x1 = static_cast<float>(map.rect.right());
  const float y0 = static_cast<float>(map.rect.y), y1 = static_cast<float>(map.rect.bottom());
  const float px = std::max(1.0f, std::round(map.scale));
  const FontId font = ctx.res.uiFonts != nullptr ? ctx.res.uiFonts->small : kNoFont;
  for (const bool front : {false, true}) {  // the ones that are pointed at or selected over the others
    for (const doc::PaintBand& b : eq_->bands) {
      const bool lit = b.id == hover_ || b.id == selected_;
      if (!shown(b) || lit != front) continue;
      const bool gains = doc::bandTypeHasGain(b.type);
      const double db = gains ? b.gain.at(0.0) : 0.0;
      const Rgba tint = tintOf(b);
      const float on = eq_->active && b.active ? 1.0f : 0.35f;
      auto [top, bottom] = edges(b, map);
      top = std::clamp(std::round(top), y0, y1), bottom = std::clamp(std::round(bottom), y0, y1);
      if (bottom > top && (lit || marks == MarkLook::Off)) {  // (else the picture has what it does)
        const bool soft = marks == MarkLook::Cloud || marks == MarkLook::Contours;  // (no box over what the picture has without one)
        const uint8_t fill = soft ? uint8_t{0} : fillOf(b.dynamic ? does(b) : db, gains, lit, on);
        if (fill != 0) ctx.dl.addRectFilled({x0, top, x1, bottom}, withAlpha(tint, fill));
        if (b.dynamic && !soft) dynamic_.push_back({b.id, {map.rect.x, static_cast<int32_t>(top), map.rect.w, static_cast<int32_t>(bottom - top)}, fill});
        const auto edge = static_cast<uint8_t>(std::lround(on * (lit ? 110.0f : 60.0f)));
        if (top > y0) ctx.dl.addRectFilled({x0, top, x1, top + px}, withAlpha(tint, edge));
        if (bottom < y1) ctx.dl.addRectFilled({x0, bottom - px, x1, bottom}, withAlpha(tint, edge));
      }
      const double hz = b.frequency.at(0.0);
      const float y = std::round(map.yOfHz(static_cast<float>(hz)));
      if (y < y0 - px || y > y1) continue;
      const float half = b.id == selected_ ? px : 0.5f * px;
      const Rgba line = withAlpha(tint, static_cast<uint8_t>(std::lround(on * (lit ? 240.0f : 170.0f))));
      const float step = b.dynamic ? std::round(9.0f * map.scale) : x1 - x0, dash = b.dynamic ? std::round(5.0f * map.scale) : x1 - x0;
      for (float x = x0; x < x1; x += std::max(1.0f, step)) ctx.dl.addRectFilled({x, y - std::floor(half), std::min(x + dash, x1), y - std::floor(half) + 2.0f * half}, line);
      if (!lit || ctx.res.text == nullptr || font == kNoFont) continue;
      // What it is, over the line at the left, or under it where there is no room.
      std::string text = frequency(hz);
      if (gains) text += "  " + decibels(db);
      if (b.dynamic) text += "  over " + decibels(b.threshold.at(0.0));
      const int32_t h = ctx.scale.px(15.0f), pad = ctx.scale.px(5.0f), gap = ctx.scale.px(3.0f), w = ctx.res.text->measure(font, text) + 2 * pad;
      const int32_t at = static_cast<int32_t>(y);
      const IRect box{map.rect.x + gap, at - gap - h >= map.rect.y ? at - gap - h : at + gap, w, h};
      ctx.dl.addRoundedRectFilled(box.toRect(), static_cast<float>(ctx.scale.px(3.0f)), rgba(12, 12, 14, 200));
      (void)paint::text(ctx, font, box, text, tint, TextAlign::Left, pad, 0);
    }
  }
}

}  // namespace pq::views::visualizer
