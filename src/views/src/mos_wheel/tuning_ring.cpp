// TW.2b: the tuning ring. See tuning_ring.h.

#include "tuning_ring.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <string_view>
#include <utility>

#include "../common/paint.h"
#include "../common/voice_colour.h"
#include "circle_paint.h"
#include "mos_palette.h"
#include "pq/tuning/interval_names.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"

namespace pq::views {

using namespace pq::ui;
namespace tu = pq::tuning;

namespace {

constexpr double kPi = std::numbers::pi;

// Logical px.
constexpr float kSide = 68.0f;                   // left and right of the ring: a label of nine figures and its gap
constexpr float kTop = 44.0f, kUnder = 42.0f;    // above and below it: labels moved out by up to two lines
constexpr float kFoot = 46.0f;                   // the hint and the button
constexpr float kMinRadius = 40.0f, kHubRadius = 38.0f;
constexpr float kDotR = 5.0f, kDotLitR = 6.5f, kDotHitR = 12.0f;
constexpr float kLabelGap = 12.0f, kLabelH = 13.0f, kLabelLine = 14.0f;
constexpr float kReachX = 114.0f, kReachY = 58.0f;  // what a note's dot, glowless label and gap can cover, from the dot
constexpr size_t kLongestRatio = 9;                // "2187/2048"

constexpr uint64_t kOwnTag = uint64_t{5} << 56;  // the ids of the notes it sounds itself (CircleNotes has 1 to 4)

bool overlaps(const Rect& a, const Rect& b) noexcept { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }

IRect around(Vec2 c, float rx, float ry) noexcept {
  const auto x0 = static_cast<int32_t>(std::floor(c.x - rx)), y0 = static_cast<int32_t>(std::floor(c.y - ry));
  return {x0, y0, static_cast<int32_t>(std::ceil(c.x + rx)) - x0, static_cast<int32_t>(std::ceil(c.y + ry)) - y0};
}

// The exponents of a ratio of twos and threes: r = 2^two · 3^three.
bool fifthsOnly(const tu::Rational& r, int& two, int& three) noexcept {
  two = three = 0;
  const auto divide = [](int64_t v, int64_t p, int& count, int by) {
    for (; v > 1 && v % p == 0; v /= p) count += by;
    return v;
  };
  return divide(divide(r.num(), 2, two, 1), 3, three, 1) == 1 && divide(divide(r.den(), 2, two, -1), 3, three, -1) == 1;
}

}  // namespace

std::string ratioText(const tu::Rational& r) { return std::to_string(r.num()) + "/" + std::to_string(r.den()); }

std::string shortRatio(const tu::Rational& r) {
  std::string full = ratioText(r);
  int two = 0, three = 0;
  if (full.size() <= kLongestRatio || !fifthsOnly(r, two, three) || two == 0 || three == 0 || (two > 0) == (three > 0)) return full;
  const std::string t = "2^" + std::to_string(std::abs(two)), h = "3^" + std::to_string(std::abs(three));
  return three > 0 ? h + "/" + t : t + "/" + h;
}

std::string justIntervalName(const tu::Rational& r) {
  const tu::JiIntervalInfo* info = tu::findJiInterval(r);
  if (info == nullptr) return tu::trainerIntervalName(r.num(), r.den());
  const std::string_view first = info->commonNames.substr(0, info->commonNames.find(','));
  return std::string(first.empty() ? info->colourName : first);
}

std::string centsText(double cents) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.1f \xC2\xA2", std::fabs(cents) < 0.05 ? 0.0 : cents);
  return buf;
}

TuningRing::TuningRing(std::string name) : Widget(std::move(name)) {
  setLayout(LayoutKind::Custom);
  setClipChildren(true);
  hint_ = &add<Label>("hint", "Click a note to hear it", FontRoleId::Small, TextTone::Secondary, TextAlign::Center);
  hint_->setHittable(false);
  play_ = &add<Button>("play", "Play scale");
  play_->setFocusable(false);
  play_->setInfo("Play Scale", "Plays the notes upwards from 1/1 to the interval of repetition. The tuning can be changed meanwhile: the "
                               "next note is the new one. Click again to stop.");
  play_->onClick = [this] { playScale(); };
}

// --- the tuning ----------------------------------------------------------------------------------------------------

void TuningRing::setTuning(const tu::Tuning& t, std::string centre) {
  std::vector<Note> notes;
  double equave = 1200.0;
  const auto append = [&notes](double cents, std::optional<tu::Rational> ratio) {
    Note n;
    n.cents = cents;
    n.size = centsText(cents);
    if (ratio) n.label = shortRatio(*ratio);
    n.inCents = n.label.empty() || n.label.size() > kLongestRatio;  // (too long for its place: in cents)
    if (n.inCents) n.label = n.size;
    n.ratio = std::move(ratio);
    notes.push_back(std::move(n));
  };
  if (const tu::Scale* s = t.scale()) {
    equave = s->equaveCents();
    notes.reserve(static_cast<size_t>(s->size()));
    append(0.0, tu::Rational{1});
    for (int32_t d = 1; d < s->size(); ++d) {
      const tu::ScalaPitch& p = s->source().pitches[static_cast<size_t>(d - 1)];
      append(s->cents()[static_cast<size_t>(d)], p.kind == tu::ScalaPitch::Kind::Ratio ? std::optional<tu::Rational>(p.ratio) : std::nullopt);
    }
  } else if (const tu::Edo* e = t.edo()) {
    equave = e->equaveCents();
    append(0.0, tu::Rational{1});
    for (int64_t d = 1; d < static_cast<int64_t>(e->n()); ++d) append(e->centsOfStep(d), std::nullopt);
  } else if (const tu::Mos* m = t.mos()) {
    equave = m->centsOfDegree(m->size());
    append(0.0, tu::Rational{1});
    for (int32_t d = 1; d < m->size(); ++d) append(m->centsOfDegree(d), std::nullopt);
  }
  referenceHz_ = t.referenceHz();
  if (notes == notes_ && equave == equave_ && centre == centre_) return;
  notes_ = std::move(notes);
  equave_ = equave;
  centre_ = std::move(centre);
  // (Files of the Scala archive have equaves of 1/1 and below: their notes stand on an octave.)
  span_ = equave_ > 1.0 ? equave_ : 1200.0;

  // The steps between neighbours, in the order of their places (a file's notes need not ascend).
  std::vector<double> turns;
  turns.reserve(notes_.size() + 1);
  for (const Note& n : notes_) {
    const double turn = n.cents / span_;
    turns.push_back(turn - std::floor(turn));
  }
  std::sort(turns.begin(), turns.end());
  turns.push_back(turns.empty() ? 1.0 : turns.front() + 1.0);
  constexpr double kSame = 1e-6;  // of a turn: two notes of one pitch
  double smallest = 1.0, largest = 0.0;
  for (size_t i = 0; i + 1 < turns.size(); ++i) {
    const double step = turns[i + 1] - turns[i];
    if (step < kSame) continue;
    smallest = std::min(smallest, step);
    largest = std::max(largest, step);
  }
  const auto [big, little] = circle_paint::stepColours(mos_palette::region(0), mos_palette::region(6), largest > 0.0 ? largest / smallest : 1.0);
  slices_.clear();
  for (size_t i = 0; i + 1 < turns.size(); ++i) {
    const double step = turns[i + 1] - turns[i];
    if (step < kSame) continue;
    const double share = largest - smallest > kSame ? (step - smallest) / (largest - smallest) : 1.0;
    slices_.push_back({turns[i], turns[i + 1], circle_paint::lerpHex(little, big, share)});
  }

  const bool told = hover_ >= 0;
  hover_ = highlight_ = -1;  // (another note stands there now: the next move of the pointer finds it)
  labels_.clear();
  labelsDirty_ = true;
  if (!glows_.empty()) kick();
  infoChanged();
  markDirty();
  if (told && onHover) onHover(-1);
}

double TuningRing::centsOf(int32_t degree) const noexcept {
  return degree >= 0 && degree < degreeCount() ? notes_[static_cast<size_t>(degree)].cents : equave_;
}

const std::string& TuningRing::labelOf(int32_t degree) const {
  static const std::string kNone;
  return degree >= 0 && degree < degreeCount() ? notes_[static_cast<size_t>(degree)].label : kNone;
}

// --- geometry ------------------------------------------------------------------------------------------------------

TuningRing::Geometry TuningRing::geometry() const {
  const UiScale s(tree() ? tree()->scale() : 1.0f);
  const IRect r = rect();
  const float w = s.toLogical(static_cast<float>(r.w)), h = s.toLogical(static_cast<float>(r.h)) - kFoot;
  const float rad = std::max(kMinRadius, std::min(0.5f * w - kSide, 0.5f * (h - kTop - kUnder)));
  Geometry g;
  g.centre = {static_cast<float>(r.x) + s.exact(0.5f * w), static_cast<float>(r.y) + s.exact(kTop + 0.5f * (h - kTop - kUnder))};
  g.radius = s.exact(rad);
  g.hub = s.exact(std::min(kHubRadius, 0.45f * rad));
  return g;
}

double TuningRing::angleOf(int32_t degree) const noexcept {
  const double turn = centsOf(degree) / span_;
  return (turn - std::floor(turn)) * 2.0 * kPi - 0.5 * kPi;
}

Vec2 TuningRing::dotPos(int32_t degree) const {
  const Geometry g = geometry();
  const double a = angleOf(degree);
  return {g.centre.x + static_cast<float>(std::cos(a)) * g.radius, g.centre.y + static_cast<float>(std::sin(a)) * g.radius};
}

int32_t TuningRing::noteAt(Vec2 p) const {
  if (notes_.empty() || rect().empty()) return -1;
  const Geometry g = geometry();
  const float reach = UiScale(tree() ? tree()->scale() : 1.0f).exact(kDotHitR);
  float best = reach * reach;
  int32_t found = -1;
  for (int32_t i = 0; i < degreeCount(); ++i) {
    const double a = angleOf(i);
    const float dx = p.x - g.centre.x - static_cast<float>(std::cos(a)) * g.radius, dy = p.y - g.centre.y - static_cast<float>(std::sin(a)) * g.radius;
    if (const float d = dx * dx + dy * dy; d < best) {
      best = d;
      found = i;
    }
  }
  if (found >= 0) return found;
  for (size_t i = 0; i < labels_.size() && i < notes_.size(); ++i)
    if (const Rect& r = labels_[i]; r.x1 > r.x0 && p.x >= r.x0 && p.x < r.x1 && p.y >= r.y0 && p.y < r.y1) return static_cast<int32_t>(i);
  return -1;
}

// Where the label of a note goes that touches none of taken_ and is inside the widget: next to its dot, else a line or two out.
bool TuningRing::place(const PaintContext& ctx, const Geometry& g, int32_t degree, Rect& out) const {
  const UiScale s = ctx.scale;
  const std::string& text = notes_[static_cast<size_t>(degree)].label;
  const float w = static_cast<float>(ctx.res.text->measure(ctx.res.uiFonts->small, text)) + s.exact(4.0f), h = s.exact(kLabelH);
  const double a = angleOf(degree);
  const auto dx = static_cast<float>(std::cos(a)), dy = static_cast<float>(std::sin(a));
  const IRect r = rect();
  for (int line = 0; line < 3; ++line) {
    const float d = g.radius + s.exact(kLabelGap + kLabelLine * static_cast<float>(line));
    const float x = g.centre.x + dx * (d + 0.5f * w * std::fabs(dx)), y = g.centre.y + dy * (d + 0.5f * h * std::fabs(dy));
    const Rect box{x - 0.5f * w, y - 0.5f * h, x + 0.5f * w, y + 0.5f * h};
    if (box.x0 < static_cast<float>(r.x) || box.x1 > static_cast<float>(r.right()) || box.y0 < static_cast<float>(r.y) ||
        box.y1 > static_cast<float>(r.bottom()) - s.exact(kFoot))
      continue;
    if (std::any_of(taken_.begin(), taken_.end(), [&box](const Rect& t) { return overlaps(box, t); })) continue;
    out = box;
    return true;
  }
  return false;
}

void TuningRing::placeLabels(const PaintContext& ctx, const Geometry& g) {
  if (!labelsDirty_ && labelsFor_ == rect() && labelFont_ == ctx.res.uiFonts->small) return;
  labelsDirty_ = false;
  labelsFor_ = rect();
  labelFont_ = ctx.res.uiFonts->small;
  labels_.assign(notes_.size(), Rect{});
  if (degreeCount() > kMaxLabels) return;
  taken_.clear();
  for (int32_t i = 0; i < degreeCount(); ++i)
    if (Rect box{}; place(ctx, g, i, box)) {
      labels_[static_cast<size_t>(i)] = box;
      taken_.push_back(box);
    }
}

void TuningRing::arrange(LayoutPass& pass) {
  const IRect r = rect();
  const int32_t bw = std::min(r.w, pass.px(84.0f)), bh = pass.px(20.0f), hh = pass.px(16.0f), gap = pass.px(4.0f);
  pass.place(*play_, {r.x + (r.w - bw) / 2, r.bottom() - bh - gap, bw, bh});
  pass.place(*hint_, {r.x, r.bottom() - bh - 2 * gap - hh, r.w, hh});
}

// --- painting ------------------------------------------------------------------------------------------------------

void TuningRing::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (th == nullptr) return;
  const IRect clip = intersect(rect(), ctx.clip);
  if (clip.empty()) return;
  ++paints_;
  const Theme::MosCircle& T = th->mosCircle;
  DrawList& dl = ctx.dl;
  const UiScale s = ctx.scale;
  const Geometry g = geometry();
  const bool text = ctx.res.text != nullptr && ctx.res.uiFonts != nullptr;
  const circle_paint::Text tx{dl, text ? ctx.res.text : nullptr};
  const FontId fSmall = text ? ctx.res.uiFonts->small : kNoFont, fStrong = text ? ctx.res.uiFonts->bodyStrong : kNoFont;
  const auto at = [&g](double a, float r) {
    return Vec2{g.centre.x + static_cast<float>(std::cos(a)) * r, g.centre.y + static_cast<float>(std::sin(a)) * r};
  };

  dl.pushClip(clip.toRect());
  dl.addRectFilled(clip.toRect(), T.background);
  dl.addCircleStroke(g.centre, g.radius, T.ring, s.exact(2.5f));
  for (const Slice& c : slices_)
    circle_paint::stepSlice(dl, g.centre, g.radius, c.from * 2.0 * kPi - 0.5 * kPi, c.to * 2.0 * kPi - 0.5 * kPi, c.colour, s, points_);

  if (text) {
    placeLabels(ctx, g);
    taken_.clear();
    for (const Rect& r : labels_)
      if (r.x1 > r.x0) taken_.push_back(r);
  }
  const auto label = [&](int32_t i, Rgba col) {
    if (!text) return;
    Rect box = labels_[static_cast<size_t>(i)];
    if (box.x1 <= box.x0) {
      if (!place(ctx, g, i, box)) return;
      taken_.push_back(box);
    }
    (void)tx.centred(fSmall, notes_[static_cast<size_t>(i)].label, 0.5f * (box.x0 + box.x1), 0.5f * (box.y0 + box.y1), col);
  };
  const auto pointed = [this](int32_t i) { return i == hover_ || i == highlight_; };
  for (int32_t i = 0; i < degreeCount(); ++i) {
    const double a = angleOf(i);
    const Vec2 p = at(a, g.radius);
    const float glow = glows_.level(i);
    const bool lit = glow > 0.003f, over = pointed(i);
    Rgba line = i == 0 ? T.tonic : T.spoke, dot = i == 0 ? T.tonic : T.dot, ink = i == 0 ? T.tonic : over ? T.dot : T.degreeText;
    if (lit) {
      const Rgba gc = glows_.colour(i);
      circle_paint::glowSpoke(dl, g.centre, p, gc, glow, s);
      line = circle_paint::lerpHex(line, gc, glow);
      dot = circle_paint::lerpHex(dot, gc, glow);
      ink = circle_paint::lerpHex(ink, gc, glow);
    }
    circle_paint::spoke(dl, g.centre, p, setAlpha(line, lit ? 0.5f + 0.5f * glow : 0.53f), s);
    circle_paint::dot(dl, p, s.exact((over ? kDotLitR : kDotR) + 4.0f * glow), dot, T, s);
    if (lit || (!over && !labels_.empty() && labels_[static_cast<size_t>(i)].x1 > labels_[static_cast<size_t>(i)].x0)) label(i, ink);
  }
  // Last, so that pointing somewhere moves no other label.
  for (const int32_t i : {highlight_ != hover_ ? highlight_ : -1, hover_})
    if (i >= 0 && i < degreeCount() && glows_.level(i) <= 0.003f) label(i, i == 0 ? T.tonic : T.dot);

  // The middle: what the tuning is, or the note that is pointed at.
  dl.addCircleFilled(g.centre, g.hub, T.background);
  dl.addCircleStroke(g.centre, g.hub, T.ring, s.exact(1.0f));
  const auto fit = static_cast<int32_t>(2.0f * g.hub - s.exact(6.0f));
  if (const int32_t i = hover_ >= 0 ? hover_ : highlight_; i >= 0 && i < degreeCount()) {
    const Note& n = notes_[static_cast<size_t>(i)];
    if (!n.inCents) tx.centredFit(fStrong, n.label, g.centre.x, g.centre.y - s.exact(8.0f), fit, i == 0 ? T.tonic : T.dot);
    tx.centredFit(fSmall, n.size, g.centre.x, n.inCents ? g.centre.y : g.centre.y + s.exact(9.0f), fit, T.degreeText);
  } else {
    tx.centredFit(fStrong, centre_, g.centre.x, g.centre.y, fit, T.degreeText);
  }
  dl.popClip();
}

// --- pointer -------------------------------------------------------------------------------------------------------

void TuningRing::damageNote(int32_t degree) {
  if (degree < 0 || degree >= degreeCount() || tree() == nullptr) return;
  const UiScale s(tree()->scale());
  tree()->damagePart(*this, intersect(around(dotPos(degree), s.exact(kReachX), s.exact(kReachY)), rect()));
}

void TuningRing::setHover(int32_t degree) {
  if (degree == hover_) return;
  damageNote(hover_);
  damageNote(degree);
  hover_ = degree;
  if (tree() != nullptr) {
    const Geometry g = geometry();
    tree()->damagePart(*this, intersect(around(g.centre, g.hub + 2.0f, g.hub + 2.0f), rect()));
  }
  infoChanged();
  if (onHover) onHover(hover_);
}

void TuningRing::setHighlight(int32_t degree) {
  if (degree >= degreeCount()) degree = -1;
  if (degree == highlight_) return;
  damageNote(highlight_);
  damageNote(degree);
  highlight_ = degree;
  if (tree() == nullptr) return;
  const Geometry g = geometry();
  tree()->damagePart(*this, intersect(around(g.centre, g.hub + 2.0f, g.hub + 2.0f), rect()));
}

bool TuningRing::onPointer(const PointerEvent& e) {
  switch (e.type) {
    case PointerType::Move: setHover(noteAt(e.pos)); return hover_ >= 0;
    case PointerType::Down: {
      if (e.button != PointerButton::Left) return false;
      const int32_t i = noteAt(e.pos);
      if (i < 0) return false;
      setHover(i);
      sound(i);
      return true;
    }
    case PointerType::Up: return e.button == PointerButton::Left && captured();
    default: return false;
  }
}

void TuningRing::onHoverChanged(bool hovered) {
  if (!hovered) setHover(-1);
}

Cursor TuningRing::cursorAt(Vec2 pos) const { return noteAt(pos) >= 0 ? Cursor::Pointer : Cursor::Inherit; }

InfoText TuningRing::info() const {
  if (hover_ >= 0 && hover_ < degreeCount()) {
    const Note& n = notes_[static_cast<size_t>(hover_)];
    std::string body = n.size;
    if (n.ratio)
      if (const std::string name = justIntervalName(*n.ratio); !name.empty()) body += ", " + name;
    return {n.ratio ? ratioText(*n.ratio) : "Note " + std::to_string(hover_), body + ". Click to hear it."};
  }
  return {"Tuning Ring", "The notes of the tuning, clockwise from 1/1 at the top to the interval it repeats at. Each slice is a step, coloured "
                         "by its size. Notes light up as they sound; click one to hear it."};
}

// --- sound ---------------------------------------------------------------------------------------------------------

void TuningRing::sound(int32_t degree, float ms) {
  if (degree < 0 || degree > degreeCount() || notes_.empty()) return;
  const double hz = referenceHz_ * std::exp2(centsOf(degree) / 1200.0);
  noteOn(kOwnTag | static_cast<uint64_t>(degree), degree, hz, static_cast<double>(ms) / 1000.0);
  if (onAudition) onAudition(hz, ms);
}

void TuningRing::playScale() {
  if (scalePlaying()) {
    stopScale();
    return;
  }
  if (notes_.empty() || tree() == nullptr) return;
  playStep_ = 0;
  play_->setText("Stop");
  stepScale();
}

void TuningRing::stopScale() {
  if (!scalePlaying()) return;
  playStep_ = -1;
  if (playTimer_ != 0) cancelTimer(playTimer_);
  playTimer_ = 0;
  play_->setText("Play scale");
}

void TuningRing::stepScale() {
  if (playStep_ > degreeCount() || !visible()) {  // (the tuning may have fewer notes by now)
    stopScale();
    return;
  }
  sound(playStep_, static_cast<float>(kStepSeconds * 1000.0));
  ++playStep_;
  playTimer_ = requestTimer(kStepSeconds);
}

void TuningRing::noteOn(uint64_t id, int64_t degree, double hz, double holdSeconds) {
  glows_.on(id, degree, voiceColour(hz), holdSeconds);
  kick();
}

void TuningRing::noteOff(uint64_t id) {
  if (glows_.off(id)) kick();
}

void TuningRing::kick() {
  animating_ = true;
  requestFrame();
}

void TuningRing::onFrame(double now) {
  if (!animating_) return;
  const bool was = glows_.lit();
  const bool moving = glows_.step(now, degreeCount());
  if (was || moving || glows_.lit()) markDirty();
  if (moving) {
    requestFrame();
    return;
  }
  animating_ = false;
  if (glows_.wake() >= 0.0) (void)requestTimer(glows_.wake());  // a timed hold releases then
}

void TuningRing::onTimer(uint32_t id) {
  if (id == playTimer_) {
    playTimer_ = 0;
    stepScale();
    return;
  }
  if (!glows_.empty()) kick();
}

}  // namespace pq::views
