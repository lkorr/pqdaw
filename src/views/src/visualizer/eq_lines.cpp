#include "eq_lines.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>

#include "../common/paint.h"
#include "../panel/cable_source.h"
#include "eq_marks.h"
#include "eq_shape.h"
#include "pq/document/edit_eq_path.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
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

constexpr double kFlatQ = 0.70710678118654752;  // a shelf's and a filter's without a hump
constexpr double kSideDb = 6.0;                 // per octave: on either side of one stage of the EQ's Band Pass
double widthOf(const doc::PaintBand& b) noexcept { return widthOfQ(b.q.at(0.0), b.type == kBandPass ? b.stages : 1); }
uint32_t stagesOf(uint32_t type, double slope) noexcept { return static_cast<uint32_t>(std::clamp(std::round(slope / (type == kBandPass ? kSideDb : PaintSettings::kStageDb)), 1.0, 64.0)); }
// What the strip says of a line of this kind: its Q, its stages.
double qFor(uint32_t type, const PaintSettings& s) noexcept {
  if (type == kBandPass) return qOfWidth(s.range, stagesOf(type, s.slope));
  return type < kBandPass || doc::bandTypeHasStages(type) ? kFlatQ : qOfWidth(s.width);
}

// Its lower and upper edge, device px (top < bottom), within the picture's.
std::pair<float, float> edges(const doc::PaintBand& b, const PlotMap& map) noexcept {
  const double hz = b.frequency.at(0.0), half = std::exp2(0.5 * widthOf(b));
  const Reach r = reachOf(b.type);
  const float top = r == Reach::Above ? static_cast<float>(map.rect.y) : map.yOfHz(static_cast<float>(r == Reach::Below ? hz : hz * half));
  const float bottom = r == Reach::Below ? static_cast<float>(map.rect.bottom()) : map.yOfHz(static_cast<float>(r == Reach::Above ? hz : hz / half));
  return {top, bottom};
}

constexpr uint32_t kFilterType[2] = {static_cast<uint32_t>(dsp::SvfMode::Highpass), static_cast<uint32_t>(dsp::SvfMode::Lowpass)};  // [EqLines::End]
constexpr uint8_t kSoftFill = 18;

}  // namespace

std::string paintedName(const doc::Project& p, doc::TrackId t) {
  if (p.master && p.master->id == t) return "Master";
  const doc::Track* at = doc::findTrackPtr(p, t);
  return at != nullptr ? at->name : std::string();
}

// (By how much the Q of each of `stages` in series is less, for all of them to be as wide as one.)
static double narrower(uint32_t stages) noexcept { return stages <= 1 ? 1.0 : std::sqrt(std::exp2(1.0 / stages) - 1.0); }
double widthOfQ(double q, uint32_t stages) noexcept { return 2.0 * std::asinh(0.5 * narrower(stages) / std::max(q, 1e-3)) / std::log(2.0); }
double qOfWidth(double octaves, uint32_t stages) noexcept { return 0.5 * narrower(stages) / std::sinh(0.5 * std::log(2.0) * std::max(octaves, 1e-3)); }
double widestPass(uint32_t stages) noexcept {
  constexpr double kLeastQ = 0.1;  // (doc::ops::paintBands)
  return std::min(PaintSettings::kMaxRange, widthOfQ(kLeastQ, stages));
}

std::string frequencyText(double hz) {
  char t[32];
  if (hz < 1000.0) std::snprintf(t, sizeof t, "%.0f Hz", hz);
  else std::snprintf(t, sizeof t, hz < 10000.0 ? "%.2f kHz" : "%.1f kHz", hz / 1000.0);
  return t;
}

// ---- the document ----------------------------------------------------------------------------------------------------------

void EqLines::setTarget(const doc::PaintTarget& t) {
  if (t == target_) return;
  (void)cancel();
  target_ = t;
  ghost_.reset();
  documentChanged();  // (what was selected in another EQ is not in this one)
}

void EqLines::documentChanged() {
  std::optional<doc::PaintEq> now = target_.track.valid() ? doc::paintEq(*ctx_.doc(), target_) : std::nullopt;
  const auto ids = [](const std::optional<doc::PaintEq>& e) { return e ? e->id : doc::DeviceId{}; };
  if (now == eq_ && ids(now) == ids(eq_)) return;
  // What is held is gone, undone or taken away elsewhere: a line, a filter (not one that the hand itself has pulled out), what the strip changes.
  // Before anything here is made of it: a control of the strip that is put away under the hand keeps what it was turned to.
  if (const doc::DeviceId held = dragged_.valid() ? dragged_ : pulling_ ? (gone_ ? doc::DeviceId{} : held_) : open_ ? selected_ : doc::DeviceId{};
      !own_ && held.valid() && (!now || std::none_of(now->bands.begin(), now->bands.end(), [&](const doc::PaintBand& b) { return b.id == held; }))) {
    if (lost) lost();
    (void)cancel();
    return documentChanged();
  }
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
  if (strip_.mode() == PlotMode::EqBrush) return;  // (a band taken in the turned view's front edge: the strip is the brush's)
  if (b != nullptr && endOf(*b) && !inHand()) return;  // (VS.35: a filter pulled in with another tool)
  strip_.setKind(b != nullptr ? std::optional(b->type) : std::nullopt);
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
  if (doc::bandTypeHasGain(b->type)) {
    const double db = b->gain.at(0.0);
    if (std::fabs(db) >= PaintSettings::kMinDb - 0.05) s.boost = db > 0.0, s.strength = std::fabs(db);
  }
  // (Only what this kind has a control for: the Q of a Low Pass is not the next bell's width.)
  if (b->type == kBandPass) s.range = widthOf(*b), s.slope = kSideDb * b->stages;
  else if (endOf(*b)) s.slope = PaintSettings::kStageDb * b->stages;
  else if (!doc::bandTypeHasGain(b->type) || b->type == kBell) s.width = widthOf(*b);
  if (!endOf(*b) && b->type != kBandPass) s.dynamic = b->dynamic;
  if (b->dynamic) s.threshold = b->threshold.at(0.0);
  strip_.setSettings(s);
  seen_ = strip_.settings();
}

double EqLines::does(const doc::PaintBand& b) const {
  if (!doc::bandTypeHasGain(b.type)) return 0.0;
  return b.dynamic ? nowDb ? static_cast<double>(nowDb(b.id)) : 0.0 : b.gain.at(0.0);
}

std::optional<double> EqLines::threshold(uint32_t type, double hz, double q, double db) const { return thresholdAt ? thresholdAt(hz, q, type, db) : std::nullopt; }

void EqLines::moved() {
  if (!eq_ || !damage) return;
  for (const Drawn& d : dynamic_)
    if (const doc::PaintBand* b = band(d.band); b != nullptr && std::abs(int{fillOf(does(*b), true, b->id == hover_ || b->id == selected_, eq_->active && b->active ? 1.0f : 0.35f)} - int{d.fill}) > 1)
      damage(d.at);
}

bool EqLines::edit(std::span<const doc::ops::PaintBandEdit> edits, const char* label, uint64_t key) {
  // VS.24: held as a line while a stroke that was let go before went into it: its knobs would switch the stroke off.
  for (const doc::ops::PaintBandEdit& e : edits)
    if (const doc::PaintBand* b = band(e.band); b != nullptr && !b->still() && !e.remove) {
      ctx_.setStatus(std::string(label) + ": this band has automation now, its knobs are not what plays.");
      return false;
    }
  const ViewContext::NoTouch still(ctx_);
  const doc::ops::EditResult r = doc::ops::paintBands(*ctx_.doc(), ctx_.store().ids(), target_, edits, label);
  if (!r.ok()) {
    ctx_.setStatus(std::string(label) + ": " + r.error().message);
    return false;
  }
  if (!r->empty()) {
    own_ = true;
    const Status st = key != 0 ? ctx_.store().dispatchCoalescing(r->command, key) : ctx_.store().dispatch(r->command);
    own_ = false;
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
  if (!edits.front().remove && !edits.front().band.valid() && r->devices.size() > 1) select(r->devices[1]), drawn_ = selected_;
  return true;
}

bool EqLines::begin(const char* label) {
  if (open_ || ctx_.store().inGesture()) return open_;
  open_ = ctx_.store().beginGesture(label).ok();
  return open_;
}

void EqLines::end(bool keep) {
  if (!std::exchange(open_, false)) return;
  if (ctx_.store().inGesture())  // (else another project was opened: it went with the old one)
    if (const Status st = keep ? ctx_.store().commitGesture() : ctx_.store().cancelGesture(); !st.ok()) ctx_.setStatus(st.error().message);
  documentChanged();
}

bool EqLines::remove(doc::DeviceId id) {
  doc::ops::PaintBandEdit e;
  e.band = id;
  e.remove = true;
  return edit(e, "Remove EQ Line");
}

// ---- the two filters (VS.35) -------------------------------------------------------------------------------------------------

const char* EqLines::nameOf(End e) noexcept { return e == End::Low ? "High-pass" : "Low-pass"; }

std::optional<EqLines::End> EqLines::endOf(const doc::PaintBand& b) noexcept {
  if (b.type == kFilterType[0]) return End::Low;
  if (b.type == kFilterType[1]) return End::High;
  return std::nullopt;
}

std::string EqLines::filterText(const doc::PaintBand& b) {
  const std::optional<End> e = endOf(b);
  char slope[32] = "";
  if (doc::bandTypeHasStages(b.type)) std::snprintf(slope, sizeof slope, "  %.0f dB/oct", PaintSettings::kStageDb * b.stages);
  return (e ? std::string(nameOf(*e)) + "  " : std::string()) + frequencyText(b.frequency.at(0.0)) + slope;
}

const doc::PaintBand* EqLines::filterAt(End e) const noexcept {
  const doc::PaintBand* out = nullptr;
  if (eq_ && eq_->form == doc::EqForm::Plain)
    for (const doc::PaintBand& b : eq_->bands) {
      if (!b.active || !b.still() || endOf(b) != e) continue;
      if (out == nullptr || (e == End::High) == (b.frequency.at(0.0) > out->frequency.at(0.0))) out = &b;
    }
  return out;
}

const doc::PaintBand* EqLines::filterUnder(float y, const PlotMap& map, bool* other) const noexcept {
  if (other != nullptr) *other = false;
  if (inHand()) {
    const doc::PaintBand* b = hit(y, map);
    if (b == nullptr || endOf(*b)) return b;
    if (other != nullptr) *other = true;
    return nullptr;
  }
  const doc::PaintBand* out = nullptr;
  float best = kGrab * map.scale;
  if (eq_ && eq_->form == doc::EqForm::Plain)
    for (const doc::PaintBand& b : eq_->bands) {
      if (!endOf(b) || !shown(b)) continue;
      if (const float d = std::fabs(map.yOfHz(static_cast<float>(b.frequency.at(0.0))) - y); d < best || (d == best && b.id == selected_)) best = d, out = &b;
    }
  return out;
}

void EqLines::setHand(const Hand& h) {
  if (h == hand_) return;
  const bool same = h.band == hand_.band && h.named == hand_.named;  // (only along the line: whoever moved it draws that part again)
  if (h.band != wheeled_) wheelKey_ = 0;
  hand_ = h;
  if (!same) redraw();
}

bool EqLines::pull(End e, doc::DeviceId id) {
  if (!target_.track.valid() || holding() || ctx_.store().inGesture()) return false;
  if (const std::string why = doc::paintRefusal(*ctx_.doc(), target_); !why.empty()) {
    ctx_.setStatus(std::string(nameOf(e)) + ": " + why);
    return false;
  }
  const doc::PaintBand* b = id.valid() ? band(id) : filterAt(e);
  if (id.valid() && b == nullptr) return false;
  pulling_ = e, held_ = b != nullptr ? b->id : doc::DeviceId{}, gone_ = false;
  wheelKey_ = 0;
  drawn_ = {};
  select(held_);
  return true;
}

void EqLines::pullTo(std::optional<double> hz) {
  if (!pulling_) return;
  const char* label = nameOf(*pulling_);
  if (!hz) {
    if (std::exchange(gone_, true)) return;
    end(false);  // (all since the press: one that was made was never there)
    if (band(held_) == nullptr) held_ = {};
    if (!held_.valid() || !begin(label)) return;
    doc::ops::PaintBandEdit e;
    e.band = held_, e.remove = true;
    (void)edit(e, label);
    return;
  }
  if (std::exchange(gone_, false)) end(false);  // (one that was there is there again)
  doc::ops::PaintBandEdit e;
  e.hz = std::clamp(*hz, kMinHz, kMaxHz);
  const bool there = band(held_) != nullptr;
  if (there) e.band = held_;
  else e.type = kFilterType[static_cast<size_t>(*pulling_)];
  if (!begin(label)) return;
  if (!edit(e, label)) {
    if (!there) end(false);
    return;
  }
  if (!there) held_ = selected_;
  else if (selected_ != held_) select(held_);
}

void EqLines::letGo() {
  if (!std::exchange(pulling_, std::nullopt)) return;
  held_ = {}, gone_ = false;
  end(true);
  redraw();
}

bool EqLines::slope(doc::DeviceId id, double notches) {
  const doc::PaintBand* b = band(id);
  if (b == nullptr || !doc::bandTypeHasStages(b->type) || !b->still()) return false;
  // (A new run also where the stages are not what the last step made of them: an undo, the EQ's own panel.)
  if (wheelKey_ == 0 || wheeled_ != id || wheelStages_ != b->stages) {
    wheelKey_ = uint64_t{0x4551} << 32 | ctx_.store().ids().device().value;
    wheeled_ = id, wheelStages_ = b->stages, notches_ = 0.0;
  }
  notches_ += notches;
  const double whole = std::trunc(notches_);
  notches_ -= whole;
  const auto to = static_cast<uint32_t>(std::clamp(static_cast<double>(b->stages) + whole, 1.0, 64.0));
  if (to == b->stages) return true;
  if (pulling_ && !begin(nameOf(*pulling_))) return true;
  const ViewContext::NoTouch still(ctx_);
  const doc::ops::EditResult r = doc::ops::setBandStages(*ctx_.doc(), id, to);
  const Status st = !r.ok() ? Status(r.error()) : open_ ? ctx_.store().dispatch(r->command) : ctx_.store().dispatchCoalescing(r->command, wheelKey_);
  if (!st.ok()) {
    ctx_.setStatus("Slope: " + st.error().message);
    return true;
  }
  wheelStages_ = to;
  documentChanged();
  if (selected_ != id) select(id);
  return true;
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
      if (s.dynamic && !b->threshold.block.valid()) e.thresholdDb = threshold(b->type, b->frequency.at(0.0), b->q.at(0.0), b->gain.at(0.0));
    } else if (b->dynamic && s.threshold != was.threshold) {
      e.thresholdDb = s.threshold;
    }
  }
  if (s.width != was.width && b->type != kBandPass) e.q = qOfWidth(s.width);
  if (const uint32_t stages = stagesOf(b->type, s.slope); s.slope != was.slope && doc::bandTypeHasStages(b->type) && stages != b->stages) e.stages = stages;
  if (b->type == kBandPass && (e.stages || s.range != was.range)) e.q = qFor(kBandPass, s);  // (another slope, as wide as it was)
  if (!e.gainDb && !e.q && !e.dynamic && !e.thresholdDb && !e.stages) return;
  if (begin("EQ Line")) (void)edit(e, "EQ Line");
}

void EqLines::shapePicked(uint32_t type) {
  wheelKey_ = 0;
  const doc::PaintBand* b = band(selected_);
  if (b == nullptr || holding()) return;
  if (b->id == drawn_) {
    select({});
    return;
  }
  if (b->type == type) return;
  // The same line as another kind: with what the strip has for that, and the gain it has if it had one.
  const PaintSettings& s = strip_.settings();
  doc::ops::PaintBandEdit e;
  e.band = b->id, e.type = type, e.q = qFor(type, s);
  if (type <= kBandPass) e.stages = stagesOf(type, s.slope);
  else if (doc::bandTypeHasStages(b->type)) e.stages = 1;
  if (!doc::bandTypeHasGain(type)) {
    if (b->dynamic) e.dynamic = false;
  } else if (!doc::bandTypeHasGain(b->type) || std::fabs(b->gain.at(0.0)) < PaintSettings::kMinDb) {
    e.gainDb = s.db();
  }
  // (There is one High Pass and one Low Pass: that one comes here, and the line is no more.)
  const doc::PaintBand* one = nullptr;
  for (const End end : {End::Low, End::High})
    if (type == kFilterType[static_cast<size_t>(end)]) one = filterAt(end);
  if (one != nullptr) {
    doc::ops::PaintBandEdit both[2];
    both[0].band = one->id, both[0].hz = b->frequency.at(0.0), both[0].q = e.q, both[0].stages = e.stages;
    both[1].band = b->id, both[1].remove = true;
    const doc::DeviceId id = one->id;
    if (edit(both, "EQ Line Shape")) select(id), ctx_.setStatus("There is one " + shapeName(type) + ": it is here now, in place of the line.");
    return;
  }
  const doc::DeviceId id = b->id;
  if (edit(e, "EQ Line Shape")) select(id), ctx_.setStatus("The selected line is a " + shapeName(type) + " now. To draw one beside it, press Esc and click.");
}

// ---- the pointer -------------------------------------------------------------------------------------------------------------

void EqLines::hoverAt(Vec2 p, const PlotMap& map) {
  const doc::PaintBand* b = hit(p.y, map);
  const doc::DeviceId id = b != nullptr ? b->id : doc::DeviceId{};
  setGhost(b == nullptr && !dragged_.valid() ? std::optional(std::clamp(static_cast<double>(map.hzAt(p.y)), kMinHz, kMaxHz)) : std::nullopt, map);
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
      setGhost(std::nullopt, map);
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
        if (s.shape != kBell) add.type = s.shape;
        add.q = qFor(s.shape, s);
        if (s.shape <= kBandPass) add.stages = stagesOf(s.shape, s.slope);
        else add.gainDb = s.db();
        if (s.dynamic && add.gainDb) add.dynamic = true, add.thresholdDb = threshold(s.shape, *add.hz, *add.q, *add.gainDb);
        // (There is one High Pass and one Low Pass: it comes here.)
        for (const End end : {End::Low, End::High})
          if (s.shape == kFilterType[static_cast<size_t>(end)])
            if (const doc::PaintBand* there = filterAt(end); there != nullptr) add.band = there->id, add.type.reset();
        if (!begin("EQ Line")) return true;
        if (!edit(add, "EQ Line")) {
          end(false);
          return true;
        }
        if (add.band.valid()) select(add.band), drawn_ = selected_;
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
      if (placing_ && b->dynamic) move.thresholdDb = threshold(b->type, *move.hz, b->q.at(0.0), b->gain.at(0.0));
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
      if (endOf(*b)) return slope(b->id, static_cast<double>(e.wheel.y));
      const doc::DeviceId id = b->id;
      // A new run also where the width is not what the last step made of it: an undo, the EQ's own panel.
      if (wheelKey_ == 0 || wheeled_ != id || std::fabs(widthOf(*b) / wheelWidth_ - 1.0) > 0.01) {
        // (steps never read back: what the knob rounds does not add up)
        wheelKey_ = uint64_t{0x4551} << 32 | ctx_.store().ids().device().value;
        wheeled_ = id;
        wheelWidth_ = widthOf(*b);
      }
      const bool passes = b->type == kBandPass;
      wheelWidth_ = std::clamp(wheelWidth_ * std::exp2(kWidthPerNotch * static_cast<double>(e.wheel.y)), passes ? PaintSettings::kMinRange : PaintSettings::kMinWidth,
                               passes ? widestPass(b->stages) : PaintSettings::kMaxWidth);
      doc::ops::PaintBandEdit w;
      w.band = id;
      w.q = qOfWidth(wheelWidth_, passes ? b->stages : 1);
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
  if (!hand_.band.valid()) wheelKey_ = 0;
  if (std::exchange(hover_, {}).valid()) redraw();
  if (std::exchange(ghost_, std::nullopt) && damage) damage(ghostAt_);
}

// ---- the line before the click -------------------------------------------------------------------------------------------------

constexpr float kGhostReach = 34.0f;  // logical px, as at the EQ Brush's pointer (eq_path.cpp)

EqLines::Sides EqLines::ghostSides(const PlotMap& map) const noexcept {
  const PaintSettings& s = strip_.settings();
  doc::EqPath as;
  as.type = s.shape, as.width = std::min(s.range, widestPass(stagesOf(s.shape, s.slope)));
  const doc::PathSides sides = doc::pathSides(as, ghost_.value_or(1000.0));
  Sides out;
  for (; out.count < sides.count; ++out.count)
    out.y[out.count] = map.yOfHz(static_cast<float>(sides.hz[out.count])), out.way[out.count] = reachOf(sides.type[out.count]) == Reach::Above ? -1.0f : 1.0f;
  return out;
}

std::pair<float, float> EqLines::ghostEdges(const PlotMap& map) const noexcept {
  if (strip_.settings().shape != kBell) {
    const Sides s = ghostSides(map);
    std::pair<float, float> out{s.y[0], s.y[0]};
    for (uint32_t i = 0; i < s.count; ++i) {
      const float to = s.y[i] + s.way[i] * kGhostReach * map.scale;
      out = {std::min({out.first, s.y[i], to}), std::max({out.second, s.y[i], to})};
    }
    return out;
  }
  const double hz = ghost_.value_or(1000.0), half = std::exp2(0.5 * strip_.settings().width);
  return {map.yOfHz(static_cast<float>(hz * half)), map.yOfHz(static_cast<float>(hz / half))};
}

IRect EqLines::ghostRect(const PlotMap& map) const noexcept {
  if (!ghost_) return {};
  const auto [top, bottom] = ghostEdges(map);
  const auto a = static_cast<int32_t>(std::floor(top)) - 2, b = static_cast<int32_t>(std::ceil(bottom)) + 2;
  return intersect({map.rect.x, a, map.rect.w, b - a}, map.rect);
}

void EqLines::setGhost(std::optional<double> hz, const PlotMap& map) {
  if (hz == ghost_) return;
  const IRect was = std::exchange(ghostAt_, {});
  ghost_ = hz;
  ghostAt_ = ghostRect(map);
  if (!damage) return;
  if (!was.empty()) damage(was);
  if (!ghostAt_.empty()) damage(ghostAt_);
}

PlotTool::Word EqLines::says(Vec2 p, const PlotMap& map) const {
  if (!target_.track.valid() || dragged_.valid() || hit(p.y, map) != nullptr) return {};
  const PaintSettings& s = strip_.settings();
  const bool gains = doc::bandTypeHasGain(s.shape);
  std::string what = s.shape == kBell ? std::string() : shapeName(s.shape);
  if (gains) {
    char db[24];
    std::snprintf(db, sizeof db, "%s%.3g dB", s.boost ? "+" : "\xE2\x88\x92", s.strength);
    what += std::string(what.empty() ? "" : " ") + (s.dynamic ? "up to " : "") + db;
  }
  return {"Click: " + what + " on " + paintedName(*ctx_.doc(), target_.track), gains && s.boost ? kMarkBoost : kMarkCut};
}

// Its edges are where half of its dB are left, as a line's are; between them as much colour as the marks will show there, but weaker.
void EqLines::paintGhost(PaintContext& ctx, const PlotMap& map) const {
  if (!ghost_) return;
  const double db = strip_.settings().db();
  const float x0 = static_cast<float>(map.rect.x), x1 = static_cast<float>(map.rect.right());
  const float y0 = static_cast<float>(map.rect.y), y1 = static_cast<float>(map.rect.bottom());
  const float px = std::max(1.0f, std::round(map.scale));
  const auto dashed = [&](float at) {
    const float step = std::max(2.0f, std::round(9.0f * map.scale)), dash = std::round(5.0f * map.scale), y = std::round(at - 0.5f * px);
    if (y < y0 || y + px > y1) return;
    for (float x = x0; x < x1; x += step) ctx.dl.addRectFilled({x, y, std::min(x + dash, x1), y + px}, rgba(255, 255, 255, 170));
  };
  if (const PaintSettings& now = strip_.settings(); now.shape != kBell) {
    // Its line, or a Band Pass's two, and from there on what goes (comes, of a boost).
    const Rgba ink = doc::bandTypeHasGain(now.shape) && now.boost ? kMarkBoost : kMarkCut;
    const Sides s = ghostSides(map);
    const float reach = kGhostReach * map.scale;
    for (uint32_t i = 0; i < s.count; ++i) {
      const float to = s.y[i] + s.way[i] * reach, a = std::clamp(std::min(s.y[i], to), y0, y1), z = std::clamp(std::max(s.y[i], to), y0, y1);
      const auto inkAt = [&](float y) { return withAlpha(ink, static_cast<uint8_t>(std::lround(105.0f * std::clamp(1.0f - std::fabs(y - s.y[i]) / reach, 0.0f, 1.0f)))); };
      if (z > a) ctx.dl.addRectFilledMultiColor({x0, a, x1, z}, inkAt(a), inkAt(a), inkAt(z), inkAt(z));
      dashed(s.y[i]);
    }
    return;
  }
  auto [top, bottom] = ghostEdges(map);
  const float middle = map.yOfHz(static_cast<float>(*ghost_)), half = std::max(1.0f, 0.5f * (bottom - top));
  constexpr int kSteps = 10;  // each way, to twice its width
  const auto inkAt = [&](int i) {
    const double x = 2.0 * std::abs(i) / kSteps;
    return withAlpha(db < 0.0 ? kMarkCut : kMarkBoost, static_cast<uint8_t>(std::lround(110.0f * cloudOf(1.0 / (1.0 + x * x), std::fabs(db)))));
  };
  for (int i = -kSteps; i < kSteps; ++i) {
    const float a = std::clamp(middle + 2.0f * half * static_cast<float>(i) / kSteps, y0, y1), z = std::clamp(middle + 2.0f * half * static_cast<float>(i + 1) / kSteps, y0, y1);
    if (z > a) ctx.dl.addRectFilledMultiColor({x0, a, x1, z}, inkAt(i), inkAt(i), inkAt(i + 1), inkAt(i + 1));
  }
  constexpr Rgba kEdge = rgba(255, 255, 255, 120);
  top = std::round(top), bottom = std::round(bottom);
  if (top > y0 && top < y1) ctx.dl.addRectFilled({x0, top, x1, top + px}, kEdge);
  if (bottom < y1 && bottom > y0) ctx.dl.addRectFilled({x0, bottom - px, x1, bottom}, kEdge);
  dashed(middle);
}

bool EqLines::cancel() {
  const bool any = holding();
  dragged_ = {};
  pulling_.reset(), held_ = {}, gone_ = false;
  end(false);
  return any;
}

bool EqLines::key(const KeyEvent& e) {
  if (!e.down || dragged_.valid() || pulling_ || (e.mods & mod::kChordMask) != mod::kNone || (e.key != key::kDelete && e.key != key::kBackspace)) return false;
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
  if (map.rect.empty()) return;
  if (ghost_) {
    Sides s;
    if (strip_.settings().shape != kBell) s = ghostSides(map);
    else s.count = 1, s.y[0] = map.yOfHz(static_cast<float>(*ghost_));
    for (uint32_t i = 0; i < s.count; ++i) {
      if (s.y[i] < static_cast<float>(map.rect.y) || s.y[i] > static_cast<float>(map.rect.bottom())) continue;
      const Vec2 ends[2] = {{static_cast<float>(map.rect.x), s.y[i]}, {static_cast<float>(map.rect.right()), s.y[i]}};
      draw({ends, rgba(255, 255, 255, 170), map.scale, true, true, false});
    }
  }
  if (!eq_ || eq_->form != doc::EqForm::Plain) return;
  for (const doc::PaintBand& b : eq_->bands) {
    if (!shown(b)) continue;
    const float y = map.yOfHz(static_cast<float>(b.frequency.at(0.0)));
    if (y < static_cast<float>(map.rect.y) || y > static_cast<float>(map.rect.bottom())) continue;
    const bool lit = b.id == hover_ || b.id == selected_;
    const float on = eq_->active && b.active ? 1.0f : 0.35f;
    const Vec2 ends[2] = {{static_cast<float>(map.rect.x), y}, {static_cast<float>(map.rect.right()), y}};
    // (VS.37: one that is not seen has its grips all the same: the pointer finds it there, and then it is.)
    const float strong = lit ? 240.0f : middles ? 150.0f : 0.0f;
    draw({ends, withAlpha(tintOf(b), static_cast<uint8_t>(std::lround(on * strong))), (b.id == selected_ ? 2.0f : 1.25f) * map.scale, strong > 0.0f, b.dynamic, true});
  }
}

void EqLines::paint(PaintContext& ctx, const PlotMap& map) {
  dynamic_.clear();
  if (map.rect.empty()) return;
  paintGhost(ctx, map);
  if (!eq_ || eq_->form != doc::EqForm::Plain) return;
  for (const bool front : {false, true})  // the ones that are pointed at or selected over the others
    for (const doc::PaintBand& b : eq_->bands)
      if (const bool lit = b.id == hover_ || b.id == selected_ || b.id == hand_.band; shown(b) && lit == front && (lit || middles)) paintBand(ctx, map, b, lit);  // (what the others do the picture has)
}

void EqLines::paintFilters(PaintContext& ctx, const PlotMap& map) {
  if (!eq_ || eq_->form != doc::EqForm::Plain || map.rect.empty()) return;
  for (const bool front : {false, true})
    for (const doc::PaintBand& b : eq_->bands)
      if (const bool lit = b.id == selected_ || b.id == hand_.band; endOf(b) && shown(b) && lit == front && (lit || middles)) paintBand(ctx, map, b, lit);
}

void EqLines::paintBand(PaintContext& ctx, const PlotMap& map, const doc::PaintBand& b, bool filled) {
  const float x0 = static_cast<float>(map.rect.x), x1 = static_cast<float>(map.rect.right());
  const float y0 = static_cast<float>(map.rect.y), y1 = static_cast<float>(map.rect.bottom());
  const float px = std::max(1.0f, std::round(map.scale));
  const FontId font = ctx.res.uiFonts != nullptr ? ctx.res.uiFonts->small : kNoFont;
  const bool lit = b.id == hover_ || b.id == selected_ || b.id == hand_.band;
  const bool gains = doc::bandTypeHasGain(b.type);
  const double db = gains ? b.gain.at(0.0) : 0.0;
  const Rgba tint = tintOf(b);
  const float on = eq_->active && b.active ? 1.0f : 0.35f;
  auto [top, bottom] = edges(b, map);
  top = std::clamp(std::round(top), y0, y1), bottom = std::clamp(std::round(bottom), y0, y1);
  if (bottom > top && filled) {
    const bool soft = marks == MarkLook::Cloud || marks == MarkLook::Contours;  // (no box over what the picture has without one)
    // (VS.35: what a filter takes away is seen while it is pulled, however the picture shows it.)
    const uint8_t fill = !soft ? fillOf(b.dynamic ? does(b) : db, gains, lit, on) : lit && endOf(b) ? kSoftFill : uint8_t{0};
    if (fill != 0) ctx.dl.addRectFilled({x0, top, x1, bottom}, withAlpha(tint, fill));
    if (b.dynamic && !soft) dynamic_.push_back({b.id, {map.rect.x, static_cast<int32_t>(top), map.rect.w, static_cast<int32_t>(bottom - top)}, fill});
    const auto edge = static_cast<uint8_t>(std::lround(on * (lit ? 110.0f : 60.0f)));
    if (top > y0) ctx.dl.addRectFilled({x0, top, x1, top + px}, withAlpha(tint, edge));
    if (bottom < y1) ctx.dl.addRectFilled({x0, bottom - px, x1, bottom}, withAlpha(tint, edge));
  }
  const double hz = b.frequency.at(0.0);
  const float y = std::round(map.yOfHz(static_cast<float>(hz)));
  if (y < y0 - px || y > y1) return;
  const float half = b.id == selected_ ? px : 0.5f * px;
  const Rgba line = withAlpha(tint, static_cast<uint8_t>(std::lround(on * (lit ? 240.0f : inHand() ? 170.0f : 110.0f))));
  const float step = b.dynamic ? std::round(9.0f * map.scale) : x1 - x0, dash = b.dynamic ? std::round(5.0f * map.scale) : x1 - x0;
  for (float x = x0; x < x1; x += std::max(1.0f, step)) ctx.dl.addRectFilled({x, y - std::floor(half), std::min(x + dash, x1), y - std::floor(half) + 2.0f * half}, line);
  const bool pointed = b.id == hand_.band;
  if (!lit || (pointed && !hand_.named) || ctx.res.text == nullptr || font == kNoFont) return;
  // What it is, over the line at the left (a filter that is pointed at: beside the pointer), or under it where there is no room.
  std::string text = endOf(b) ? filterText(b) : b.type == kBell ? frequencyText(hz) : shapeName(b.type) + "  " + frequencyText(hz);
  if (gains) text += "  " + decibels(db);
  if (b.dynamic) text += "  over " + decibels(b.threshold.at(0.0));
  const int32_t h = ctx.scale.px(15.0f), pad = ctx.scale.px(5.0f), gap = ctx.scale.px(3.0f), w = ctx.res.text->measure(font, text) + 2 * pad;
  const int32_t at = static_cast<int32_t>(y);
  const int32_t left = map.rect.x + gap, right = std::max(left, map.rect.right() - gap - w), beside = static_cast<int32_t>(hand_.x) + ctx.scale.px(14.0f);
  const IRect box{pointed ? std::clamp(beside <= right ? beside : beside - w - ctx.scale.px(28.0f), left, right) : left, at - gap - h >= map.rect.y ? at - gap - h : at + gap, w, h};
  ctx.dl.addRoundedRectFilled(box.toRect(), static_cast<float>(ctx.scale.px(3.0f)), rgba(12, 12, 14, 200));
  (void)paint::text(ctx, font, box, text, tint, TextAlign::Left, pad, 0);
}

}  // namespace pq::views::visualizer
