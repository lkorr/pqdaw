#include "turn_view.h"

#include <immintrin.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdio>
#include <functional>
#include <iterator>
#include <utility>

#include "../meta/stereo_ribbon.h"
#include "../panel/eq_plot.h"
#include "eq_shape.h"
#include "freq_axis.h"
#include "on_screen.h"
#include "pq/core/grid.h"
#include "pq/ui/lines.h"
#include "pq/dsp/band_dynamics.h"
#include "print_pane.h"
#include "source_colours.h"

namespace pq::views::visualizer {

using namespace pq::ui;
using dsp::PrintStore;

namespace {

constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks);
constexpr uint32_t kNowColumns = 12;       // stopped, now is the peak of a sixteenth note: what is hit at the marker is loud a little later
constexpr double kHold = 0.5;              // seconds the front edge keeps what was printed last while the analysis catches up
constexpr double kStraggle = 0.15;        // seconds the print of a source may be behind the others' and is still waited for (else it is not printed: soloed away)
constexpr double kReach = 2.0;             // seconds behind the playhead in which it may still be printing (PrintPane's)
constexpr double kJump = 0.25;             // seconds the playhead moves between two frames at most, unless it jumped
constexpr float kAfterSeconds = 0.3f;
constexpr float kAfterRise = 0.4f, kAfterLight = 0.5f;  // what lies after now: this high, this bright
constexpr float kAheadRise = 0.6f, kAheadLight = 0.9f;  // … with a highlight in it
constexpr double kComing = 1.0 / 3.0;      // of the box lies before now when what comes next is there
constexpr float kComingSeconds = 0.4f, kComingRise = 0.6f, kComingLight = 0.2f, kComingIn = 0.18f;  // … ; that high; that bright; it comes in over so much of T
constexpr float kComingLit = 0.5f;         // … with a highlight in it
constexpr float kComingNear = 0.5f;        // … and where it reaches now it is thinner by that much
constexpr double kLeastLoop = 1.0 / 64.0;  // of what the box shows: a shorter one is not laid out
constexpr size_t kMostPieces = (kTerrainMoreRows - 4) / 3;
constexpr size_t kMostLaid = 8;            // pieces a tool draws in: those nearest to now
constexpr float kBeyond = 120.0f;          // logical px of an outline that are laid out beyond its piece: what a song that plays brings into the box next
constexpr size_t kLooks = 24, kLeastLooks = 6;  // strips of a highlight that are looked at for where it is on the screen, of all pieces, of one
constexpr int kLooksUp = 8;                // … and as many places up each
constexpr float kEqReach = 0.92f;          // ± kEqDb, of the box' half height
constexpr float kFlatPerDb = kEqReach * turn::kHeight / static_cast<float>(TurnView::kEqDb);
constexpr float kMaskDark = 0.72f;
constexpr float kEach = 6.0f;             // so many bands at once have curves of their own in the front edge as strong as ever
constexpr float kBack = 0.25f;            // from the front what was steps back behind what is (TerrainPicture::back)
constexpr float kPlumb = 10.0f;            // logical px between a pointer and its place that need no line
constexpr float kEndReach = 14.0f;         // logical px around an end of the front edge's curve that a filter is pulled in from …
constexpr float kEndBelow = 4.0f;          // … and so far under it: what is seen there is the land
constexpr float kEndBack = 4.0f;           // … and as near to it that it is back there, and gone
constexpr float kNearEdge = 22.0f;         // … between a pointer and the raised EQ's curve that still point at it, where the land is seen behind
constexpr float kLaidOver = 0.012f;        // a line that lies on the land: over it by this much of the height,
constexpr float kRopeReach = 25.0f;        // … as high as the highest within this many logical px of it, evened out over as many
constexpr float kRopeGap = 15.0f;          // … not told apart by less of it that is hidden,
constexpr float kBehind = 0.4f;            // … and this strong where it is;
constexpr float kEdgeStep = 12.0f;         // a highlight's edge has long and many-cornered lines: it is laid in longer steps,
constexpr float kThin = 0.75f;             // … by those of its points that are this much of one apart (its corners stay),
constexpr size_t kEdgeParts = 6;           // … and while the song plays its height and what hides it are looked up in as many frames
constexpr float kNearNow = 60.0f;          // … but in every one of them so many logical px round now and round where the land ends: there it changes
constexpr float kStraight = 0.3f, kStraightUnder = 1.0f;  // px of the screen it, and the dark under it, may be off by the points that are left out there
constexpr float kRopeDash = 2.0f;          // longer dashes than flat: most of them are seen at a slant
constexpr float kMarkCoat = 0.16f;         // of a mark's colour on the land, at most: the picture it wears has its tint, and the track's own colour stays
constexpr uint32_t kCutTint = kTerrainTints - 2, kBoostTint = kTerrainTints - 1;
constexpr float kCoatDb = 4.5f;            // a band that makes this much has 63 % of its colour in the front wall,
constexpr float kBandCoat = 0.25f;         // … and of that much on the land: darker or brighter, with a hint of it, as marks are (veil())
constexpr float kUnder = 0.16f, kUnderBy = 0.2f;  // a line under another one by that much of the height (16 dB at 1 kHz) has this much of its strength
constexpr Rgba kGround = signal_theme::kBackground;

float mix(float a, float b, float s) noexcept { return a + (b - a) * s; }
double hzOfRow(double row) noexcept { return static_cast<double>(dsp::sourceRowHz(static_cast<float>(row))); }
double rowOfHz(double hz) noexcept { return static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz))); }
float dbOf(std::complex<double> h) noexcept { return static_cast<float>(10.0 * std::log10(std::max(std::norm(h), 1e-12))); }

// The strip between two lines of as many points (painter's units): `top` at the first, `bottom` at the second.
void fillBetween(FacePainter& p, std::span<const Vec2> a, std::span<const Vec2> b, Rgba top, Rgba bottom, std::vector<Vec2>& pts, std::vector<Rgba>& cols,
                 std::vector<uint32_t>& idx) {
  const auto n = static_cast<uint32_t>(std::min(a.size(), b.size()));
  if (n < 2) return;
  pts.resize(2 * size_t{n}), cols.resize(2 * size_t{n}), idx.resize(6 * size_t{n - 1});
  for (uint32_t i = 0; i < n; ++i) pts[2 * i] = a[i], pts[2 * i + 1] = b[i], cols[2 * i] = top, cols[2 * i + 1] = bottom;
  for (uint32_t i = 0; i + 1 < n; ++i) {
    const uint32_t v = 2 * i, t[6] = {v, v + 1, v + 2, v + 1, v + 3, v + 2};
    std::copy(std::begin(t), std::end(t), idx.begin() + 6 * static_cast<std::ptrdiff_t>(i));
  }
  p.mesh(pts, cols, idx);
}

// How high the EQ's curve is at `row`: `db` at `rows`; no EQ yet: 0 dB.
float curveAt(const plane::Stand& stand, std::span<const double> rows, std::span<const float> db, double row) noexcept {
  if (rows.size() < 2 || db.size() != rows.size()) return stand.at;
  const auto k = static_cast<size_t>(std::clamp<std::ptrdiff_t>(std::upper_bound(rows.begin(), rows.end(), row) - rows.begin(), 1, static_cast<std::ptrdiff_t>(rows.size()) - 1));
  return stand.heightOf(mix(db[k - 1], db[k], static_cast<float>(std::clamp((row - rows[k - 1]) / std::max(rows[k] - rows[k - 1], 1e-9), 0.0, 1.0))));
}
// Whether (F, H) in the plane T = t is on it: between the curve and 0 dB, or no more than `reach` px beside them.
bool onCurve(const turn::Lens& view, const plane::Stand& stand, std::span<const double> rows, std::span<const float> db, double row, float F, float H, float t, float reach) noexcept {
  const float line = curveAt(stand, rows, db, row), nearest = std::clamp(H, std::min(line, stand.at), std::max(line, stand.at));
  const Vec2 a = view(F, H, t), b = view(F, nearest, t);
  return std::hypot(a.x - b.x, a.y - b.y) <= reach;
}

// The same bands under the same ids (PaintEq's == is about the sound alone).
bool sameBands(const doc::PaintEq& a, const doc::PaintEq& b) noexcept {
  return a.id == b.id && a == b && std::equal(a.bands.begin(), a.bands.end(), b.bands.begin(), b.bands.end(), [](const doc::PaintBand& x, const doc::PaintBand& y) { return x.id == y.id; });
}

// Fewer points of a line that has one every few px, `least` apart; its corners and its ends stay.
void thinned(std::span<const Vec2> line, float least, std::vector<Vec2>& out) {
  out.clear();
  for (size_t i = 0; i < line.size(); ++i) {
    const Vec2 p = line[i];
    if (i > 0 && i + 1 < line.size()) {
      const Vec2 from = out.back(), to = line[i + 1], a{p.x - from.x, p.y - from.y}, b{to.x - p.x, to.y - p.y};
      const float come = std::hypot(a.x, a.y);
      if (come < least && a.x * b.x + a.y * b.y >= 0.8f * come * std::hypot(b.x, b.y)) continue;
    }
    out.push_back(p);
  }
}

// Fewer points of a line on the screen: no more than `off` px away from it. (A point stays when the next one is out of the sleeve: of all that
// is seen from the last one that stayed through the gaps of ± off round those between.)
void straightened(std::vector<Vec2>& line, float off) {
  if (line.size() < 3) return;
  const auto cross = [](Vec2 u, Vec2 v) { return u.x * v.y - u.y * v.x; };
  size_t kept = 1;
  Vec2 a = line[0], lo{}, hi{};
  float reached = -1.0f;  // by what is in the sleeve (none: < 0)
  for (size_t i = 1; i < line.size(); ++i) {
    Vec2 d{line[i].x - a.x, line[i].y - a.y};
    float length = std::hypot(d.x, d.y);
    if (reached >= 0.0f && (cross(lo, d) < 0.0f || cross(hi, d) > 0.0f || length < reached - off)) {
      a = line[kept++] = line[i - 1];
      reached = -1.0f;
      d = {line[i].x - a.x, line[i].y - a.y}, length = std::hypot(d.x, d.y);
    }
    if (length <= off) continue;
    const Vec2 side{-d.y * off / length, d.x * off / length}, l{d.x - side.x, d.y - side.y}, h{d.x + side.x, d.y + side.y};
    if (reached < 0.0f || cross(lo, l) > 0.0f) lo = l;
    if (reached < 0.0f || cross(hi, h) < 0.0f) hi = h;
    reached = std::max(reached, length);
  }
  line[kept++] = line.back();
  line.resize(kept);
}

// What of a line lies between x0 and x1, cut off there: f(points), for each part. A closed one that is cut begins where it comes in.
template <class F>
void partsWithin(std::span<const Vec2> line, float x0, float x1, std::vector<Vec2>& part, F&& f) {
  const size_t n = line.size();
  const auto side = [&](Vec2 p) { return p.x < x0 ? -1 : p.x > x1 ? 1 : 0; };
  size_t out = 0;
  while (out < n && side(line[out]) == 0) ++out;
  if (out == n) return f(line);
  const bool closed = n > 2 && line.front().x == line.back().x && line.front().y == line.back().y;
  const auto cut = [&](Vec2 p, Vec2 q) {  // p lies outside
    const float x = p.x < x0 ? x0 : x1;
    return Vec2{x, p.y + (q.y - p.y) * (x - p.x) / (q.x - p.x)};
  };
  part.clear();
  for (size_t k = 0; k + 1 < n; ++k) {
    const size_t i = closed ? (out + k) % (n - 1) : k;
    const Vec2 a = line[i], b = line[i + 1];
    if (side(a) != 0 && side(a) == side(b)) continue;
    if (part.empty()) part.push_back(side(a) == 0 ? a : cut(a, b));
    part.push_back(side(b) == 0 ? b : cut(b, a));
    if (side(b) != 0) f(std::span<const Vec2>(part)), part.clear();
  }
  if (part.size() > 1) f(std::span<const Vec2>(part));
}

}  // namespace

TurnView::TurnView(ViewContext& ctx, VisualizerPort& port, PrintPane& pane, PrintPicture& picture)
    : Control("turned"), ctx_(ctx), port_(port), pane_(pane), picture_(picture) {
  setInfo("Spectrogram",
          "The spectrogram, turned: its front edge is what sounds now, what came before runs away from it. Drag with the right button to turn it, with the "
          "middle one to move it, wheel to zoom; a double-click of the middle button goes back to how it was. The left button paints over a sound to read "
          "whose it is, or draws with the EQ Line or EQ Brush in hand. Ctrl+wheel shows more or less time, Ctrl+Alt+wheel and Alt+wheel zoom and scroll in "
          "frequency, Shift+wheel goes through the song. The EQ that is painted on stands in the front edge: drag its bands, wheel over the "
          "selected one for Q, double-click for a new one, right-click for more. Pull a high-pass or a low-pass in from an end of the front edge; back "
          "there it is gone.");
  orbit_.pose = turn::kFlat;
  orbit_.limits = turn::kLimits;
  setLayout(LayoutKind::Custom);  // (arrange())
  coming_ = &add<Toggle>("ahead", "Ahead", ToggleStyle::Accent, ctx.viewPrefs().visualizerAhead);
  coming_->setInfo("Ahead",
                   "While the song plays, what comes next lies before now and comes towards it, see-through: as it was printed last, with the EQ as it is now. In a "
                   "loop its beginning follows its end. Paint on it, and hear it when the song gets there. Empty where nothing was played yet.");
  coming_->setFocusable(false);
  coming_->onToggle = [this](bool on) {
    ViewPrefs p = ctx_.viewPrefs();
    p.visualizerAhead = on;
    ctx_.setViewPrefs(p);
    wake(), changed();
  };
  coming_->setVisible(false);
  ValueSpec tilt;
  tilt.min = kLeastSlope, tilt.max = kMostSlope, tilt.def = kSlope, tilt.step = 0.5, tilt.dragPixels = 180.0, tilt.decimals = 1, tilt.unit = "dB/oct";
  tilt_ = &add<DragBox>("tilt", tilt);
  tilt_->setInfo("Tilt", "3 shows pink noise and equally loud tones level; lower numbers let the highs stand lower.");
  tilt_->formatter = [](double v) {
    char text[24];
    return std::string(text, static_cast<size_t>(std::max(0, std::snprintf(text, sizeof text, "Tilt %.1f", v == 0.0 ? 0.0 : v))));
  };
  tilt_->setSpec(tilt);  // (its text, by the formatter)
  tilt_->onChange = [this](double v) { setSlope(static_cast<float>(v)); };
  tilt_->setVisible(false);
  setVisible(false);
}

TurnView::~TurnView() = default;

// ---- which view ------------------------------------------------------------------------------------------------------------

void TurnView::setModeNow(TurnMode m) {
  coming_->setVisible(m == TurnMode::Turned);  // (from the front there is no time to be seen)
  tilt_->setVisible(m != TurnMode::Flat);
  if (m == TurnMode::Front && pane_.highlight_ != nullptr) pane_.highlight_->leave();  // (it has no hand there)
  if (std::exchange(mode_, m) != m && onMode) onMode();
}

void TurnView::arrange(LayoutPass& pass) {
  const int32_t gap = pass.px(8.0f), w = pass.px(44.0f);
  pass.place(*coming_, {rect().right() - gap - w, rect().y + gap, w, pass.px(18.0f)});
  const int32_t wide = pass.px(56.0f);
  pass.place(*tilt_, {rect().right() - gap - w - pass.px(3.0f) - wide, rect().y + gap, wide, pass.px(18.0f)});  // (the same place in Front)
}

void TurnView::setMode(TurnMode m, bool turning) {
  pane_.wheeledAt_.reset();  // (a run of the wheel in one view says nothing about the next)
  if (m == TurnMode::Turned) home_ = home();
  const cam3d::Pose to = m == TurnMode::Flat ? turn::kFlat : m == TurnMode::Front ? turn::kFront : home_;
  if (m == TurnMode::Flat && !on_) return;
  (void)cancel();
  if (m != TurnMode::Flat) leave();
  setModeNow(m);
  about_.reset(), moved_ = false;
  if (turning) {
    ends_ = turn::endsOf(orbit_.pose, to, ends_);
    orbit_.turnTo(to, kTurnSeconds, turn::leadOf(orbit_.pose, to));
  } else {
    orbit_.stopSnap();
    orbit_.pose = to, ends_ = {};
    if (m == TurnMode::Flat) {
      land();
      return;
    }
  }
  wake();
  changed();
}

void TurnView::leave() {
  if (std::exchange(on_, true)) return;
  picture_.keepHeights(true);
  timed_ = false;
  nowStale_ = true;
  last_ = 0.0;
  rows_.clear(), toldFrom_.reset();
  setVisible(true);
  pane_.turned(true);
}

void TurnView::land() {
  if (!std::exchange(on_, false)) return;
  picture_.keepHeights(false);
  hover_ = {}, pullsAt_.reset(), pointer_.reset(), pointed_.clear();
  hand_.reset(), land_.clear(), plane_.forget();
  away_ = 0.0f, front_ = 0.0f, ends_ = {};
  edited_ = {};
  eq_.reset(), nodes_.clear(), stands_ = false;
  beside_.reset(), apart_.reset(), flat_ = false, over_ = 1.0f, under_ = 0.0f, rest_ = 0.0f;
  terrain_->release();  // (its textures: 15 MB in a large window; attach() makes them again)
  setVisible(false);
  setModeNow(TurnMode::Flat);
  pane_.turned(false);
}

void TurnView::setEdited(const Edited& e) {
  if (e == edited_) {
    // (the EQ itself may be another one: every edit comes by here)
    if (dragged_.valid() && e.lines != nullptr && e.lines->band(dragged_) == nullptr) letGo();  // (undone, or taken away elsewhere)
    if (on_ && e.lines != nullptr && (e.lines->eq().has_value() != eq_.has_value() || (eq_ && !sameBands(*eq_, *e.lines->eq())))) wake(), changed();
    return;
  }
  letGo();  // (a drag of the picture goes on)
  if (pulls() && e.lines != edited_.lines) (void)edited_.lines->cancel();
  hover_ = {};
  if (!pulls()) pullsAt_.reset();  // (the first pull makes the EQ, and comes by here)
  if (on_ && mode_ == TurnMode::Flat && e.lines == nullptr) {  // on the way back: it stays, in nobody's hands, and fades with all the rest
    edited_.lines = nullptr;
    return;
  }
  if (!(e.time == edited_.time)) eq_.reset(), nodes_.clear();  // (read again)
  edited_ = e;
  nowStale_ = true;
  if (e.together && motion_ != nullptr)
    allStale();
  if (on_) wake(), changed();
}

void TurnView::setHighlight(const HighlightTool* t) {
  highlight_ = t;
  if (on_) changed();
}

void TurnView::setMotion(const BandMotion* m) {
  picture_.setMotion(m);
  motion_ = m;
  motionStamp_ = 0;
  nowStale_ = true;
  allStale();
  if (on_) wake(), changed();
}

void TurnView::wake() {
  if (!on_) return;
  if (onScreen(*this)) requestFrame();
  else missed_ = true;
}

void TurnView::sourcesChanged() {
  nowStale_ = true;
  // (Other EQs or colours of the same ones, every step of a drag: what falls goes on falling.)
  const std::span<const PrintPicture::Source> now = pane_.sources();
  if (!std::equal(now.begin(), now.end(), heldOf_.begin(), heldOf_.end(), [](const PrintPicture::Source& a, uint32_t b) { return a.number == b; })) {
    heldOf_.clear();
    for (const PrintPicture::Source& x : now) heldOf_.push_back(x.number);
    held_.fill(0.0f);
    heldEach_.assign(now.size() * kRows, 0.0f);
    other_.fill(0.0f);
  }
  if (on_) wake(), changed();
}

// ---- time ------------------------------------------------------------------------------------------------------------------

double TurnView::ticksPerSecond(double tick) const { return ctx_.doc()->timeline->tempoMap.bpmAt(static_cast<Ticks>(tick)) / 60.0 * static_cast<double>(kPpq); }

bool TurnView::readTime(float dt) {
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  const double shown = pane_.plotRect().w / pane_.devicePxPerTick();
  double now = static_cast<double>(ph.playing ? ph.tick : ctx_.startMarker());
  // VS.23: from the loop's end back to its beginning the song goes on without a jump: so does the box, and all that is in it.
  const doc::LoopRegion& loop = ctx_.doc()->loop;
  const double length = loop.enabled ? static_cast<double>(loop.end - loop.start) : 0.0, from = static_cast<double>(loop.start), to = length >= kLeastLoop * shown ? static_cast<double>(loop.end) : from;
  if (timed_ && (from != loopFrom_ || to != loopTo_)) ++run_;  // (another part of the song may lie under the hand from here on)
  loopFrom_ = from, loopTo_ = to;
  const bool inside = timed_ && playing_ && ph.playing && to > from && now_ < to;
  const double most = kJump * ticksPerSecond(now);
  if (inside && now >= to && now - to < most) now = to - 1.0;  // (a playhead that is told a little ahead of the engine)
  if (inside && now < now_ && now >= from && to - now_ + now - from <= most) {
    time_.play(now_, from, to);
    at_.slices += slicesFor(length), ++at_.turn;
    at_.columns += column_ > 0.0 ? PrintPicture::shiftFor(length / column_, flatTicks_ / column_) : 0;
    const double back = time_.cross();
    now_ += back, end_ += back, began_ += back;
    rim_.laid = false;
    if (pane_.holder_ != nullptr) heldBy_ -= back;
    nowStale_ = true;
  }
  const float comes = coming_->on() && ph.playing ? 1.0f : 0.0f;
  if (!timed_) ahead_ = comes;
  const bool unfolds = ahead_ != comes;
  if (unfolds) ahead_ = comes > ahead_ ? std::min(comes, ahead_ + dt / kComingSeconds) : std::max(comes, ahead_ - dt / kComingSeconds);
  if (unfolds && front_ < 1.0f) {  // (all of the box goes away under the hand, as when it glides)
    if (pane_.holder_ != nullptr) left_ = true;
    if (ahead_ == comes) ++run_;
  }
  unfolds_ = ahead_ != comes && front_ < 1.0f;
  double end = ph.playing ? now + kComing * shown * static_cast<double>(turn::smooth(ahead_) * (1.0f - front_)) : now >= shown ? now : shown;
  if (!ph.playing && highlight_ != nullptr && highlight_->has()) {
    const HighlightShape& lies = highlight_->shape();
    for (const HighlightShape::Time& h : lies.times())
      if (h.x1 > now && h.x0 < now + shown) end = std::max(end, std::min(h.x1 + 0.03 * shown, now + 0.9 * shown));
    // VS.39: under the hand that draws it the land lies still, and for the next stroke as well: where the highlight itself has put the start
    // marker, the box goes no further than it must to have both in it.
    const bool drawn = highlight_->drawing(), its = now == static_cast<double>(std::llround(lies.begins()));
    if (timed_ && !playing_ && shown == flatTicks_ && (drawn || its)) end = drawn && now == now_ ? end_ : std::max(end, std::min(end_, now + 0.9 * shown));
  }
  const double second = ticksPerSecond(now);
  const bool jumped = timed_ && (ph.playing != playing_ || (ph.playing ? now < now_ || now - now_ > kJump * second : now != now_ || (end != end_ && shown == flatTicks_)));
  bool moved = !timed_ || now != now_ || end != end_ || shown != flatTicks_;
  if (jumped) {
    // From where the box is to where it belongs, in one glide; not across half the song.
    const double way = end_ + slip_ * (1.0 - static_cast<double>(turn::smooth(slipWay_))) - end;
    slip_ = std::fabs(way) <= 2.0 * shown ? way : 0.0;
    slipWay_ = 0.0f;
    ++run_;
    left_ = jumped_ = pane_.holder_ != nullptr;
    time_.forget();
    heldBy_ = 0.0;
    began_ = now;
  }
  const bool gliding = slip_ != 0.0;
  if (gliding && !jumped) {
    slipWay_ = std::min(1.0f, slipWay_ + dt / kGlideSeconds);
    if (slipWay_ >= 1.0f) slip_ = 0.0, ++run_;  // (a brush put down on the way was put down there: nothing between is its)
  }
  const float after = ph.playing ? 0.0f : 1.0f;
  if (!timed_) after_ = after, slip_ = 0.0;
  const bool fades = after_ != after;
  if (fades) after_ = after > after_ ? std::min(after, after_ + dt / kAfterSeconds) : std::max(after, after_ - dt / kAfterSeconds);
  if (moved || ph.playing != playing_) nowStale_ = true;
  playing_ = ph.playing, now_ = now, end_ = end, flatTicks_ = shown, timed_ = true;
  if (ph.playing) time_.play(now, from, to);
  else time_.stop();
  return moved || gliding || fades || unfolds;
}

void TurnView::lay() {
  away_ = turn::awayOf(orbit_.pose, ends_), front_ = turn::frontOf(orbit_.pose, ends_);
  const double from = pane_.originTick();
  const double way = end_ + slip_ * (1.0 - static_cast<double>(turn::smooth(slipWay_))) - flatTicks_ - from;
  const double s = std::max(0.0, static_cast<double>(away_ - kOver) / (1.0 - static_cast<double>(kOver)));  // (what the flat pane draws over the picture does not slide)
  // What both show goes along from the one place to the other. Where they have nothing in common each stays in its own.
  const bool goes = s > 0.0 && s < 1.0;
  if (!goes || !apart_) apart_ = std::fabs(way) >= flatTicks_;  // (on the way it is as it was when that began)
  const double at = from + (*apart_ && goes ? way : way * s);
  if (std::exchange(flat_, false)) swapSides();
  folds_ = s > 0.0;  // the flat picture has the song as it is, one time after the other
  if (!folds_) at_.slices = at_.columns = 0;  // (… and every column at its own place)
  window_ = {at, at + flatTicks_, now_};
  if (s >= 1.0 && slip_ == 0.0) window_ = {end_ - flatTicks_, end_, now_};  // (to the last bit: now is in the box)
  layPieces();
  way_ = over_ = 1.0f, under_ = 0.0f, both_ = {};
  const bool near = s >= 0.5;
  if (!goes || (!*apart_ && pieces_.size() == 1 && pieces_.front().by == 0.0)) {  // the same, or only one of them
    if (beside_ != nullptr && !near) swapGround();
    beside_.reset();
    folds_ = near;
    return;
  }
  if (beside_ == nullptr) {
    beside_ = std::make_unique<Side>();
    if (!near) {  // (what is there is the flat picture's)
      (void)terrain_->attachSheet(0);
      swapGround();
    }
  }
  layFlat(*apart_ ? from : at);
  if (!*apart_)
    for (const Piece& p : pieces_)
      if (p.by == 0.0) both_ = {p.from, p.to};
  // The land comes over the flat picture, then that one goes from under it: it is still seen where the land has nothing. Never less light
  // than one of them has. Where it is left standing on the way it is the nearer one.
  const auto half = static_cast<float>(s);
  way_ = mix(half, std::clamp(20.0f * (half - 0.5f) + 0.5f, 0.0f, 1.0f), turn::smooth(rest_));
  over_ = turn::smooth(2.0f * way_), under_ = 1.0f - turn::smooth(2.0f * way_ - 1.0f);
  folds_ = near;
  if (!near) swapSides(), flat_ = true;
}

void TurnView::layFlat(double from) {
  Side& b = *beside_;
  b.window = {from, from + flatTicks_, now_};
  b.pieces.clear();
  constexpr double kNever = std::numeric_limits<double>::infinity();
  if (const double first = std::max(from, 0.0); b.window.t1 > first) b.pieces.push_back({first, b.window.t1, 0.0, -kNever, kNever, 0, 0, 0, 0.0, 0.0});
  if (b.pieces.empty() || pieces_.empty() || !(column_ > 0.0)) return;
  // Both are in the picture's ring at once. The flat one's columns are where Flat itself has them, whole rings away or not; the land's make
  // room for them, all together, where they would lie in the same places or too far off.
  const auto place = [&](const Piece& p) { return std::pair{static_cast<int64_t>(std::floor((p.from + p.by) / column_)) + p.columns - 2 - LandEase::reach(per_), static_cast<int64_t>(std::ceil((p.to + p.by) / column_)) + p.columns + 2}; };
  const int64_t room = PrintPicture::roomFor(flatTicks_ / column_), ring = std::max<int64_t>(1, picture_.ring());
  Piece& flat = b.pieces.front();
  const auto fits = [&] {
    const auto [a, z] = place(flat);
    return std::all_of(pieces_.begin(), pieces_.end(), [&](const Piece& p) {
      const auto [c, d] = place(p);
      return std::max(z, d) - std::min(a, c) <= room && (p.columns == flat.columns || a >= d || c >= z);
    });
  };
  const auto lowest = [&] {
    int64_t low = std::numeric_limits<int64_t>::max();
    for (const Piece& p : pieces_) low = std::min(low, place(p).first);
    return low;
  };
  const int64_t rings = static_cast<int64_t>(std::llround(static_cast<double>(lowest() - place(flat).first) / static_cast<double>(ring)));
  for (const int64_t k : {rings, rings - 1, rings + 1}) {
    flat.columns = k * ring;
    if (fits()) return;
  }
  flat.columns = 0;
  at_.columns = 0, layPieces();
  if (fits()) return;
  at_.columns = PrintPicture::tiles(place(flat).second - lowest() + 2 * PrintPicture::tiles(1)), layPieces();  // (some room: they go on)
}

void TurnView::swapSides() noexcept {
  Side& b = *beside_;
  std::swap(window_, b.window), pieces_.swap(b.pieces);
  rows_.swap(b.rows), looks_.swap(b.looks), std::swap(frontRow_, b.frontRow), std::swap(wall_, b.wall), std::swap(there_, b.there);
  swapGround();
}

void TurnView::swapGround() noexcept { std::swap(terrain_, beside_->terrain), std::swap(slots_, beside_->slots), std::swap(land_, beside_->land); }

template <class F>
void TurnView::onLand(F&& f) {
  const bool other = std::exchange(flat_, false);
  if (other) swapSides();
  f();
  if (other) swapSides(), flat_ = true;
}

bool TurnView::rest(float dt) {
  const float to = turning_ || orbit_.snapping() ? 0.0f : 1.0f;
  if (beside_ == nullptr) rest_ = to;  // (there is no difference to be seen)
  if (rest_ == to) return false;
  rest_ = to > rest_ ? std::min(to, rest_ + dt / kGlideSeconds) : std::max(to, rest_ - dt / kGlideSeconds);
  return true;
}

void TurnView::allStale() noexcept {
  for (Slot& s : slots_) s.stale = true;
  if (beside_ != nullptr)
    for (Slot& s : beside_->slots) s.stale = true;
}

int64_t TurnView::slicesFor(double ticks) const noexcept {
  const double each = column_ * static_cast<double>(per_);
  if (!(each > 0.0)) return 0;
  const auto n = static_cast<int64_t>(std::ceil(ticks / each));
  return n + 6 <= static_cast<int64_t>(kTerrainSlots) ? 0 : n + 1;  // (all of the loop has room: its slices are there once, however often it is seen)
}

uint32_t TurnView::slotOf(const Piece& p, int64_t slice) const noexcept {
  return terrainSlotOf(slice + p.slices);
}

size_t TurnView::pieceAt(double box) const noexcept {
  const auto next = std::partition_point(pieces_.begin(), pieces_.end(), [&](const Piece& p) { return p.from <= box; });
  return next == pieces_.begin() ? 0 : static_cast<size_t>(next - pieces_.begin()) - 1;
}

std::span<const TurnView::Piece> TurnView::nearPieces() const noexcept {
  if (pieces_.empty()) return {};
  const size_t about = pieceAt(now_), first = about > kMostLaid / 2 ? about - kMostLaid / 2 : 0;
  return std::span(pieces_).subspan(first, std::min(kMostLaid, pieces_.size() - first));
}

void TurnView::layPieces() {
  pieces_.clear();
  const LandTime& time = landTime();
  time.each(window_.t0, window_.t1, [&](const LandTime::Stretch& s) {
    const LandTime::Stretch whole = time.at(s.from);
    if (const double from = std::max(s.from, -s.by); s.to > from) pieces_.push_back({from, s.to, s.by, whole.from, whole.to, 0, 0, 0, 0.0, 0.0});
  });
  if (pieces_.empty()) return;
  if (pieces_.size() > kMostPieces) pieces_.erase(pieces_.begin(), pieces_.end() - static_cast<std::ptrdiff_t>(kMostPieces));
  // The one now is in lies where it lay; the others beside it, as far off as the loop is long.
  const size_t k = pieceAt(now_);
  const auto lies = [&](Piece& p, const Piece& next, int64_t way) {
    const double ticks = std::fabs(p.by - next.by);
    p.slices = next.slices + way * slicesFor(ticks);
    p.columns = next.columns + way * (column_ > 0.0 ? PrintPicture::shiftFor(ticks / column_, flatTicks_ / column_) : 0);
    p.turn = next.turn + way;
  };
  pieces_[k].slices = at_.slices, pieces_[k].columns = at_.columns, pieces_[k].turn = at_.turn;
  for (size_t i = k + 1; i < pieces_.size(); ++i) lies(pieces_[i], pieces_[i - 1], 1);
  for (size_t i = k; i-- > 0;) lies(pieces_[i], pieces_[i + 1], -1);
  // VS.31: what was heard again since is there where it was heard last only. (Each stretch but the first begins at the loop's beginning:
  // together they are one.)
  double again0 = pieces_[k].song(pieces_[k].from), again1 = now_;
  for (size_t i = k; i-- > 0;) {
    Piece& p = pieces_[i];
    p.gone0 = std::max(p.from, again0 - p.by), p.gone1 = std::max(p.gone0, std::min(p.to, again1 - p.by));
    again0 = std::min(again0, p.song(p.from)), again1 = std::max(again1, p.song(p.to));
  }
  // (After a change of the loop two pieces may come to lie in one place of a ring: the older one, far behind now, is left out.)
  const double each = column_ * static_cast<double>(per_);
  if (k == 0 || !(each > 0.0)) return;
  const auto fits = [&](size_t i, double unit, int64_t Piece::* moved, int64_t room) {
    const auto place = [&](const Piece& p) { return std::pair{static_cast<int64_t>(std::floor(p.song(p.from) / unit)) + p.*moved, static_cast<int64_t>(std::ceil(p.song(p.to) / unit)) + p.*moved}; };
    const auto [a, b] = place(pieces_[i]);
    for (size_t j = i + 1; j < pieces_.size(); ++j)
      if (const auto [c, d] = place(pieces_[j]); std::max(b, d) - std::min(a, c) > room || (pieces_[j].*moved != pieces_[i].*moved && a < d && c < b)) return false;
    return true;
  };
  for (size_t i = k; i-- > 0;)
    if (!fits(i, each, &Piece::slices, kTerrainSlots) || !fits(i, column_, &Piece::columns, PrintPicture::roomFor(flatTicks_ / column_))) {
      pieces_.erase(pieces_.begin(), pieces_.begin() + static_cast<std::ptrdiff_t>(i) + 1);
      break;
    }
}

TickSpan TurnView::span() const noexcept {
  if (pieces_.empty()) return {std::max(0.0, window_.t0), window_.t1};
  TickSpan s;
  for (const Piece& p : pieces_) s = s | TickSpan{p.song(p.from), p.song(p.to)};
  return s;
}

// ---- the picture's heights --------------------------------------------------------------------------------------------------

void TurnView::printed(PrintPicture::Look look, double from, double to) {
  if (read(look, from, to)) changed();
}

bool TurnView::read(PrintPicture::Look look, double from, double to) {
  const UiTree* t = tree();
  if (!on_ || !timed_ || t == nullptr || t->resources() == nullptr || rect().empty()) return false;
  // (what is in the box more than once, and in one place in the picture's ring, is asked for once)
  parts_.clear(), near_.clear();
  const double before = static_cast<double>(LandEase::reach(per_)) * column_;  // (what the slices at the box' far edge look back to: else it is there or not as the box lay before)
  const auto take = [&](const Piece& p) {
    const PrintPicture::Piece x{p.song(std::max(p.from - before, p.begins)), p.song(p.to), p.columns};
    const auto had = std::find_if(parts_.begin(), parts_.end(), [&](const PrintPicture::Piece& y) { return y.shift == x.shift && x.from <= y.to && x.to >= y.from; });
    if (had == parts_.end()) parts_.push_back(x);
    else had->from = std::min(had->from, x.from), had->to = std::max(had->to, x.to);
    if (look != PrintPicture::Look::Near) return;
    if (const double a = std::max(from, p.from), b = std::min(to, p.to); b > a) near_.push_back({p.song(a), p.song(b)});
  };
  std::for_each(pieces_.begin(), pieces_.end(), take);
  if (beside_ != nullptr) std::for_each(beside_->pieces.begin(), beside_->pieces.end(), take);
  std::optional<PrintPicture::Hand> hand;
  if (hand_ && !pieces_.empty() && pane_.hurries()) {
    const double box = boxAt(2.0f * (hand_->x - static_cast<float>(pane_.plotRect().x)) / static_cast<float>(std::max(1, pane_.plotRect().w)) - 1.0f);
    const Piece& p = pieces_[pieceAt(box)];
    hand = PrintPicture::Hand{p.song(box), p.columns};
  }
  picture_.hurry(hand);
  const PrintPicture::Change c = picture_.sync(t->resources()->images, port_.prints(), parts_, pane_.devicePxPerTick(), look, near_);
  if (c.any()) {
    if (per_ > 0) {
      const double each = column_ * static_cast<double>(per_);
      const double reach = static_cast<double>(LandEase::reach(per_)) * column_;
      for (const TickSpan& x : picture_.changes()) {
        ease_.forget(static_cast<int64_t>(std::floor(x.from / column_)), static_cast<int64_t>(std::ceil(x.to / column_)));
        const auto change = [&](Slot& s) {
          s.stale = s.stale || (static_cast<double>(s.slice + 1) * each > x.from && std::max(static_cast<double>(s.slice) * each - reach, static_cast<double>(s.part.first) * column_) < x.to);
        };
        std::for_each(slots_.begin(), slots_.end(), change);
        if (beside_ != nullptr) std::for_each(beside_->slots.begin(), beside_->slots.end(), change);
      }
    }
    if (!playing_) nowStale_ = true;
    terrain_->pictureChanged();
    if (beside_ != nullptr) beside_->terrain->pictureChanged();
  }
  if (c.more) requestFrame();
  return c.any();
}

void TurnView::readShape() {
  const bool has = highlight_ != nullptr && highlight_->shows();  // (a loop is its line alone while it is drawn: paintTool)
  if (has ? shape_ == highlight_->shape() : shape_.empty()) return;
  rim_.laid = false;
  // Only the slices in which another part is lit than before.
  const double each = column_ * static_cast<double>(per_);
  shape_.cut(HighlightShape::Cut::X, 0.0, each, -HUGE_VAL, HUGE_VAL, lit_[0]);
  if (has) shape_ = highlight_->shape();
  else shape_.clear();
  shape_.cut(HighlightShape::Cut::X, 0.0, each, -HUGE_VAL, HUGE_VAL, lit_[1]);
  nowStale_ = true;
  const auto change = [&](Slot& s) {
    const auto [a, a1] = std::ranges::equal_range(lit_[0], s.slice, {}, &HighlightShape::Stretch::strip);
    const auto [b, b1] = std::ranges::equal_range(lit_[1], s.slice, {}, &HighlightShape::Stretch::strip);
    s.stale = s.stale || !std::equal(a, a1, b, b1, [](const HighlightShape::Stretch& x, const HighlightShape::Stretch& y) { return x.lo == y.lo && x.hi == y.hi; });
  };
  std::for_each(slots_.begin(), slots_.end(), change);
  if (beside_ != nullptr) std::for_each(beside_->slots.begin(), beside_->slots.end(), change);
}

uint32_t TurnView::Moves::key() const noexcept {
  uint32_t h = 0;
  for (size_t i = 0; i < n; ++i) {
    const auto db = static_cast<int32_t>(std::lround(all[i].db * 8.0f));
    if (db != 0) h += static_cast<uint32_t>(std::hash<doc::DeviceId>{}(all[i].band)) * 0x9E3779B1u ^ static_cast<uint32_t>(db) * 0x85EBCA77u;
  }
  return h + heard * 0xC2B2AE3Du;
}

bool TurnView::movesAt(double tick, Moves& out) const {
  const double lane = edited_.time.lane(tick);
  out.n = motion_ != nullptr && eq_ && eq_->active ? std::min(motion_->at(edited_.source, lane, out.all), out.all.size()) : 0;
  std::array<BandMove, doc::kMaxBandsPerChain> known;
  out.heard = out.n != 0 && picture_.marked() ? static_cast<uint32_t>(motion_->heard(edited_.source, lane, known)) : 0;
  return out.n != 0;
}

bool TurnView::movesNow(Moves& out) const {
  (void)movesAt(now_, out);
  if (!playing_) {
    Moves m;
    for (uint32_t i = 1; i < kNowColumns; ++i) {
      if (!movesAt(now_ + i * kColumn, m)) continue;
      for (size_t k = 0; k < m.n; ++k) {
        const auto end = out.all.begin() + static_cast<std::ptrdiff_t>(out.n);
        const auto had = std::find_if(out.all.begin(), end, [&](const BandMove& x) { return x.band == m.all[k].band; });
        if (had == end) out.all[out.n++] = m.all[k];
        else if (std::fabs(m.all[k].db) > std::fabs(had->db)) *had = m.all[k];
      }
    }
  }
  return out.n != 0;
}

void TurnView::cover(Coat& c, uint32_t i, const float* power) const noexcept {
  constexpr uint32_t kCell = kRows / kMaskCells;
  for (uint32_t k = 0; k < kMaskCells; ++k) {
    const float s = 1.0f - std::exp(-std::fabs(10.0f * std::log10(std::max(power[k * kCell + kCell / 2], 1e-9f))) / kCoatDb);
    if (s > c.strong[k]) c.strong[k] = s, c.band[k] = static_cast<uint8_t>(i % kCutTint);
  }
}

void TurnView::coatMarks(Coat& c, double tick0, double tick1) const {
  if (!picture_.marked()) return;
  std::array<float, kMaskCells> marks;
  picture_.land(tick0, tick1, {marks, c.field, c.broken});
  for (uint32_t k = 0; k < kMaskCells; ++k)
    if (const float s = kMarkCoat * std::fabs(marks[k]); s > c.strong[k]) c.strong[k] = s, c.band[k] = static_cast<uint8_t>(marks[k] < 0.0f ? kCutTint : kBoostTint);
}

// What dynamic bands do, onto the land: `db` over the rows, where pushOf() says they do anything (null: they do not).
void TurnView::veil(Coat& c, const float* db, double tick0, double tick1) const {
  for (float& s : c.strong) s *= kBandCoat;
  coatMarks(c, tick0, tick1);
  if (db == nullptr || picture_.marks().look == MarkLook::Outline) return;  // (its field is its lines)
  constexpr uint32_t kCell = kRows / kMaskCells;
  for (uint32_t k = 0; k < kMaskCells; ++k) {
    const float d = db[k * kCell + kCell / 2], f = std::copysign(cloudOf(1.0, static_cast<double>(std::fabs(d))), d);
    if (std::fabs(f) > std::fabs(c.field[k])) c.field[k] = f;
  }
}

void TurnView::mark(const Coat& c, const bool* lit, float* cells) const noexcept {
  for (uint32_t k = 0; k < kMaskCells; ++k) cells[k] = terrainMark(lit == nullptr || lit[k], c.strong[k], c.band[k], c.field[k], c.broken[k] != 0);
}

// `db`: what all of them do together, over the rows; into `coat` what each of them does by itself. Both to an EQ whose still bands stand as they do.
bool TurnView::pushOf(const Moves& m, double tick, float* db, Coat* coat) const {
  const double lane = edited_.time.lane(tick), rate = ctx_.sampleRate() * eq_->oversample;
  const auto mix = static_cast<float>(eq_->mixKnown ? eq_->mix : 1.0);
  alignas(32) std::array<float, kRows> power;
  Through still, all;
  bool any = false;
  for (size_t i = 0; i < m.n; ++i) {
    const doc::PaintBand* b = band(m.all[i].band);
    if (b == nullptr || std::fabs(m.all[i].db) < 0.05f) continue;
    if (!std::exchange(any, true) && mix < 1.0f) still = throughStill(*eq_, lane, rate), all = still;  // (without a Mix it cancels out)
    const Through one = throughDynamic(*b, lane, rate, static_cast<double>(m.all[i].db));
    all *= one;
    if (coat == nullptr) continue;
    Through alone = still;
    throughMix(alone *= one, still, mix, power.data());
    cover(*coat, static_cast<uint32_t>(b - eq_->bands.data()), power.data());
  }
  if (!any) return false;
  throughMix(all, still, mix, power.data());
  for (uint32_t r = 0; r < kRows; ++r) db[r] = 10.0f * std::log10(std::max(power[r], 1e-9f));
  return true;
}

uint32_t TurnView::slice(int64_t n, float* heights, Coat& coat, const LandEase::Part& part) const {
  std::array<float, kRows> printed;
  const uint32_t moved = slice(n, heights, printed.data(), coat, part);
  for (uint32_t r = 0; r < kRows; ++r) heights[r] = mix(heights[r], printed[r], front_);
  return moved;
}

// Both heights at once, whichever is seen: the terrain has them both, so a turn makes and uploads none.
uint32_t TurnView::slice(int64_t n, float* eased, float* printed, Coat& coat, const LandEase::Part& part) const {
  ease_.slice(picture_, n, part, eased);
  // From the front all slices stand in one plane, and what they are compared with is a curve of single columns: there they are as high as they
  // were printed. (Noise at its average would have an outline 5 dB lower there.)
  alignas(32) std::array<uint16_t, kRows> most{};
  for (int64_t c = n * per_; c < (n + 1) * per_; ++c)
    if (const uint16_t* h = picture_.heights(c); h != nullptr)
      for (uint32_t r = 0; r < kRows; r += 16)
        _mm256_store_si256(reinterpret_cast<__m256i*>(most.data() + r),
                           _mm256_max_epu16(_mm256_load_si256(reinterpret_cast<const __m256i*>(most.data() + r)), _mm256_loadu_si256(reinterpret_cast<const __m256i*>(h + r))));
  for (uint32_t r = 0; r < kRows; ++r) printed[r] = static_cast<float>(most[r]) * (1.0f / 65535.0f);
  const double middle = (static_cast<double>(n) + 0.5) * column_ * static_cast<double>(per_);
  coat = {};
  Moves moves;
  std::array<float, kRows> db;
  const bool pushed = movesAt(middle, moves) && pushOf(moves, middle, db.data(), &coat);
  if (pushed && edited_.together)
    for (float* const h : {eased, printed})
      for (uint32_t r = 0; r < kRows; ++r)
        if (h[r] > 0.0f) h[r] = picture_.high().moved(r, h[r], db[r]);
  const double half = 0.5 * column_ * static_cast<double>(per_);
  veil(coat, pushed ? db.data() : nullptr, middle - half, middle + half);
  return moves.key();
}

// The slices [first, last] into their slots, those that are not there or not as they are now.
void TurnView::slices(const Piece& p, int64_t first, int64_t last) {
  const double each = column_ * static_cast<double>(per_);
  bool cut = false;
  thread_local std::vector<HighlightShape::Stretch> stretches;  // lint-static-ok: UI thread scratch
  stretches.clear();
  size_t at = 0;
  uint32_t begin = 0;
  batch_.clear(), printed_.clear();
  const auto flush = [&] {
    if (!batch_.empty()) terrain_->setLevels(begin, batch_), terrain_->setSecond(begin, printed_, kRows);
    batch_.clear(), printed_.clear();
  };
  picture_.lookAt(p.columns);
  LandEase::Part part, older;  // (what lies over a seam isn't played before it, and what this pass printed not before what is left of the last one)
  if (std::isfinite(p.begins)) part.first = std::max<int64_t>(0, static_cast<int64_t>(std::ceil(p.song(p.begins) / column_ - 1e-9)));
  older.first = newest_ < std::numeric_limits<int64_t>::max() ? std::max(part.first, newest_ * per_) : part.first;
  for (int64_t n = first; n <= last; ++n) {
    const uint32_t slot = slotOf(p, n);
    Slot& s = slots_[slot];
    const LandEase::Part here = LandEase::near(n < newest_ ? part : older, n, per_);
    if (s.slice == n && s.part != here) s.stale = true;
    if (slot == 0 || (s.slice == n && !s.stale)) flush();
    if (s.slice == n && !s.stale) continue;
    if (batch_.empty()) begin = slot;
    const size_t base = batch_.size();
    batch_.resize(base + kTerrainCols, 0.0f);
    printed_.resize(printed_.size() + kRows);
    float *const out = batch_.data() + base, *const printed = printed_.data() + printed_.size() - kRows;
    Coat coat;
    s = {n, false, slice(n, out, printed, coat, here), here};
    land_.put(slot, out, printed);
    for (uint32_t r = 0; r < kRows; ++r) out[r] = terrainSlope(out[r], ease_.tints()[r]);
    // VS.51: as see-through as they would be at the usual tilt, or less where this one lifts them. (At the usual one nothing is packed: as they are
    // high. In Front that is the same; on the way there from 3D it is the height that is drawn, between what is held and what was printed.)
    if (picture_.high().slope() != kSlope) {
      static const RowHeights usual;
      alignas(32) std::array<float, kRows> as;
      for (uint32_t r = 0; r < kRows; r += 8) _mm256_store_ps(as.data() + r, usual.heightsOf(r, picture_.high().levelsDb(r, _mm256_loadu_ps(printed + r))));
      for (uint32_t r = 0; r < kRows; ++r) printed[r] = terrainThin(printed[r], std::max(as[r], printed[r]));
    }
    const bool shaped = !shape_.empty();
    std::array<bool, kMaskCells> lit{};
    if (shaped && !std::exchange(cut, true))
      shape_.cut(HighlightShape::Cut::X, 0.0, each, static_cast<double>(n) * each, static_cast<double>(last + 1) * each, stretches);
    while (at < stretches.size() && stretches[at].strip < n) ++at;
    for (size_t k = at; k < stretches.size() && stretches[k].strip == n; ++k) {
      constexpr double kPer = static_cast<double>(kMaskCells) / kRows;
      const auto a = static_cast<int64_t>(std::floor(stretches[k].lo * kPer)), b = static_cast<int64_t>(std::ceil(stretches[k].hi * kPer));
      for (int64_t c = std::max<int64_t>(a, 0); c < std::min<int64_t>(b, kMaskCells); ++c) lit[static_cast<size_t>(c)] = true;
    }
    mark(coat, lit.data(), out + kRows);
  }
  flush();
  picture_.lookAt(0);
}

// ---- now -------------------------------------------------------------------------------------------------------------------

PrintPicture::Pass TurnView::passAt(const LandTime::Stretch& s, bool over) const {
  const double beside = kJump * ticksPerSecond(now_);
  return {s.song(std::max(s.from, began_)), over ? s.song(s.to) : now_, over || !(loopTo_ > loopFrom_) ? std::numeric_limits<double>::infinity() : loopTo_, beside, over};
}

void TurnView::hear() {
  heard_ = -1.0;
  if (!playing_) return;
  const LandTime::Stretch on = time_.at(now_);
  const PrintPicture::Pass pass = passAt(on, false);
  const double hold = kStraggle * ticksPerSecond(now_), to = picture_.heard(port_.prints(), pass, hold);
  if (to < 0.0) return;
  heard_ = on.box(to);
  if (to > pass.from || on.from <= began_ || now_ - on.from >= kHold * ticksPerSecond(now_)) return;
  // It has just gone back: what is being printed is the loop's end.
  const LandTime::Stretch before = time_.at(on.from - 1.0);
  const PrintPicture::Pass last = passAt(before, true);
  if (const double end = picture_.heard(port_.prints(), last, hold); end > last.from) heard_ = before.box(end);
}

void TurnView::readNow(float dt) {
  waited_ += dt;
  if (!nowStale_ && nowAt_ == now_) return;
  dt = std::exchange(waited_, 0.0f);  // (the playhead stands for some frames between two of the engine's blocks)
  const size_t n = picture_.sources();
  std::array<uint16_t, kRows> sum;
  each_.resize(n * kRows);
  heldEach_.resize(n * kRows, 0.0f);
  const bool summed = picture_.summed();  // (each_: how much of the colour is whose)
  if (playing_) {
    const LandTime::Stretch on = time_.at(now_);
    const double hold = kHold * ticksPerSecond(now_), since = now_ - on.from;
    const PrintPicture::Pass pass = passAt(on, false);
    printedTo_ = picture_.front(port_.prints(), now_, std::min(hold, since), sum_.data(), each_.data(), &pass);
    if (printedTo_ >= 0.0) {
      printedTo_ = on.box(printedTo_);
    } else if (since < hold && on.from > began_) {  // it has just gone back: what sounded last is the loop's end
      const LandTime::Stretch before = time_.at(on.from - 1.0);
      const PrintPicture::Pass last = passAt(before, true);
      printedTo_ = picture_.front(port_.prints(), before.song(on.from) - 1.0, hold - since, sum_.data(), each_.data(), &last);
      if (printedTo_ >= 0.0) printedTo_ = before.box(printedTo_);
    }
  } else {
    printedTo_ = -1.0;
    read_.resize(n * kRows);
    sum_.fill(0);
    std::fill(each_.begin(), each_.end(), uint16_t{0});
    for (uint32_t i = 0; i < kNowColumns; ++i) {
      if (picture_.front(port_.prints(), now_ + i * kColumn, 0.0, sum.data(), read_.data()) < 0.0) continue;
      if (summed)  // (of the moment it is the loudest)
        for (uint32_t r = 0; r < kRows; ++r)
          for (size_t k = r; k < each_.size() && sum[r] > sum_[r]; k += kRows) each_[k] = read_[k];
      for (uint32_t r = 0; r < kRows; ++r) sum_[r] = std::max(sum_[r], sum[r]);
      for (size_t k = 0; k < each_.size() && !summed; ++k) each_[k] = std::max(each_[k], read_[k]);
    }
  }
  const float keep = playing_ && dt > 0.0f ? std::exp(-dt / kFall) : 0.0f;
  const auto fall = [keep](std::span<float> held, std::span<const uint16_t> now) {
    for (size_t i = 0; i < held.size(); ++i) held[i] = std::max(held[i] * keep, static_cast<float>(now[i]) * (1.0f / 65535.0f));
  };
  fall(held_, sum_);
  if (summed) {  // (whose it is follows quickly: it pulses as partials beat)
    const float still = playing_ && dt > 0.0f ? std::exp(-dt / kFollow) : 0.0f;
    for (size_t i = 0; i < heldEach_.size(); ++i) heldEach_[i] = mix(static_cast<float>(each_[i]) * (1.0f / 65535.0f), heldEach_[i], still);
    for (uint32_t r = 0; r < kRows; ++r) {
      uint32_t theirs = 0;
      for (size_t k = r; k < each_.size(); k += kRows) theirs += each_[k];
      const float rest = sum_[r] != 0 ? 1.0f - static_cast<float>(theirs) * (1.0f / 65535.0f) : 0.0f;
      other_[r] = mix(rest > 0.01f ? rest : 0.0f, other_[r], still);
    }
  }
  else fall(heldEach_, each_);
  nowAt_ = now_;
  nowStale_ = false;

  // Which sources have a line: the loudest, should there be too many; a single one is what is seen anyway.
  // Summed: one line, in the blend of their colours.
  curveOf_.clear();
  if (summed) curveOf_.push_back(0);
  else if (n > 1) {
    std::vector<std::pair<float, uint32_t>> peaks;
    for (uint32_t i = 0; i < n; ++i)
      if (const float p = *std::max_element(heldEach_.begin() + static_cast<std::ptrdiff_t>(i * kRows), heldEach_.begin() + static_cast<std::ptrdiff_t>((i + 1) * kRows)); p > 0.0f) peaks.push_back({p, i});
    if (peaks.size() > kMostCurves) {
      std::nth_element(peaks.begin(), peaks.begin() + kMostCurves, peaks.end(), std::greater<>());
      peaks.resize(kMostCurves);
    }
    for (const auto& p : peaks) curveOf_.push_back(p.second);
    std::sort(curveOf_.begin(), curveOf_.end());
  }

  // The live slot, one a line, the outline.
  std::array<float, kRows> db;
  Coat coat;
  Moves moves;
  pushed_ = movesNow(moves) && pushOf(moves, now_, db.data(), &coat);
  const auto moved = [&](std::span<const float> h, float* out, float way) {
    if (way == 0.0f) std::copy_n(h.data(), kRows, out);
    else
      for (uint32_t r = 0; r < kRows; ++r) out[r] = h[r] > 0.0f ? picture_.high().moved(r, h[r], way * db[r]) : 0.0f;
  };
  const float down = pushed_ && edited_.together ? 1.0f : 0.0f;
  batch_.assign((1 + curveOf_.size() + (pushed_ ? 1 : 0)) * kTerrainCols, 0.0f);
  moved(held_, batch_.data(), down);
  if (summed) {
    const std::span<const PrintPicture::Source> sources = pane_.sources();
    std::vector<std::array<float, 4>> colours;
    for (size_t i = 0; i < std::min(n, sources.size()); ++i) {
      const Rgbf c = rgbOf(shade(rampAt(sources[i].colour, 0.75f), false, sources[i].dimmed));
      colours.push_back(mixable(c.r, c.g, c.b));
    }
    colours.push_back(SumMixer::kUnknown);
    std::vector<float> weights(colours.size());
    float* const line = batch_.data() + kTerrainCols;
    std::copy_n(batch_.data(), kRows, line);
    for (uint32_t c = 0; c < kMaskCells; ++c) {
      // (Where its rows are loud, not where they are many.)
      std::fill(weights.begin(), weights.end(), 0.0f);
      for (uint32_t r = c * kRows / kMaskCells; r < (c + 1) * kRows / kMaskCells; ++r)
        for (size_t i = 0; i < weights.size(); ++i) weights[i] += (i + 1 < weights.size() ? heldEach_[i * kRows + r] : other_[r]) * (held_[r] * held_[r] + 1e-6f);
      const Rgbf x = blended(weights, colours);
      line[kRows + c] = terrainColour(x.r, x.g, x.b);
    }
  }
  for (size_t k = 0; k < curveOf_.size() && !summed; ++k) moved(std::span<const float>(heldEach_).subspan(curveOf_[k] * size_t{kRows}, kRows), batch_.data() + (1 + k) * kTerrainCols, down);
  // A line steps back where another one is over it: 16 of them stay readable, each where it is the loudest.
  constexpr uint32_t kCell = kRows / kMaskCells;
  std::array<float, kMaskCells> top{};
  std::vector<float>& own = cells_;
  own.assign(curveOf_.size() * kMaskCells, 0.0f);
  for (size_t k = 0; k < curveOf_.size() && !summed; ++k)
    for (uint32_t c = 0; c < kMaskCells; ++c) {
      const float* const h = batch_.data() + (1 + k) * kTerrainCols + c * kCell;
      float most = h[0];
      for (uint32_t r = 1; r < kCell; ++r) most = std::max(most, h[r]);
      own[k * kMaskCells + c] = most, top[c] = std::max(top[c], most);
    }
  for (size_t k = 0; k < curveOf_.size() && !summed; ++k)
    for (uint32_t c = 0; c < kMaskCells; ++c) batch_[(1 + k) * kTerrainCols + kRows + c] = mix(1.0f, kUnder, turn::smooth((top[c] - own[k * kMaskCells + c]) / kUnderBy));
  if (pushed_) {
    moved(held_, without_.data(), edited_.together ? 0.0f : -1.0f);
    std::copy(without_.begin(), without_.end(), batch_.end() - kTerrainCols);
    mark(coat, nullptr, batch_.data() + batch_.size() - kMaskCells);
  }
  std::array<bool, kMaskCells> lit;
  for (uint32_t c = 0; c < kMaskCells; ++c) lit[c] = shape_.empty() || shape_.contains({now_, (c + 0.5) * kRows / kMaskCells});
  veil(coat, pushed_ ? db.data() : nullptr, now_, now_ + column_);
  mark(coat, lit.data(), batch_.data() + kRows);
  terrain_->setLevels(kTerrainLiveSlot, batch_);
  if (beside_ != nullptr) beside_->terrain->setLevels(kTerrainLiveSlot, batch_);
  land_.putNow(batch_.data());
  if (beside_ != nullptr) beside_->land.putNow(batch_.data());
}

// ---- the EQ ----------------------------------------------------------------------------------------------------------------

const doc::PaintBand* TurnView::band(doc::DeviceId id) const noexcept {
  if (eq_ && id.valid())
    for (const doc::PaintBand& b : eq_->bands)
      if (b.id == id) return &b;
  return nullptr;
}

void TurnView::readEq() {
  if (!editable() && mode_ == TurnMode::Flat) return;  // (it fades)
  const std::optional<doc::PaintEq>* now = edited_.lines != nullptr && edited_.lines->target().track.valid() ? &edited_.lines->eq() : nullptr;
  stands_ = now != nullptr && (!*now || (*now)->form == doc::EqForm::Plain);
  const bool axis = eqRow0_ != across_.row0 || eqRow1_ != across_.row1 || hz_.empty();
  const uint64_t stamp = motion_ != nullptr ? motion_->stamp() : 0;
  // (Painted strokes have lanes, and yet nothing of most of them changes from one frame to the next: VS.26.)
  const double lane = edited_.time.lane(now_);
  const auto moves = [&] { return std::any_of(eq_->bands.begin(), eq_->bands.end(), [&](const doc::PaintBand& b) { return !b.moved && !sameAt(b, eqLane_, lane); }); };
  if (stands_ && *now && eq_ && !axis && sameBands(*eq_, **now) && !(eqMoves_ && moves())) {
    if (stamp != eqStamp_ || eqTick_ != now_) {
      eqStamp_ = stamp, eqTick_ = now_;
      if (!totalFull_.empty()) readBands();
    }
    return;
  }
  if (stands_ && axis) {
    // The points lie evenly on the EQ display's axis.
    eqRow0_ = across_.row0, eqRow1_ = across_.row1;
    hz_.resize(kCurvePoints), curveRow_.resize(kCurvePoints);
    const double lo = panel::tOfHz(hzOfRow(eqRow0_)), hi = panel::tOfHz(hzOfRow(eqRow1_));
    for (uint32_t i = 0; i < kCurvePoints; ++i) {
      hz_[i] = panel::hzOfT(lo + (hi - lo) * i / (kCurvePoints - 1));
      curveRow_[i] = rowOfHz(hz_[i]);
    }
    turnsAt_ = 0.0, curveF_.clear();
  }
  if (!stands_ || !*now) {
    eq_.reset(), nodes_.clear(), total_.clear(), bandDb_.clear(), bandFull_.clear(), totalFull_.clear();
    high_ = 0.0f;
    return;
  }
  ++eqReads_;
  eq_ = **now;
  eqTick_ = now_, eqLane_ = lane, eqStamp_ = stamp;
  eqMoves_ = std::any_of(eq_->bands.begin(), eq_->bands.end(), [](const doc::PaintBand& b) { return !b.moved && !b.still(); });
  const double rate = ctx_.sampleRate() * eq_->oversample;
  if (std::exchange(turnsAt_, rate) != rate) turnsOf(hz_, rate, turns_);
  whole_.assign(kCurvePoints, eq_->active && eq_->outputKnown ? std::pow(10.0, eq_->outputDb / 20.0) : 1.0);
  bandDb_.resize(eq_->bands.size()), bandFull_.resize(eq_->bands.size()), dynamicH_.resize(eq_->bands.size()), bandNow_.assign(eq_->bands.size(), 0.0f);
  nodes_.clear();
  bool dynamic = false;
  for (uint32_t i = 0; i < eq_->bands.size(); ++i) {
    const doc::PaintBand& b = eq_->bands[i];
    if (b.still()) nodes_.push_back({b.id, i + 1, b.type, panel::bandColour(i), {}, b.moved || !b.active || !eq_->active, doc::bandTypeHasGain(b.type)});
    dynamicH_[i].clear(), bandFull_[i].clear(), bandDb_[i].clear();
    if ((b.moved || restsAt(b, lane)) && !(b.dynamic && b.active)) continue;  // (what a cable makes of a band is not known here, nor in the picture)
    one_.assign(kCurvePoints, 1.0);
    if (!b.moved) timesBandAt(b, lane, rate, turns_, one_.data());
    std::vector<float>& db = b.dynamic && b.active ? bandFull_[i] : bandDb_[i];
    db.resize(kCurvePoints);
    for (uint32_t k = 0; k < kCurvePoints; ++k) db[k] = dbOf(one_[k]);
    if (b.dynamic && b.active) {
      dynamic = dynamic || eq_->active;
      dynamicH_[i] = one_;
    } else if (eq_->active) {
      for (uint32_t k = 0; k < kCurvePoints; ++k) whole_[k] *= one_[k];
    }
  }
  totalFull_.clear();
  if (dynamic) {
    one_ = whole_;
    for (const std::vector<std::complex<double>>& h : dynamicH_)
      for (size_t k = 0; k < h.size(); ++k) one_[k] *= h[k];
    mixed(one_, totalFull_);
  }
  readBands();
}

// A dynamic band lets a share of what it makes of the sound at its Gain into it (pq/dsp/band_dynamics.h).
void TurnView::readBands() {
  Moves moves;
  (void)movesNow(moves);
  one_ = whole_;
  for (size_t i = 0; i < dynamicH_.size(); ++i) {
    if (dynamicH_[i].empty()) continue;
    const doc::DeviceId id = eq_->bands[i].id;
    bandNow_[i] = 0.0f;
    for (size_t k = 0; k < moves.n; ++k)
      if (moves.all[k].band == id) bandNow_[i] = moves.all[k].db;
    const double share = dsp::bandDynamicsShare(std::fabs(static_cast<double>(bandNow_[i])), eq_->bands[i].gain.at(edited_.time.lane(now_)));
    bandDb_[i].resize(kCurvePoints);
    for (uint32_t k = 0; k < kCurvePoints; ++k) {
      const std::complex<double> h = 1.0 + share * (dynamicH_[i][k] - 1.0);
      bandDb_[i][k] = dbOf(h);
      if (eq_->active) one_[k] *= h;
    }
  }
  mixed(one_, total_);
  high_ = 0.0f;
  for (const std::vector<float>* v : {&total_, &totalFull_})
    for (const float db : *v) high_ = std::max(high_, db);
}

void TurnView::mixed(std::span<const std::complex<double>> wet, std::vector<float>& db) const {
  const double much = eq_->active && eq_->mixKnown ? eq_->mix : 1.0;
  db.resize(wet.size());
  for (size_t k = 0; k < wet.size(); ++k) db[k] = dbOf(1.0 + much * (wet[k] - 1.0));
}

float TurnView::turnedTop() const noexcept { return plane_.stand(1.0f, 0.0f, kFlatPerDb, plane::deeperIn(turnedRect())).top; }
turn::Lens TurnView::lensAt(const cam3d::Pose& p) const noexcept { return turn::projector(p, pane_.plotRect().toRect(), turnedRect(), turnedTop(), ends_); }

float TurnView::heightOfDb(double db) const noexcept {
  return stand_.heightOf(static_cast<float>(db));
}

Vec2 TurnView::place(double hz, double db) const noexcept {
  const double t = window_.t1 > window_.t0 ? 2.0 * (window_.now - window_.t0) / (window_.t1 - window_.t0) - 1.0 : 1.0;
  return view_(across_.at(rowOfHz(hz)), heightOfDb(db), static_cast<float>(std::clamp(t, -1.0, 1.0)));
}

void TurnView::placeNodes() {
  for (Node& n : nodes_) {
    const doc::PaintBand* b = band(n.band);
    const double hz = b->frequency.at(now_);
    double db = n.gains ? b->gain.at(now_) : 0.0;
    if (!n.gains) {  // on its own curve
      const auto k = static_cast<size_t>(std::upper_bound(hz_.begin(), hz_.end(), hz) - hz_.begin());
      const std::vector<float>& v = bandDb_[n.number - 1];
      if (k > 0 && k < v.size()) db = v[k - 1] + (v[k] - v[k - 1]) * (hz - hz_[k - 1]) / (hz_[k] - hz_[k - 1]);
      db = std::max(db, -kEqDb);  // (deep in a stop band it is where it can still be taken)
    }
    n.at = place(hz, db);
    if (hz < hz_.front() * 0.999 || hz > hz_.back() * 1.001) n.at = {-1e6f, -1e6f};  // (scrolled out of the picture)
  }
}

std::optional<Vec2> TurnView::nodeOf(doc::DeviceId id) const {
  for (const Node& n : nodes_)
    if (n.band == id) return n.at;
  return std::nullopt;
}

const TurnView::Node* TurnView::nodeAt(Vec2 p) const noexcept {
  if (!editable() || facing() < kFacing) return nullptr;
  const float unit = kEqSize * (tree() != nullptr ? tree()->scale() : 1.0f), r = panel::nodeReach(unit) * unit;
  const Node* best = nullptr;
  float most = r * r;
  for (const Node& n : nodes_) {
    const float dx = n.at.x - p.x, dy = n.at.y - p.y, d = dx * dx + dy * dy;
    if (d <= most) best = &n, most = d;
  }
  return best;
}

// ---- the plane (VS.25) -----------------------------------------------------------------------------------------------------

void TurnView::setPlane(EqMarks::Layer does) {
  if (plane_.set(std::move(does)) && on_) changed();
}

void TurnView::setPlaneOn(bool on) {
  if (plane_.setOn(on) && on_) changed();
}

// A hand that moves something of the EQ, here or in a control: a scale that changed now would change under it.
bool TurnView::held() const {
  const UiTree* t = tree();
  return dragged_.valid() || pulls() || pane_.holder_ != nullptr || (t != nullptr && t->captured() != nullptr && t->captured() != this);
}

// True: it stands elsewhere than when this frame began.
bool TurnView::readPlane(EqPlane::Frame f) {
  plane_.setFront(high_, playing_);
  if (plane_.idle()) {
    plane_.rest(*terrain_);
    return false;
  }
  // The front edge has the very curve that is drawn there.
  thread_local std::vector<float> now;  // lint-static-ok: UI thread scratch
  now.assign(kRows, 0.0f);
  if (eq_ && total_.size() == kCurvePoints) {
    size_t k = 0;
    for (uint32_t r = 0; r < kRows; ++r) {
      const double row = r + 0.5;
      while (k + 2 < kCurvePoints && curveRow_[k + 1] < row) ++k;
      now[r] = mix(total_[k], total_[k + 1], static_cast<float>(std::clamp((row - curveRow_[k]) / std::max(curveRow_[k + 1] - curveRow_[k], 1e-9), 0.0, 1.0)));
    }
    if (eq_->active)
      for (const doc::PaintBand& b : eq_->bands)  // (their nodes have to have room, too)
        if (b.active && b.still() && doc::bandTypeHasGain(b.type)) f.edge = std::max(f.edge, static_cast<float>(std::min(std::fabs(b.gain.at(now_)), kEqDb)));
  }
  // An edited dynamic band makes something else of what it did there. (Of the others setPlane() says where they are another one.)
  const std::span<const doc::PaintBand> bands = eq_ ? std::span<const doc::PaintBand>(eq_->bands) : std::span<const doc::PaintBand>{};
  const auto answers = [](const doc::PaintBand& b) { return b.dynamic; };
  size_t k = 0;
  if (!std::all_of(bands.begin(), bands.end(), [&](const doc::PaintBand& b) { return !answers(b) || (k < answers_.size() && answers_[k++] == b); }) || k != answers_.size()) {
    answers_.clear();
    std::copy_if(bands.begin(), bands.end(), std::back_inserter(answers_), answers);
    plane_.answersChanged();
  }
  plane_.setHand(handDb ? handDb() : 0.0);
  f.motion = motion_ != nullptr ? motion_->stamp() : 0;
  f.near = now_ - kReach * ticksPerSecond(now_);
  f.playing = playing_;
  const auto moved = [this](double tick, float* db) -> uint32_t {
    Moves m;
    if (!movesAt(tick, m)) return 0;
    std::array<float, kRows> its;
    if (db != nullptr && pushOf(m, tick, its.data(), nullptr))
      for (uint32_t r = 0; r < kRows; ++r) db[r] += its[r];
    return m.key();
  };
  return plane_.read(f, moved, now, *terrain_);
}

// ---- the terrain -----------------------------------------------------------------------------------------------------------

// What the picture needs to know of its rows.
struct TurnView::Around {
  float dark = 0.0f;   // around a highlight
  float comes = 0.0f;  // how much of what comes next is there
  float seen = 0.0f;   // bars, all pieces together
};

bool TurnView::prepare(TexturePool* images) {
  const IRect r = rect();
  if (images == nullptr || r.empty()) return there_ = false;
  if (terrain_->attach(images, kMostCurves + 2, true)) {
    for (Slot& s : slots_) s = {};
    nowStale_ = true;
  }
  if (beside_ != nullptr && beside_->terrain->attach(images, kMostCurves + 2, true)) {
    for (Slot& s : beside_->slots) s = {};
    nowStale_ = true;
  }
  if (!timed_) (void)readTime(0.0f);
  if (const cam3d::Pose at = home(); !(at == home_) && !orbit_.snapping()) {  // (another pane: where 3D opens is another place; on its way it arrives first)
    if (mode_ == TurnMode::Turned && orbit_.pose == home_) orbit_.pose = at;
    else {
      turn::keepIn(orbit_.pose, turn::outlineOf(lensAt(orbit_.pose), turnedTop()), turnedRect());
      if (orbit_.pose.panX != 0.0f || orbit_.pose.panY != 0.0f) moved_ = true;  // (something else of it is in the middle)
    }
    home_ = at;
  }
  lay();
  (void)read(PrintPicture::Look::None);
  if (picture_.texture() == 0 || picture_.columnTicks() <= 0.0) return there_ = false;

  putUp();
  across_ = {pane_.row0(), pane_.row1(), away_};

  const double ticks = window_.t1 - window_.t0;
  const auto per = std::max<int64_t>(1, static_cast<int64_t>(std::ceil(ticks / picture_.columnTicks() / (kTerrainSlots - 5))));
  if (per != per_ || picture_.columnTicks() != column_) {
    per_ = per, column_ = picture_.columnTicks();
    for (Slot& x : slots_) x = {};
    if (beside_ != nullptr)
      for (Slot& x : beside_->slots) x = {};
    (void)read(PrintPicture::Look::None);  // (they look back over other columns)
  }
  if (ease_.set(picture_.high(), per_, column_ / ticksPerSecond(now_))) allStale();
  readShape();
  readEq();
  if (motion_ != nullptr)
    if (const uint64_t stamp = motion_->stamp(); stamp != motionStamp_) {
      motionStamp_ = stamp;
      nowStale_ = true;
      const double each = column_ * static_cast<double>(per_), near = playing_ ? now_ - kReach * ticksPerSecond(now_) : window_.t0;
      Moves m;  // (only where they did something else than what is on the terrain)
      const auto change = [&](const Piece& p, std::array<Slot, kTerrainSlots>& slots) {
        if (p.to <= near || (playing_ && p.from > now_)) return;
        const double a = p.song(std::max(p.from, near)), b = p.song(playing_ ? std::min(p.to, now_ + kColumn) : p.to);
        for (Slot& x : slots)
          if (!x.stale && static_cast<double>(x.slice + 1) * each > a && static_cast<double>(x.slice) * each < b) (void)movesAt((static_cast<double>(x.slice) + 0.5) * each, m), x.stale = m.key() != x.moved;
      };
      for (const Piece& p : pieces_) change(p, slots_);
      if (beside_ != nullptr)
        for (const Piece& p : beside_->pieces) change(p, beside_->slots);
    }
  readNow(0.0f);
  placeNodes();

  const auto side = [&] {
    Around of;
    there_ = false;
    if ((flat_ ? under_ : over_) <= 0.0f || !layRows(of)) return;
    land_.lay(rows_, looks_, view_, across_, front_);
    if (!flat_ && stand_.there > 0.0f) plane_.lay(ctx_.doc()->timeline->sigMap, rows_, looks_, view_, stand_, tree()->scale());
    there_ = draw(of);
  };
  onLand(side);  // (first: it says how high the plane stands)
  if (beside_ != nullptr) {
    const bool other = !flat_;
    if (other) swapSides(), flat_ = true;
    side();
    if (other) swapSides(), flat_ = false;
  }
  return there_;
}

void TurnView::putUp() {
  stand_ = plane_.stand(away_, front_, kFlatPerDb, plane::deeperIn(turnedRect()));
  view_ = lensAt(orbit_.pose);
}

// The rows, from the back to the front: of each piece where it begins, a slice's middle each and where it ends; among them now.
bool TurnView::layRows(Around& out) {
  rows_.clear(), looks_.clear();
  if (pieces_.empty()) return false;
  const double ticks = window_.t1 - window_.t0;
  const double each = column_ * static_cast<double>(per_);
  const double a = pieces_.front().from, b = window_.t1;
  const double heard = playing_ && heard_ >= 0.0 ? std::min(heard_, now_) : playing_ ? printedTo_ >= 0.0 ? std::min(printedTo_, now_) : now_ : b;  // while playing nothing new is known after it
  wall_ = now_ >= a && now_ <= b;
  const float after = turn::smooth(after_), comes = turn::smooth(ahead_), behind = mix(1.0f, 0.18f, front_);
  const bool unseen = away_ >= 1.0f && after <= 0.0f && comes <= 0.0f;  // what lies after now
  // Turned and playing a slice is there once all of it is known, so that it is uploaded once; the wall stands before the next one. What
  // comes next is what an earlier pass has printed: whole slices too, up to the box' near edge.
  const bool whole = playing_ && away_ >= 1.0f;
  struct Known {
    int64_t first = 0, last = std::numeric_limits<int64_t>::max();
  };
  const auto known = [&](const Piece& p, bool later) {
    Known k;
    const auto from = [&](double box) { return static_cast<int64_t>(std::ceil(p.song(box) / each - 1e-9)); };
    const auto to = [&](double box) { return static_cast<int64_t>(std::floor(p.song(box) / each + 1e-9)) - 1; };
    if (std::isfinite(p.begins)) k.first = std::max<int64_t>(0, from(p.begins));  // (a slice over the seam has something in it that isn't played there)
    if (std::isfinite(p.ends)) k.last = to(p.ends);
    if (whole && later) k.first = std::max(k.first, from(std::max(now_, p.from))), k.last = std::min(k.last, to(p.to));
    if (whole && !later) k.last = std::min(k.last, to(heard));
    return k;
  };
  const auto first = [&](const Piece& p, double from) { return std::max<int64_t>(0, static_cast<int64_t>(std::floor(p.song(from) / each - 0.5))); };
  const auto last = [&](const Piece& p, double to) { return static_cast<int64_t>(std::floor(p.song(to) / each + 0.5)); };
  if (const size_t k = pieceAt(now_); k > 0 || (whole && !unseen)) newest_ = static_cast<int64_t>(std::floor(pieces_[k].song(now_) / each));
  else newest_ = std::numeric_limits<int64_t>::max();
  if (!flat_) sheets_.clear();
  for (const Piece& p : pieces_)
    p.left([&](double from, double to) {
      for (const bool later : {false, true}) {
        if (later ? !whole || unseen || to <= now_ : whole && from > now_) continue;
        const Known k = known(p, later);
        const int64_t a0 = std::max(first(p, from), k.first), a1 = std::min(last(p, to), k.last);
        slices(p, a0, a1);
        if (!flat_) sheets_.push_back({later ? std::max(from, now_) : from, whole && !later ? std::min(to, now_) : to, p.by, a0, a1, p.slices});
      }
    });

  // (from a whole number of the ring's lines on, so that a row's column is a small number)
  const double lines = picture_.lines();
  double base = 0.0;
  const TimeSigMap& sig = ctx_.doc()->timeline->sigMap;
  const double bar = static_cast<double>(ticksPerBar(sig.signatureAt(static_cast<Ticks>(pieces_.front().song(a)))));
  int64_t bars = 1, bar0 = 0;
  while (ticks / (bar * static_cast<double>(bars)) > 12.0) bars *= 2;
  const auto barAt = [&](double tick) {
    const auto at = static_cast<Ticks>(tick);
    const int64_t n = sig.ticksToBarBeat(at).bar;
    const Ticks t0 = sig.barToTicks(n), t1 = sig.barToTicks(n + 1);
    return static_cast<float>((static_cast<double>(n - bar0) + (tick - static_cast<double>(t0)) / static_cast<double>(t1 - t0)) / static_cast<double>(bars));
  };
  if (!flat_ && readPlane({window_.t0, window_.t1, now_, each, sheets_, bars})) putUp(), placeNodes();
  if (plane_.waits()) requestFrame();
  const float tNow = depthOf(now_);
  // The dark around a highlight: none while nothing of it is in the box; it comes and goes within 0.3 s of the song.
  float dark = 0.0f;
  bool ahead = false;  // it is (also) in what comes after now: that part is there to be looked at
  float lit = 0.0f;    // … how much, while it plays
  if (!shape_.empty()) {
    const auto in = [soft = 0.3 * ticksPerSecond(now_)](double far) { return turn::smooth(static_cast<float>(far / soft)); };
    for (const Piece& p : pieces_)
      for (const HighlightShape::Time& h : shape_.times()) {
        const double x0 = std::max(h.x0 - p.by, p.from), x1 = std::min(h.x1 - p.by, p.to);
        if (!(x1 > x0)) continue;
        dark = std::max(dark, std::min(in(now_ - x0), in(x1 - window_.t0)));
        if (unseen || !(x1 > now_)) continue;
        ahead = true;
        dark = std::max(dark, std::max(after, comes * in(window_.t1 - x0)) * (1.0f - front_));
        lit = std::max(lit, in(window_.t1 - x0) * in(x1 - now_));
      }
  }
  const float afterRise = ahead ? kAheadRise : kAfterRise, afterLight = ahead ? kAheadLight : kAfterLight;
  const Piece* of = nullptr;  // the last row's
  std::pair<float, float> played, coming;  // the picture's lines of the part the rows are in, up to what was heard and after now
  bool hole = false;          // nothing is left between it and the next: the floor is empty there
  const auto add = [&](const Piece& p, double tick, float slotA, float slotB, float share, bool later) {
    TerrainRow row;
    row.slotA = slotA, row.slotB = slotB, row.mix = share;
    row.T = depthOf(tick);
    if (!rows_.empty()) {
      const TerrainRow& r = rows_.back();
      row.refA = r.slotA, row.refB = r.slotB, row.refMix = r.mix;
      row.invDT = row.T - r.T > 1e-5f ? 1.0f / (row.T - r.T) : 0.0f;
    }
    // Older: darker, slowly at first; at the back it is all but gone. To come: thin, and at the box' near edge it is only just there.
    const float age = 0.5f * std::max(0.0f, tNow - row.T);
    const float next = comes * mix(kComingLight, kComingLit, lit) * turn::smooth((1.0f - row.T) / kComingIn) * mix(kComingNear, 1.0f, turn::smooth(1.5f * (row.T - tNow)));
    const float light = later ? std::max(after * afterLight, next) * (1.0f - front_) : behind * (1.0f - 0.9f * turn::smooth(age * 0.95f));
    TerrainRowLook look{static_cast<float>(p.song(tick) / column_ + static_cast<double>(p.columns) - base), later ? mix(1.0f, mix(kComingRise, afterRise, after), away_) : 1.0f,
                        mix(1.0f, light, away_), barAt(p.song(tick))};
    look.from = later ? coming.first : played.first, look.to = later ? coming.second : played.second;
    if (look.to > look.from) look.column = std::clamp(look.column, look.from + 0.5f, look.to - 0.5f);
    if (std::exchange(hole, false)) {
      of = &p;
      row.refA = row.slotA, row.refB = row.slotB, row.refMix = row.mix, row.invDT = 0.0f;
      rows_.push_back(row);
      looks_.push_back(look), looks_.back().rise = looks_.back().alpha = 0.0f;
    } else if (std::exchange(of, &p) != &p && !rows_.empty()) {  // over a seam the step from the one to the other has the colours of the one, not of all the song between them
      rows_.push_back(row);
      looks_.push_back(TerrainRowLook{looks_.back()}), looks_.back().rise = look.rise, looks_.back().alpha = look.alpha;
      row.refA = row.slotA, row.refB = row.slotB, row.refMix = row.mix, row.invDT = 0.0f;
    }
    rows_.push_back(row);
    looks_.push_back(look);
  };
  // At `tick`, between the middles of the two slices around it, those that are known.
  const auto between = [&](const Piece& p, double tick, bool later) {
    const Known k = known(p, later);
    if (k.last < k.first) {
      if (rows_.empty()) add(p, tick, static_cast<float>(kTerrainLiveSlot), static_cast<float>(kTerrainLiveSlot), 0.0f, later);
      return;
    }
    const double at = std::max(0.0, p.song(tick) / each - 0.5);
    const auto n = static_cast<int64_t>(at);
    const auto slot = [&](int64_t i) { return static_cast<float>(slotOf(p, std::clamp(i, k.first, k.last))); };
    add(p, tick, slot(n), slot(n + 1), static_cast<float>(at - static_cast<double>(n)), later);
  };
  const auto live = [&](const Piece& p) {
    if (rows_.empty()) between(p, p.from, false);
    add(p, now_, static_cast<float>(kTerrainLiveSlot), static_cast<float>(kTerrainLiveSlot), 0.0f, false);
    frontRow_ = static_cast<uint32_t>(rows_.size() - 1);
  };
  bool passed = !wall_;
  float seen = 0.0f;  // bars, all pieces together
  double left = 0.0;  // where the last row lies
  const auto rowsOf = [&](const Piece& p, double from, double to) {
    const bool end = &p == &pieces_.back();
    if (!rows_.empty() && from > left) {
      TerrainRow row = rows_.back();
      TerrainRowLook look = looks_.back();
      row.refA = row.slotA, row.refB = row.slotB, row.refMix = row.mix, row.invDT = 0.0f, look.rise = look.alpha = 0.0f;  // (flat: the hand finds no land there)
      rows_.push_back(row), looks_.push_back(look);
      hole = true;
    }
    left = to;
    base = std::floor((p.song(p.from) / column_ + static_cast<double>(p.columns)) / lines) * lines;
    // Nothing of what the song has beside this part, and up to now only what this pass has printed: behind that the ring has the pass before.
    // (But for that a line more at the ends of the box: Flat has it.)
    const auto line = [&](double box) { return p.song(box) / column_ + static_cast<double>(p.columns) - base; };
    const double l0 = std::floor(line(from) + 1e-6) - (!whole && from <= a ? 1.0 : 0.0), l1 = std::ceil(line(to) - 1e-6) + (!whole && to >= b ? 1.0 : 0.0);
    played = {static_cast<float>(l0), static_cast<float>(whole ? std::min(l1, std::ceil(line(heard) - 1e-6)) : l1)};
    coming = {static_cast<float>(whole ? std::max(l0, std::floor(line(now_) + 1e-6)) : l0), static_cast<float>(l1)};
    bar0 = sig.ticksToBarBeat(static_cast<Ticks>(p.song(p.from))).bar / plane::kMostApart * plane::kMostApart;  // (a line of the plane is where one is counted from, in each piece)
    if (!wall_ || now_ != from) between(p, from, now_ < from);
    const Known back = known(p, false), next = known(p, true);
    for (int64_t n = std::max(first(p, from), back.first), n1 = std::min(last(p, to), std::max(back.last, next.last)); n <= n1; ++n) {
      const double at = (static_cast<double>(n) + 0.5) * each - p.by;
      if (at <= from) continue;
      if (at >= to) break;
      if (!passed && at > now_) {
        live(p), passed = true;
        if (unseen) break;
        between(p, now_, true);
      }
      const bool later = passed && now_ < at && wall_;
      if (whole && (later ? n < next.first || n > next.last : n > back.last)) continue;
      add(p, at, static_cast<float>(slotOf(p, n)), static_cast<float>(slotOf(p, n)), 0.0f, later);
    }
    if (!passed && (end || now_ < to)) live(p), passed = true;
    if (!(unseen && wall_ && passed) && (!end || to - now_ > 1e-6 * ticks)) {
      if (wall_ && passed && now_ < to && rows_.size() == frontRow_ + 1) between(p, now_, true);
      between(p, to, now_ < to && (wall_ || now_ < a));
    }
    if (of == &p) seen += looks_.back().bar - barAt(p.song(from));
  };
  for (const Piece& p : pieces_) {
    if (unseen && passed && wall_) break;
    p.left([&](double from, double to) { rowsOf(p, from, to); });
  }
  if (!wall_) frontRow_ = static_cast<uint32_t>(rows_.size() - 1);
  out = {dark, comes, seen};
  return rows_.size() >= 2;
}

bool TurnView::draw(const Around& of) {
  const IRect r = rect();
  const Rect all = r.toRect();
  const float s = tree()->scale(), dark = of.dark, comes = of.comes, seen = of.seen;
  const bool lifted = !flat_ && stand_.there > 0.0f;
  TerrainView v;
  std::copy_n(view_.R, 9, v.R);
  std::copy_n(view_.len, 3, v.len);
  v.sx = view_.s, v.sy = view_.s, v.cx = view_.cx - all.x0, v.cy = view_.cy - all.y0, v.perspK = view_.perspK;
  v.floorDb = 0.0f, v.invRange = 1.0f, v.height = turn::kHeight;
  v.shading = 0.75f * away_ * (1.0f - front_), v.emissive = 1.0f;
  TerrainPicture pic;
  pic.texture = picture_.texture();
  pic.lines = static_cast<float>(picture_.lines()), pic.rows = static_cast<float>(kRows);
  pic.row0 = static_cast<float>(across_.row0), pic.row1 = static_cast<float>(across_.row1);
  pic.hz0 = dsp::SourceColumn::kFMin, pic.octaves = std::log2(dsp::SourceColumn::kFMax / dsp::SourceColumn::kFMin);
  pic.bend = across_.bend, pic.bendHz = static_cast<float>(panel::kAxisHz);
  const float lift = 1.0f + 0.3f * away_ * (1.0f - front_);  // (turned, the ground can be told from the room it stands in)
  pic.ground[0] = static_cast<float>(redOf(kGround)) / 255.0f * lift, pic.ground[1] = static_cast<float>(greenOf(kGround)) / 255.0f * lift;
  pic.ground[2] = static_cast<float>(blueOf(kGround)) / 255.0f * lift;
  pic.lift = 0.85f * away_ * (1.0f - 0.5f * front_);
  pic.thin = front_, pic.second = front_;
  pic.back = wall_ ? kBack * front_ : 0.0f;
  pic.risen = std::min(1.0f, 2.0f * away_) * (1.0f - front_);  // (sooner than it turns, or it goes dark on the way)
  pic.lit = kMaskDark * dark * away_;
  const bool bands = motion_ != nullptr && eq_;
  if (bands || picture_.marked()) {  // where dynamic bands work, in their colours; the marks, in theirs
    pic.tint = away_ * (1.0f - 0.4f * front_);
    for (uint32_t i = 0; i < kTerrainTints; ++i) {
      const Rgba c = i == kCutTint ? kMarkCut : i == kBoostTint ? kMarkBoost : panel::bandColour(i);
      pic.tints[i] = {static_cast<float>(redOf(c)) / 255.0f, static_cast<float>(greenOf(c)) / 255.0f, static_cast<float>(blueOf(c)) / 255.0f};
    }
  }
  // The marks themselves: the terrain draws them, so they lie on it, behind what stands before them, and cost nothing here. (An outline is
  // from above what the flat picture has. From the front there is no time for it to stand in.)
  if (const MarkLook look = picture_.marks().look; picture_.marked() || (bands && look != MarkLook::Outline)) {
    const auto tint = [](Rgba c) { return TerrainPicture::Tint{static_cast<float>(redOf(c)) / 255.0f, static_cast<float>(greenOf(c)) / 255.0f, static_cast<float>(blueOf(c)) / 255.0f}; };
    pic.field.veil = look != MarkLook::Outline;
    pic.field.alpha = (pic.field.veil ? away_ : mix(kMarkInk / 255.0f, 0.88f, away_)) * (1.0f - front_);
    pic.field.widthPx = mix(kMarkWidth, kMarkOnLand, away_) * s;
    pic.field.dash = std::max(1e-3f, mix(1.0f, kRopeDash, away_) * (kMarkDash + kMarkGap) * s / static_cast<float>(std::max(1, r.w)) * seen);
    pic.field.above = tint(kMarkBoost), pic.field.below = tint(kMarkCut);
  }
  pic.ruleAlpha = 0.08f * away_, pic.barAlpha = 0.17f * away_ * (1.0f - front_);
  pic.wallAlpha = wall_ ? mix(0.0f, mix(0.85f, 0.55f, front_), away_) : 0.0f;
  std::fill(std::begin(pic.rules), std::end(pic.rules), -1.0f);
  size_t rules = 0;
  frequencies(hzOfRow(across_.row0), hzOfRow(across_.row1), [&](double hz, int rank) {
    if (rank <= (across_.row1 - across_.row0 < 0.5 * kRows ? 2 : 1) && rules < kTerrainRules) pic.rules[rules++] = static_cast<float>(rowOfHz(hz));
  });
  pic.front = frontRow_;
  pic.through = playing_ && comes > 0.0f;  // (now is what is read: what comes next lies before it, not over it)

  curves_.clear();
  if (wall_ && away_ > 0.0f) {
    const float k = away_, clear = eq_ && facing() > kFacing ? 0.75f : 1.0f, fill = 0.42f * std::sqrt(std::min(1.0f, 6.0f / static_cast<float>(std::max<size_t>(curveOf_.size(), 1))));  // under the EQ's curve they step back a little
    const auto line = [&](uint32_t slot, float half, float glow, float under, Rgbf c, float alpha) {
      curves_.push_back({static_cast<float>(slot), half * s, glow, under, c.r, c.g, c.b, std::clamp(alpha * k, 0.0f, 1.0f)});
    };
    const std::span<const PrintPicture::Source> sources = pane_.sources();
    if (picture_.summed()) {
      if (!curveOf_.empty()) line(kTerrainLiveSlot + 1, 0.9f, 0.18f, 0.5f, Rgbf{1.0f, 1.0f, 1.0f}, clear), curves_.back().coat = TerrainCurve::kCells;
    } else for (size_t i = 0; i < curveOf_.size(); ++i) {
      if (curveOf_[i] >= sources.size()) continue;
      const PrintPicture::Source& x = sources[curveOf_[i]];
      line(kTerrainLiveSlot + 1 + static_cast<uint32_t>(i), 0.75f, 0.16f, fill, rgbOf(rampAt(x.colour, 0.75f)), clear * (x.dimmed ? 0.3f : 0.95f));
    }
    const Rgbf one = sources.size() == 1 ? rgbOf(rampAt(sources[0].colour, 0.9f)) : Rgbf{0.92f, 0.93f, 0.96f};
    if (sources.size() == 1) line(kTerrainLiveSlot, 0.9f, 0.2f, 0.45f, one, 1.0f);
    else if (const bool sum = picture_.summed(); !sum || !shape_.empty()) line(kTerrainLiveSlot, 0.6f, 0.0f, 0.0f, one, 0.3f * clear);  // (the sum's line is the outline)
    if (curves_.back().slot == static_cast<float>(kTerrainLiveSlot)) curves_.back().coat = TerrainCurve::kOwnLit;
    // What dynamic bands do now: a sheet in their colours from the level without them down (or up) to the one with them, as
    // strong as they work, its lower edge lit.
    if (pushed_) {
      const auto without = static_cast<float>(kTerrainLiveSlot + 1 + curveOf_.size());
      const Rgbf white{1.0f, 1.0f, 1.0f};
      line(kTerrainLiveSlot + 1 + static_cast<uint32_t>(curveOf_.size()), 0.8f, 0.0f, 0.95f, white, 1.0f);
      curves_.back().to = static_cast<float>(kTerrainLiveSlot), curves_.back().coat = without;
      line(kTerrainLiveSlot, 1.4f, 0.4f, 0.0f, white, 1.0f);
      curves_.back().coat = without;
    }
  }
  const TerrainSheet sheet = lifted ? plane_.sheet(stand_, terrain_->sheet(), stand_.there, s) : TerrainSheet{};
  return terrain_->render(static_cast<uint32_t>(r.w), static_cast<uint32_t>(r.h), rows_, v, pic, looks_, curves_, sheet, lifted ? plane_.ribs() : std::span<const TerrainRow>{});
}

// ---- frames ----------------------------------------------------------------------------------------------------------------

void TurnView::onFrame(double now) {
  const float dt = last_ > 0.0 ? static_cast<float>(std::clamp(now - last_, 0.0, 0.1)) : 0.0f;  // (the first after a rest: from here on)
  last_ = now;
  if (!on_) return;
  ++frames_;
  if (std::exchange(tells_, false) && pane_.onMapped) pane_.onMapped();
  const bool rests = rest(dt), turns = orbit_.tick(dt) || settle(dt) || rests;
  if (orbit_.pose == turn::kFlat && !orbit_.snapping() && !turning_) {
    last_ = 0.0;
    land();
    return;
  }
  lastMove(true);
  pane_.lastMove(true);
  const bool moves = readTime(dt);
  lay();
  // What was printed or edited meanwhile.
  if (playing_) {
    carry();
    hear();  // (first: what is printed from here on the picture need not have yet)
    const double reach = kReach * ticksPerSecond(now_);
    if (!pane_.look()) printed(PrintPicture::Look::Near, now_ - reach, now_ + kColumn);  // (what a hand paints is in this frame; box ticks: in a loop from bar 1 below 0, too)
    readNow(dt);
  } else {
    printed(PrintPicture::Look::All);
    if (moves && pane_.lift_.on()) pane_.printsChanged();  // (VS.12: something else of it is in view)
  }
  if (pointer_) aim(mods_), readPointer();
  const bool rises = plane_.tick(dt, held());
  if (turns || moves || playing_ || rises) changed();
  const bool more = turns || moves || playing_ || plane_.waits(), seen = more && onScreen(*this);
  if (seen) requestFrame();
  else last_ = 0.0, missed_ = more;
}

// ---- painting --------------------------------------------------------------------------------------------------------------

void TurnView::paint(PaintContext& ctx) {
  if (!on_ || rect().empty()) return;
  if (std::exchange(missed_, false)) requestFrame();
  pane_.catchUp();
  const Rect all = rect().toRect(), plot = pane_.plotRect().toRect();
  DrawList& dl = ctx.dl;
  const bool there = prepare(ctx.res.images);
  dl.pushClip(intersect(rect(), ctx.clip).toRect());
  const float veil = std::clamp(away_ / kVeil, 0.0f, 1.0f);
  dl.addRectFilled(all, withAlpha(kGround, static_cast<uint8_t>(std::lround(255.0f * veil))));
  dl.addRectFilled(plot, kGround);
  const float facingAll = std::clamp((front_ - 0.5f) * 2.0f, 0.0f, 1.0f);
  const Theme* th = ctx.res.theme;
  // Seen from the front: the display's grid, behind everything.
  const float unit = kEqSize * ctx.scale.factor;
  const float left = view_(-1.0f, 0.0f, 1.0f).x, wide = (view_(1.0f, 0.0f, 1.0f).x - left) / unit;
  FacePainter p(dl, {{left, 0.0f}, unit});
  p.setText(ctx.res.text);
  const auto yOfDb = [&](double db) { return place(1000.0, db).y / unit; };
  if (facingAll > 0.0f && th != nullptr) {
    const uint32_t from = dl.vtxCurrentIdx();
    panel::paintFreqRules(p, *th, wide, view_(0.0f, turn::kHeight, 1.0f).y / unit, view_(0.0f, -turn::kHeight, 1.0f).y / unit,
                          [&](double hz) { return (view_(across_.at(rowOfHz(hz)), 0.0f, 1.0f).x - left) / unit; });
    if (stands_) panel::paintDbRules(p, *th, wide, plane_.axis(), yOfDb);
    dl.fadeSince(from, facingAll);
    paintLevels(ctx, facingAll, false);
  }
  const auto strong = [](float k) { return static_cast<uint32_t>(std::lround(255.0f * k)); };
  if (beside_ == nullptr) {
    if (there) terrain_->draw(dl, all.x0, all.y0);
  } else {
    const auto draw = [&](bool flat) {
      if (flat_ == flat ? there_ : beside_->there) (flat_ == flat ? terrain_ : beside_->terrain)->draw(dl, all.x0, all.y0, strong(flat ? under_ : over_));
    };
    draw(true), draw(false);
  }
  if (away_ < kOver) {
    if (there) {  // (what the flat picture has over that one for its strokes: half as high as the land is, that is nowhere far from it)
      const double t0 = window_.t0, per = 2.0 / (window_.t1 - window_.t0);
      const double from = std::max(0.0, t0), px = pane_.devicePxPerTick();  // (so near to Flat the box has the flat picture's span, in one piece)
      picture_.drawStrokes(dl, {from, px, 0.0f, static_cast<float>(std::max(1.0, (window_.t1 - from) * px))}, across_.row0, across_.row1, 1.0f - turn::smooth(away_ / kOver),
                           [&](double tick, double row) { return view_(across_.at(row), 0.0f, static_cast<float>((tick - t0) * per - 1.0)); });
    }
    const uint32_t from = dl.vtxCurrentIdx();
    pane_.paintMarks(ctx);
    dl.fadeSince(from, 1.0f - away_ / kOver);
  }
  if (there) paintTool(ctx, turn::smooth(away_ / kOver));
  if (th != nullptr && there) {
    paintLabels(ctx, std::clamp((away_ - kVeil) / 0.5f, 0.0f, 1.0f));
    const auto front = [&](float strong) {
      const float stands = wall_ ? std::clamp((facing() - 0.15f) / 0.25f, 0.0f, 1.0f) * away_ * strong : 0.0f;
      if (stands > 0.0f) paintEq(ctx, stands);
      if (wall_ && eq_) plane_.paintRange(ctx, view_, stand_, static_cast<float>(2.0 * (now_ - window_.t0) / (window_.t1 - window_.t0) - 1.0), stands * stand_.there * over_);
    };
    const bool alone = beside_ != nullptr && *apart_;  // (now is in the land's box only)
    if (over_ > 0.0f)
      onLand([&] {
        plane_.paintPlumbs(ctx, view_, across_, land_, stand_, stand_.there * over_);
        if (alone) front(over_);
      });
    if (!alone) front(1.0f);
    if (facingAll > 0.0f && stands_) {
      const uint32_t from = dl.vtxCurrentIdx();
      panel::paintDbLabels(p, *th, wide, plane_.axis(), [&](double db) { return yOfDb(db) - (std::fabs(db) < 1e-9 ? 5.0f : 0.0f); });  // (the EQ's line lies on that one)
      dl.fadeSince(from, facingAll);
    }
    paintLevels(ctx, facingAll, true);
  }
  pane_.paintLift(ctx, rect());
  if (port_.prints().bytes() != 0) pane_.paintHint(ctx, rect());  // (nothing played at all: the floor alone)
  if (pointer_ && !pointed_.empty() && ctx.res.text != nullptr && ctx.res.uiFonts != nullptr)
    paintPointerBox(ctx, pointerBox(*ctx.res.text, *ctx.res.uiFonts, ctx.scale, pointed_, *pointer_, rect(), ringBy_), pointed_);
  if (there) tellPlace();
  dl.popClip();
}

Vec2 TurnView::placeOfLevel(double hz, double db) const noexcept {
  const double row = rowOfHz(hz);
  const auto r = static_cast<uint32_t>(std::clamp(row, 0.0, static_cast<double>(kRows - 1)));
  const float h = picture_.high().heightOf(r, static_cast<float>(db + pane_.liftDb()));
  return view_(across_.at(row), turn::kHeight * (2.0f * h - 1.0f), 1.0f);
}

// Seen from the front: how loud the sound is, a few faint lines behind it with their dB at the left. A line is one level as it is drawn at each
// frequency, so with a tilt it falls or rises; the EQ's own scale is the grid with its numbers at the right. Where they lie closer together (VS.51:
// under the knee) they are named at the right, too, or a strip of quiet highs would look much louder than it is.
void TurnView::paintLevels(PaintContext& ctx, float alpha, bool names) {
  TextSystem* ts = ctx.res.text;
  if (alpha <= 0.0f || (names && (ts == nullptr || ctx.res.uiFonts == nullptr))) return;
  const float s = ctx.scale.factor, top = view_(0.0f, turn::kHeight, 1.0f).y, foot = view_(0.0f, -turn::kHeight, 1.0f).y;
  constexpr int kParts = 32, kRight = kParts - 3;  // (beside the EQ's numbers)
  FacePainter p(ctx.dl, {{0.0f, 0.0f}, 1.0f});
  float over = -1e9f;  // (the last name there, from above)
  for (const double db : kLevels) {
    const auto at = [&](int k) { return placeOfLevel(hzOfRow(mix(static_cast<float>(across_.row0), static_cast<float>(across_.row1), static_cast<float>(k) / kParts)), db); };
    Vec2 a = at(0);
    if (names) {
      // (At the left end; where the line begins at the ground, as soon as it has come up. At the pane's own foot
      // the frequencies stand, when the floor's is below it.)
      const float lowest = std::min(foot - 6.0f * s, static_cast<float>(rect().bottom()) - 14.0f * s);
      int k = 0;
      while (a.y > lowest && k < kParts) a = at(++k);
      char text[16];
      const std::string_view name(text, static_cast<size_t>(std::max(0, std::snprintf(text, sizeof text, "\xE2\x88\x92%.0f dB", -db))));
      const auto say = [&](float x, float y) {
        ts->draw(ctx.dl, ctx.res.uiFonts->small, {std::round(x), std::round(y - 3.0f * s)}, name, rgba(198, 202, 212, static_cast<uint8_t>(std::lround(110.0f * alpha))));
      };
      if (a.y >= top + 8.0f * s && a.y <= lowest) say(a.x + 4.0f * s, a.y);
      const auto r = static_cast<uint32_t>(std::clamp(mix(static_cast<float>(across_.row0), static_cast<float>(across_.row1), static_cast<float>(kRight) / kParts), 0.0f, static_cast<float>(kRows - 1)));
      const Vec2 b = at(kRight);
      if (static_cast<float>(db + pane_.liftDb()) < picture_.high().knee[r] && b.y >= std::max(top + 8.0f * s, over + 11.0f * s) && b.y <= lowest)
        say(b.x - 0.5f * static_cast<float>(ts->measure(ctx.res.uiFonts->small, name)), over = b.y);
      continue;
    }
    for (int k = 1; k <= kParts; ++k) {
      const Vec2 b = at(k);
      if (std::max(a.y, b.y) < foot && std::min(a.y, b.y) > top) p.line(a, b, 1.0f * s, rgba(198, 202, 212, static_cast<uint8_t>(std::lround(26.0f * alpha))));
      a = b;
    }
  }
}

// The names of the frequencies along the front edge of the floor, the bars' along the side that is seen.
void TurnView::paintLabels(PaintContext& ctx, float alpha) {
  numbers_.clear();
  TextSystem* ts = ctx.res.text;
  if (ts == nullptr || ctx.res.uiFonts == nullptr || alpha <= 0.0f) return;
  const FontId font = ctx.res.uiFonts->small;
  const auto size = static_cast<float>(ts->metrics(font).pixelSize), cap = std::round(0.727f * size), gap = std::round(static_cast<float>(ctx.scale.px(6.0f)));
  const float left = static_cast<float>(rect().x) + 2.0f, right = static_cast<float>(rect().right()) - 2.0f, foot = static_cast<float>(rect().bottom()) - 1.0f;
  // Its cap height's middle at `at`; align 0 … 1: how much of it lies left of there. `ground`: how dark it is under it (over the land).
  const auto say = [&](Vec2 at, float align, std::string_view s, float a, float room, float ground = 0.0f) {
    const float w = static_cast<float>(ts->measure(font, s));
    const Rect box{std::round(at.x - align * w), std::round(at.y - 0.5f * cap), std::round(at.x - align * w) + w, std::round(at.y + 0.5f * cap)};
    if (numbers_.size() == 64 || a <= 0.0f || box.x0 < left || box.x1 > right || box.y1 > foot) return;
    for (const Number& t : numbers_)
      if (box.x0 < t.box.x1 + room && box.x1 > t.box.x0 - room && box.y0 < t.box.y1 + 0.4f * room && box.y1 > t.box.y0 - 0.4f * room) return;
    a = std::min(a, 1.0f);
    numbers_.push_back({box, a, std::string(s)});
    if (const float by = 0.5f * gap; ground > 0.0f) ctx.dl.addRoundedRectFilled({box.x0 - by, box.y0 - by, box.x1 + by, box.y1 + by}, by, mulAlpha(kGround, 0.6f * a * ground));
    ts->draw(ctx.dl, font, {box.x0, box.y1}, s, rgba(198, 202, 212, static_cast<uint8_t>(std::lround(200.0f * a))));
  };
  const float across = std::clamp(4.0f * std::fabs(view_.R[0]), 0.0f, 1.0f), along = std::clamp(6.0f * std::fabs(view_.R[2]) - 0.6f, 0.0f, 1.0f);
  char buf[kRulerLabelMaxChars];
  // The frequencies stand off their edge of the floor, on the side away from the land: under it, or beside it where it goes steeply up.
  const Vec2 low = view_(-1.0f, -turn::kHeight, 1.0f), high = view_(1.0f, -turn::kHeight, 1.0f);
  const float length = std::max(std::hypot(high.x - low.x, high.y - low.y), 1.0f);
  const Vec2 off{(low.y - high.y) / length, (high.x - low.x) / length};
  bool any = false;  // … that stand elsewhere
  const auto hertz = [&](bool elsewhere) {
    frequencies(hzOfRow(across_.row0), hzOfRow(across_.row1), [&](double hz, int rank) {
      if (rank > 4) return;
      const float F = across_.at(rowOfHz(hz));
      const Vec2 edge = view_(F, -turn::kHeight, 1.0f), rear = view_(F, -turn::kHeight, -1.0f), way{rear.x - edge.x, rear.y - edge.y};
      const std::string_view name{buf, formatHz(hz, buf)};
      const float w = static_cast<float>(ts->measure(font, name)), away = gap + 0.5f * (std::fabs(off.x) * w + std::fabs(off.y) * cap);
      Vec2 at{edge.x + off.x * away, edge.y + off.y * away};
      // Where the edge is not in the pane any more it goes back along its own line of the floor, no further than it has to. From the front that line
      // is a point: there it stays at the pane's foot, over its frequency.
      const float x0 = left + 0.5f * w + 1.0f, x1 = right - 0.5f * w - 1.0f, y1 = foot - 0.5f * cap - 1.0f;
      float back = 0.0f;  // 0 … 1: of the way
      if (at.y > y1 && way.y < 0.0f) back = std::max(back, std::min((y1 - at.y) / way.y, 1.0f));
      if (at.x < x0 && way.x > 0.0f) back = std::max(back, std::min((x0 - at.x) / way.x, 1.0f));
      if (at.x > x1 && way.x < 0.0f) back = std::max(back, std::min((x1 - at.x) / way.x, 1.0f));
      at = {at.x + back * way.x, at.y + back * way.y};
      const float under = std::max(0.0f, at.y - y1);
      const float moved = std::min((back * std::hypot(way.x, way.y) + under) / size, 1.0f);
      any = any || moved > 0.0f;
      if ((moved > 0.0f) != elsewhere) return;
      at.y -= under + 0.5f * gap * moved;
      say(at, 0.5f, name, alpha * across * mix(1.0f, front_, std::min(under / (2.0f * size), 1.0f)), (rank < 2 ? 1.0f : 1.8f) * size, moved);
    });
  };
  hertz(false);
  // (the side F = −1 is the near one while T points to the right)
  const float side = view_.R[2] >= 0.0f ? -1.0f : 1.0f;
  const TimeSigMap& sig = ctx_.doc()->timeline->sigMap;
  if (pieces_.empty()) {
    if (any) hertz(true);
    return;
  }
  const double ticks = window_.t1 - window_.t0;
  const double bar = static_cast<double>(ticksPerBar(sig.signatureAt(static_cast<Ticks>(pieces_.front().song(pieces_.front().from)))));
  int64_t bars = 1;
  while (ticks / (bar * static_cast<double>(bars)) > 12.0) bars *= 2;
  // On the way (Side) the numbers of what is in both stay, those of the flat picture go while the land comes over it, and then the land's
  // come: two in one place are none that can be read.
  const auto both = [&](double box) { return box >= both_.from && box < both_.to; };
  const auto put = [&](const Piece& p, const Window& in, bool flat, double tick, std::string_view name, float light) {
    if (tick < p.song(p.from) || (tick - p.by >= p.gone0 && tick - p.by < p.gone1) || (flat && both(tick))) return;
    const float strong = beside_ == nullptr || (!flat && both(tick - p.by)) ? 1.0f : 1.0f - (flat ? over_ : under_);
    const auto t = static_cast<float>(2.0 * (tick - p.by - in.t0) / (in.t1 - in.t0) - 1.0);
    const Vec2 at = view_(side, -turn::kHeight, t);
    say({at.x + side * gap, at.y + 0.5f * gap}, side < 0.0f ? 1.0f : 0.0f, name, light * strong * alpha * along * (0.8f + 0.2f * t), 0.6f * size);
  };
  const auto number = [&](const Piece& p, bool last, const Window& in, bool flat, bool beats) {
    const double a = p.song(p.from), b = p.song(p.to);
    const auto over = [&](double tick) { return tick > b || (tick == b && !last); };  // (at a seam: where the song goes on)
    for (int64_t k = sig.ticksToBarBeat(static_cast<Ticks>(a)).bar / bars * bars;; k += bars) {
      const auto tick = static_cast<double>(sig.barToTicks(k));
      if (over(tick)) break;
      if (!beats) {
        put(p, in, flat, tick, {buf, static_cast<size_t>(std::max(0, std::snprintf(buf, sizeof buf, "%lld", static_cast<long long>(k + 1))))}, 1.0f);
        continue;
      }
      const int64_t n = sig.signatureAtBar(k).numerator;
      int64_t each = 1;
      while (n > 16 * each) each *= 2;
      for (int64_t i = each; i < n; i += each) {
        const auto at = static_cast<double>(sig.barBeatToTicks({k, i, 0}));
        if (over(at)) break;
        put(p, in, flat, at, {buf, static_cast<size_t>(std::max(0, std::snprintf(buf, sizeof buf, "%lld.%lld", static_cast<long long>(k + 1), static_cast<long long>(i + 1))))}, 0.6f);
      }
    }
  };
  const auto numbers = [&](const std::vector<Piece>& all, const Window& in, bool flat, bool beats) {
    for (const Piece& p : all) number(p, &p == &all.back(), in, flat, beats);
  };
  // What stands at its own place first, then the frequencies that do not; the beats, where a few bars are all there is, give way to all of them.
  for (const bool beats : {false, true}) {
    if (beats && ticks > 3.0 * bar) break;
    numbers(flat_ ? beside_->pieces : pieces_, flat_ ? beside_->window : window_, false, beats);
    if (beside_ != nullptr) numbers(flat_ ? pieces_ : beside_->pieces, flat_ ? window_ : beside_->window, true, beats);
    if (!beats && any) hertz(true);
  }
}

void TurnView::paintEq(PaintContext& ctx, float alpha) {
  if (!stands_ || hz_.size() != kCurvePoints) return;
  const Theme& th = *ctx.res.theme;
  const float unit = kEqSize * ctx.scale.factor;
  FacePainter p(ctx.dl, {{0.0f, 0.0f}, unit});
  p.setText(ctx.res.text);
  const auto tNow = static_cast<float>(std::clamp(2.0 * (now_ - window_.t0) / (window_.t1 - window_.t0) - 1.0, -1.0, 1.0));
  const uint32_t from = ctx.dl.vtxCurrentIdx();
  // Its points in the front edge, and those of 0 dB under them.
  if (curveF_.empty() || !(curveIn_ == across_)) {
    curveIn_ = across_, curveF_.resize(kCurvePoints);
    for (uint32_t k = 0; k < kCurvePoints; ++k) curveF_[k] = across_.at(curveRow_[k]);
  }
  const std::span<const float> F = curveF_;
  // (VS.26: only the points that a line and its fill need, some 80 of 512, once for the fills and the lines that are made of them, in every frame.)
  const auto put = [&](std::span<const float> db, uint32_t a, uint32_t b) {
    dev_.resize(b - a);
    for (uint32_t k = a; k < b; ++k) dev_[k - a] = view_(F[k], heightOfDb(static_cast<double>(db[k])), tNow);
    panel::thinCurve(dev_, db.subspan(a, b - a), pts_);
    base_.resize(pts_.size()), dbs_.resize(pts_.size());
    uint32_t k = a;
    for (size_t i = 0; i < pts_.size(); ++i, ++k) {
      Vec2& at = pts_[i];
      while (k + 1 < b && (dev_[k - a].x != at.x || dev_[k - a].y != at.y)) ++k;
      const Vec2 zero = view_(F[k], stand_.at, tNow);
      at = {at.x / unit, at.y / unit}, base_[i] = {zero.x / unit, zero.y / unit}, dbs_[i] = db[k];
    }
  };
  const Rgba m = th.device.response;
  paintEnds(ctx);
  // In between, two posts: they say that it stands in the front edge, and how high 0 dB is over the ground.
  if (eq_ && front_ < 1.0f)
    for (const float f : {-1.0f, 1.0f}) {
      const Vec2 foot = view_(f, -turn::kHeight, tNow), top = view_(f, stand_.at, tNow);
      p.line({foot.x / unit, foot.y / unit}, {top.x / unit, top.y / unit}, 0.8f, withAlpha(m, static_cast<uint8_t>(std::lround(80.0f * (1.0f - front_)))));
    }
  if (!eq_) {  // none yet: from the front, where 0 dB is and how one is made
    if (front_ <= 0.0f) return;
    total_.assign(kCurvePoints, 0.0f);
    put(total_, 0, kCurvePoints);
    p.polyline(base_, 0.9f, withAlpha(m, 110));
    if (ctx.res.text != nullptr && ctx.res.uiFonts != nullptr) {
      const Rect all = rect().toRect();  // (where a band's numbers are otherwise)
      ctx.res.text->draw(ctx.dl, ctx.res.uiFonts->small, {std::round(all.x0 + 12.0f * ctx.scale.factor), std::round(all.y0 + 16.0f * ctx.scale.factor)},
                         "Double-click for an EQ band", withAlpha(m, 200));
    }
    ctx.dl.fadeSince(from, alpha * front_);
    return;
  }
  // Dark under it: it stands clear of whatever the sources do there.
  put(total_, 0, kCurvePoints);
  const Vec2 ends[2] = {base_.front(), base_.back()};  // (straight in the box, so in the picture)
  p.polyline(ends, 0.8f, withAlpha(m, 70));
  fillBetween(p, pts_, base_, mulAlpha(kGround, 0.34f), mulAlpha(kGround, 0.10f), dev_, cols_, idx_);
  const doc::DeviceId selected = editable() ? edited_.lines->selected() : doc::DeviceId{};
  if (!totalFull_.empty()) {  // with every dynamic band at its Gain, faint; over it as it is now
    put(totalFull_, 0, kCurvePoints);
    p.polyline(pts_, 2.6f, mulAlpha(kGround, 0.35f));
    p.polyline(pts_, 1.0f, mulAlpha(m, 0.5f));
  }
  // Each band by itself. Where more than kEach do something at once they step back, or their lines are a tangle; but for those the hand is at, which
  // are drawn over the others.
  size_t there = 0;
  for (uint32_t i = 0, a = 0, b = 0; i < eq_->bands.size(); ++i) there += eq_->bands[i].active && panel::bandSpan(bandDb_[i], a, b) ? 1u : 0u;
  const float many = std::min(1.0f, kEach / static_cast<float>(std::max<size_t>(there, 1))), lines = std::max(0.35f, std::sqrt(many));
  if (eq_->active && (eq_->bands.size() > 1 || !totalFull_.empty()))
    for (uint32_t k = 0; k < 2 * eq_->bands.size(); ++k) {
      const auto i = static_cast<uint32_t>(k % eq_->bands.size());
      const doc::DeviceId id = eq_->bands[i].id;
      uint32_t a = 0, b = 0;
      const bool sel = id == selected, at = sel || id == hover_ || id == dragged_;
      if (at != (k >= eq_->bands.size())) continue;
      const float line = at ? 1.0f : lines, fill = at ? 1.0f : many;
      const Rgba c = panel::bandColour(i);
      if (eq_->bands[i].active && panel::bandSpan(bandFull_[i], a, b)) {  // (none of a band that does not answer to the sound)
        put(bandFull_[i], a, b);
        panel::paintBandLine(p, pts_, dbs_, mulAlpha(c, 0.55f * line), sel, dev_, cols_);
      }
      if (!eq_->bands[i].active || !panel::bandSpan(bandDb_[i], a, b)) continue;
      put(bandDb_[i], a, b);
      fillBetween(p, pts_, base_, mulAlpha(c, fill * panel::bandFill(sel)), mulAlpha(c, fill * panel::kBandFill0), dev_, cols_, idx_);
      panel::paintBandLine(p, pts_, dbs_, mulAlpha(c, line), sel, dev_, cols_);
    }
  put(total_, 0, kCurvePoints);
  fillBetween(p, pts_, base_, mulAlpha(m, panel::kTotalFill), mulAlpha(m, panel::kTotalFill0), dev_, cols_, idx_);
  p.polyline(pts_, 4.4f, mulAlpha(kGround, 0.55f));
  panel::paintTotalLine(p, pts_, eq_->active ? m : th.device.bandOff, true);
  for (const Node& n : nodes_) {
    const Vec2 c{n.at.x / unit, n.at.y / unit};
    const Rgba col = n.off ? th.device.bandOff : n.colour;
    const bool sel = n.band == selected, hot = n.band == hover_ || n.band == dragged_;
    p.disc(c, 8.6f, mulAlpha(kGround, 0.5f));
    if (!n.off) panel::paintNodeGlow(p, c, col, sel || hot);
    panel::paintNode(p, th, c, col, n.number, n.off, sel, hot);
  }
  // The band that is held, pointed at or selected, in words, where the display has them.
  const doc::PaintBand* const pulled = pulls() ? edited_.lines->filterAt(*edited_.lines->pulling()) : nullptr;
  const doc::DeviceId about = dragged_.valid() ? dragged_ : pulled != nullptr ? pulled->id : hover_.valid() ? hover_ : selected;
  for (const Node& n : nodes_)
    if (n.band == about) {
      const doc::PaintBand& b = *band(about);
      const Rect all = rect().toRect();
      panel::paintBandText(p, th, {(all.x0 + ctx.scale.factor * 12.0f) / unit, (all.y0 + ctx.scale.factor * 12.0f) / unit},
                           {b.frequency.at(now_), b.gain.at(now_), n.gains, true, n.off, panel::fmt("%.2f", b.q.at(now_)), b.type, doc::bandTypeHasStages(b.type) ? b.stages : 1u,
                            b.dynamic ? panel::bandNow(static_cast<double>(bandNow_[n.number - 1])) : std::string()},
                           n.off ? th.device.bandOff : n.colour);
    }
  ctx.dl.fadeSince(from, alpha);
}

// ---- the pointer -----------------------------------------------------------------------------------------------------------

std::optional<PointedAt> TurnView::pointedAt() const {
  if (edge_) return edge_;
  if (!hand_ || mode_ == TurnMode::Front || hover_.valid() || pullsAt_) return std::nullopt;
  return pane_.pointedAt(*hand_, landMap(hand_->x));
}

void TurnView::offer(Vec2 at) {
  if (pane_.tool() != nullptr || !pane_.onMenu) return;
  if (!on_) return pane_.onMenu(at, pane_.pointedAt(at, pane_.plotMap()));
  readPointer();
  if (const std::optional<PointedAt> what = pointedAt()) pane_.onMenu(at, *what);
}

// Over the front edge: which frequency, who is loudest there now, how loud. With a paint tool in 3D: the same of the place on the land
// where it would act, and when that is, as in Flat; while it paints, what it has painted there (PlotTool::tells). Under the EQ's plane most of the
// land is seen through the raised front edge (VS.25): there the edge is its curve, and the rest is the land.
void TurnView::readPointer() {
  std::vector<PointerLine> lines;
  ringBy_ = {};
  if (pointer_ && hand_ && pane_.holder_ != nullptr)
    if (const PlotMap m = landMap(hand_->x); const std::optional<float> reach = pane_.holder_->tells(m)) {
      PrintPane::said(*pane_.holder_, *hand_, m, lines);
      ringBy_ = reachAt(*hand_, *reach);
    }
  edge_.reset();
  float F = 0.0f, H = 0.0f;
  const bool free = pointer_ && !turning_ && !pullsAt_ && pane_.holder_ == nullptr;
  if (pullsAt_ && editable() && !turning_) {
    const doc::PaintBand* const there = edited_.lines->filterAt(*pullsAt_);
    lines.push_back({there != nullptr ? EqLines::filterText(*there) : EqLines::nameOf(*pullsAt_), 0, rgba(255, 255, 255, 235), {}});
  }
  const auto tNow = static_cast<float>(2.0 * (now_ - window_.t0) / (window_.t1 - window_.t0) - 1.0);
  const bool edge = free && !dragged_.valid() && !hover_.valid() && wall_ && facing() >= kFacing && turn::onPlane(view_, *pointer_, tNow, F, H) && std::fabs(F) <= 1.0f &&
                    H >= -turn::kHeight && H <= stand_.top &&
                    (H <= turn::kHeight || !hand_ || onCurve(view_, stand_, curveRow_, total_, across_.rowOf(F), F, H, tNow, kNearEdge * tree()->scale()));
  if (free && hand_ && mode_ != TurnMode::Front && (pane_.tool() != nullptr || !edge)) {
    if (!hover_.valid()) (void)pane_.tell(*hand_, landMap(hand_->x), lines);
  } else if (edge) {
    const double row = across_.rowOf(F);
    const float hz = static_cast<float>(hzOfRow(row));
    const std::span<const PrintPicture::Source> sources = pane_.sources();
    const auto r = static_cast<size_t>(std::clamp(row, 0.0, static_cast<double>(kRows - 1)));
    std::pair<float, size_t> first{0.0f, 0}, second{0.0f, 0};
    const bool summed = picture_.summed(), sounds = held_[r] > kLeastHigh;
    for (size_t i = 0; i < sources.size() && (i + 1) * kRows <= heldEach_.size(); ++i) {
      const float h = heldEach_[i * kRows + r];
      if (!summed && h <= kLeastHigh) continue;
      if (h > first.first) second = std::exchange(first, {h, i});
      else if (h > second.first) second = {h, i};
    }
    const auto dbOf = [&](float h) { return picture_.high().levelDb(static_cast<uint32_t>(r), h) - static_cast<float>(pane_.liftDb()); };  // (as loud as it is)
    const auto tell = [&](const std::pair<float, size_t>& x, Rgba ink) {
      PointerLine l;
      const PrintPicture::Source& src = sources[x.second];
      l.text = pane_.nameOf(src.number);
      l.swatch = packed(rgbOf(rampAt(src.colour, static_cast<float>(row) / static_cast<float>(kRows))));
      l.ink = ink;
      char buf[24];
      std::snprintf(buf, sizeof buf, "\xE2\x88\x92%.0f dB", static_cast<double>(std::fabs(dbOf(x.first))));
      if (!summed) l.value = buf;
      lines.push_back(std::move(l));
    };
    if (summed) {
      if (!sounds) first.first = second.first = 0.0f;
      else {
        char buf[24];
        std::snprintf(buf, sizeof buf, "\xE2\x88\x92%.0f dB", static_cast<double>(std::fabs(dbOf(held_[r]))));
        lines.push_back({"Sum", 0, rgba(255, 255, 255, 235), buf});
      }
      if (second.first < 0.1f) second.first = 0.0f;  // (a tenth of the colour)
    }
    const auto tellOther = [&] {
      if (sounds && other_[r] >= 0.1f) lines.push_back({kOtherName, packed(blended({}, {})), rgba(255, 255, 255, 235), {}});
    };
    const bool mostly = summed && other_[r] > first.first;
    if (mostly) tellOther();
    if (mostly && first.first < 0.1f) first.first = 0.0f;
    if (first.first > 0.0f) tell(first, rgba(255, 255, 255, 235));
    if (second.first > 0.0f && (summed || dbOf(first.first) - dbOf(second.first) <= PrintPane::kRunnerDb)) tell(second, rgba(255, 255, 255, 190));
    if (summed && !mostly) tellOther();
    if (const PlotTool* t = pane_.tool(); t != nullptr && hand_) {  // (what is painted there, at this moment)
      PrintPane::said(*t, *hand_, landMap(hand_->x), lines);
    }
    edge_ = PointedAt{first.first > 0.0f ? std::optional(sources[first.second].number) : std::nullopt, sounds && mostly, static_cast<double>(hz),
                      now_ - static_cast<double>(picture_.earlier(now_, kColumn)) * kColumn};
    char freq[24], note[24], text[64];
    stereo::hzText(hz, freq, sizeof freq);
    stereo::noteText(hz, note, sizeof note);
    std::snprintf(text, sizeof text, "%s   %s", freq, note);
    lines.push_back({text, 0, rgba(255, 255, 255, lines.empty() ? 210 : 165), {}});
  }
  if (lines != pointed_) pointed_ = std::move(lines), changed();
  else if (!pointed_.empty()) changed();
}

Vec2 TurnView::reachAt(Vec2 at, float px) const {
  const PlotMap m = landMap();
  const auto land = [&](float x, float y) { return Vec2{across_.at(m.rowAt(y)), 2.0f * (x - static_cast<float>(m.rect.x)) / static_cast<float>(std::max(1, m.rect.w)) - 1.0f}; };
  const Vec2 here = land(at.x, at.y);
  const float H = land_.cloth(here.x, here.y);
  const auto seen = [&](float x, float y) {
    const Vec2 p = land(x, y);
    return view_(p.x, H, p.y);
  };
  // (Two radii of it at right angles are seen as those of an ellipse.)
  const Vec2 a = seen(at.x - px, at.y), b = seen(at.x + px, at.y), c = seen(at.x, at.y - px), d = seen(at.x, at.y + px);
  return {0.5f * std::hypot(b.x - a.x, d.x - c.x), 0.5f * std::hypot(b.y - a.y, d.y - c.y)};
}

bool TurnView::onPointer(const PointerEvent& e) {
  UiTree* t = tree();
  if (!on_ || t == nullptr) return false;
  const float s = t->scale();
  const Node* n = e.type == PointerType::Up ? nullptr : nodeAt(e.pos);
  if (e.type != PointerType::Wheel) pointer_ = e.pos;
  mods_ = e.mods;
  const bool holds = pane_.holder_ != nullptr || pane_.over_;  // a tool has the press
  const std::optional<EqLines::End> end = n != nullptr || holds || armed_ || dragged_.valid() ? std::nullopt : pulls() ? pullsAt_ : endAt(e.pos);
  switch (e.type) {
    case PointerType::Down: {
      if (dragged_.valid() || pulls() || armed_ || holds) return true;  // (another button)
      wheelKey_ = 0, aside_ = 0.0f;
      pane_.wheeledAt_.reset();
      t->setFocus(&pane_);
      if (e.button == PointerButton::Right) {
        armed_ = true, armedBy_ = e.button, press_ = e.pos;  // (a click or the beginning of a turn: Move and Up tell)
        return true;
      }
      if (e.button == PointerButton::Middle && e.clickCount == 2) {
        setMode(mode_ == TurnMode::Front ? TurnMode::Front : TurnMode::Turned);
        return true;
      }
      if (e.button != PointerButton::Left) return false;
      if (n != nullptr) {
        const doc::PaintBand& b = *band(n->band);
        edited_.lines->select(b.id);
        if (e.clickCount >= 2) {
          doc::ops::PaintBandEdit zero;
          zero.band = b.id, zero.gainDb = 0.0;
          if (n->gains) (void)edited_.lines->edit(zero, "Reset Band Gain");
        } else {
          (void)moves_.last();
          dragged_ = b.id, resting_ = true, dragPress_ = e.pos, dragFrom_ = dragAt_ = n->at;
          dragWay_.press(e.pos), dragQ_.press(e.pos, b.q.positionAt(now_));
        }
        pointed_.clear();
        changed();
        return true;
      }
      if (end && edited_.lines->pull(*end)) {
        (void)moves_.last();
        pullsAt_ = end, endLeft_ = false, resting_ = true, dragPress_ = e.pos;
        changed();
        return true;
      }
      if (e.clickCount >= 2 && facing() >= kFacing && stands_ && editable() && pane_.tool() == nullptr && addAt(e.pos)) return true;
      if (give(e)) return true;
      if (hand() != nullptr && orbit_.snapping()) return true;  // (pressed Flat and at once began to paint: that turn is not to be stopped)
      if (edited_.lines != nullptr && edited_.lines->selected().valid()) edited_.lines->select({}), changed();
      armed_ = true, armedBy_ = e.button, press_ = e.pos;
      return true;
    }
    case PointerType::Move:
      if (dragged_.valid()) {
        wake();
        if (!moves_.keep(e)) dragNode(e);
        return true;
      }
      if (pulls()) {
        wake();
        if (!moves_.keep(e)) pullTo(e);
        return true;
      }
      if (holds) return give(e), true;
      if (armed_) {
        dragged(e, false);
        return true;
      }
      if (const doc::DeviceId id = n != nullptr ? n->band : doc::DeviceId{}; std::exchange(hover_, id) != id) wheelKey_ = 0, changed();
      if (std::exchange(pullsAt_, end) != end) changed();
      aim(e.mods);
      readPointer();
      return true;
    case PointerType::Up: {
      if (holds) return give(e), true;
      if (dragged_.valid()) {
        if (e.button != PointerButton::Left) return true;
        lastMove(false);
        dragged_ = {};
        edited_.lines->end(true);
        changed();
        return true;
      }
      if (pulls()) {
        if (e.button != PointerButton::Left) return true;
        lastMove(false);
        if (!pulls()) return true;  // (taken back on the way)
        const EqLines::End at = *pullsAt_;
        if (resting_ && edited_.lines->filterAt(at) == nullptr) edited_.lines->pullTo(EqLines::kPulledHz[static_cast<size_t>(at)]);  // a click
        edited_.lines->letGo();
        pullsAt_.reset();
        wake(), changed();
        return true;
      }
      if (!armed_ || e.button != armedBy_) return true;
      armed_ = false;
      if (std::exchange(shifting_, false)) {
        pane_.panEnd();
        return true;
      }
      if (e.button == PointerButton::Right && !turning_) {  // a click: the node's, or the tool's as in the flat picture
        if (const Node* on = nodeAt(press_); on != nullptr) {
          edited_.lines->select(on->band);
          openMenu(*on, e.pos);
          return true;
        }
        PointerEvent press = e;
        press.type = PointerType::Down;
        if (give(press)) (void)give(e);
        else offer(e.pos);
        return true;
      }
      if (turning_) endTurn();
      return true;
    }
    case PointerType::Wheel: {
      if (holds) return (void)give(e), true;  // (the view stays as it is under a hand that holds a line)
      if (dragged_.valid() || pulls() || (armed_ && !shifting_)) return true;
      if (orbit_.snapping() && (e.mods & mod::kChordMask) == 0 && e.wheel.x == 0.0f) return true;  // (on its way to a view it gets there: a notch too early is none)
      const bool goesOn = pane_.wheelsOn(e);
      if (const doc::PaintBand* there = !goesOn && end ? edited_.lines->filterAt(*end) : nullptr; there != nullptr && edited_.lines->slope(there->id, static_cast<double>(e.wheel.y))) return wake(), readPointer(), true;
      if (!goesOn && n != nullptr && edited_.lines->selected() == n->band && wheelNode(e)) return true;  // (one that is only passed is not to be changed by a zoom)
      if (!goesOn && edited_.lines != nullptr && edited_.lines == pane_.tool() && edited_.lines->selected().valid() && edited_.lines->hovered() == edited_.lines->selected() && give(e)) return true;
      pane_.wheeledAt_ = e.pos, pane_.wheeledBy_ = e.mods;
      const auto notches = static_cast<double>(e.wheel.y);
      const bool ctrl = (e.mods & mod::kCtrl) != 0, alt = (e.mods & mod::kAlt) != 0, shift = (e.mods & mod::kShift) != 0;
      float F = 0.0f, H = 0.0f;
      if (ctrl && alt) {
        const bool over = turn::onPlane(view_, e.pos, 1.0f, F, H) && std::fabs(F) <= 1.0f;
        pane_.zoomRowsAt(pane_.yOfRow(over ? across_.rowOf(F) : 0.5 * (pane_.row0() + pane_.row1())), std::pow(1.15, notches));
      } else if (ctrl) {
        const Rect plot = pane_.plotRect().toRect();
        pane_.zoomAt(std::clamp(pane_.xOfTick(now_), plot.x0, plot.x1), std::pow(1.25, notches));
      } else if (alt) {
        pane_.scrollRowsByPx((e.wheel.y != 0.0f ? notches : static_cast<double>(e.wheel.x)) * 48.0 * static_cast<double>(s));
      } else if (shift || e.wheel.x != 0.0f) {
        const float way = e.wheel.x != 0.0f ? e.wheel.x : -e.wheel.y;
        aside_ = playing_ ? 0.0f : way * aside_ < 0.0f ? way : aside_ + way;  // (a touchpad sends parts of a notch: each of them would be a beat)
        if (std::fabs(aside_) > 0.99f) {
          const double step = 48.0 * static_cast<double>(s) / pane_.devicePxPerTick() * static_cast<double>(std::exchange(aside_, 0.0f));
          Ticks to = pane_.snapped(now_ + step, mod::kNone);
          const auto was = static_cast<Ticks>(now_);
          if (to == was) to = pane_.snapped(now_ + std::copysign(std::max(std::fabs(step), 0.75 * static_cast<double>(kPpq)), step), mod::kNone);
          if (to != was) ctx_.placeStart(to);
        }
      } else {
        const turn::Lens now = lensAt(orbit_.pose);
        turn::zoomAt(orbit_.pose, std::exp(0.14f * e.wheel.y), e.pos, now, turnedRect());
        viewChanged(false, now);
      }
      return true;
    }
    default: return false;
  }
}

// ---- turning, moving -------------------------------------------------------------------------------------------------------

Rect TurnView::turnedRect() const noexcept {
  const float s = tree() != nullptr ? tree()->scale() : 1.0f;
  const Rect all = rect().toRect();
  return {all.x0 + 34.0f * s, all.y0 + 16.0f * s, all.x1 - 34.0f * s, all.y1 - 26.0f * s};
}

void TurnView::dragged(const PointerEvent& e, bool flat) {
  if (!turning_ && !shifting_) {
    if (std::max(std::fabs(e.pos.x - press_.x), std::fabs(e.pos.y - press_.y)) < kSlop * tree()->scale()) return;
    if (PlotTool* tool = flat ? pane_.toolAt() : hand(); tool != nullptr) tool->leave(), hand_.reset();
    if ((e.mods & mod::kShift) != 0) shifting_ = pane_.panBegin(press_), turnFrom_ = press_;
    else beginTurn(e.pos, flat);
  }
  if (shifting_) pane_.panBy({e.pos.x - turnFrom_.x, e.pos.y - turnFrom_.y}), turnFrom_ = e.pos;
  else turnTo(e.pos);
}

// A drag turns it from where it left what is still a click: that much of its way is not made up for, so it does not jump.
void TurnView::beginTurn(Vec2 at, bool flat) {
  const Vec2 way{at.x - press_.x, at.y - press_.y};
  const float click = kSlop * tree()->scale() / std::max({std::fabs(way.x), std::fabs(way.y), 1e-3f});
  turning_ = true, lifts_ = flat, turnFrom_ = {press_.x + click * way.x, press_.y + click * way.y};
  orbit_.stopSnap();
  if (flat) leave(), orbit_.pose = turn::kFlat;
  if (flat) about_.reset(), moved_ = false;
  if (std::exchange(moved_, false)) about_ = turn::middleOf(lensAt(orbit_.pose), rect().toRect(), turnedTop());
  if (about_) hold_ = turn::holdOf(orbit_.pose, *about_, pane_.plotRect().toRect(), turnedRect(), turnedTop(), ends_);
  pointed_.clear();
  setModeNow(TurnMode::Turned);
}

void TurnView::turnTo(Vec2 at) {
  const cam3d::Pose was = orbit_.pose;
  cam3d::Pose& p = orbit_.pose;
  const float s = tree()->scale();
  const Vec2 way{(at.x - turnFrom_.x) / s, (at.y - turnFrom_.y) / s};
  if (lifts_) {
    p = turn::lifted(way, kTurn);
  } else {
    turnFrom_ = at;
    p.yaw = std::clamp(p.yaw + kTurn * way.x, turn::kLimits.yaw0, turn::kLimits.yaw1);
    p.pitch = std::clamp(p.pitch + kTurn * way.y, turn::kLimits.pitch0, turn::kLimits.pitch1);
    if (about_) turn::turnedAbout(p, hold_, pane_.plotRect().toRect(), turnedRect(), turnedTop(), ends_);
  }
  if (!(was == p)) wake(), changed();
}

void TurnView::endTurn() {
  turning_ = lifts_ = false;
  const cam3d::Pose at = orbit_.pose;
  if (at.yaw > 90.0f - kEnd && at.pitch > 90.0f - kEnd) {
    setMode(TurnMode::Flat);
  } else if (std::fabs(at.yaw) < kEnd && at.pitch < kEnd) {  // (as near and as far aside as it is)
    setModeNow(TurnMode::Front);
    cam3d::Pose to = at;
    to.yaw = turn::kFront.yaw, to.pitch = turn::kFront.pitch;
    if (about_) turn::turnedAbout(to, hold_, pane_.plotRect().toRect(), turnedRect(), turnedTop(), ends_);
    orbit_.turnTo(to, 0.5f * kTurnSeconds);
  }
  wake();
}

void TurnView::pull(const PointerEvent& e) {
  if (e.type == PointerType::Down) {
    if (!pulled_ && e.button == PointerButton::Right) pulled_ = true, armedBy_ = e.button, press_ = e.pos;
    return;
  }
  if (!pulled_) return;
  if (e.type == PointerType::Move) {
    dragged(e, true);
  } else if (e.type == PointerType::Up && e.button == PointerButton::Right) {
    pulled_ = false;
    if (std::exchange(shifting_, false)) {
      pane_.panEnd();
      return;
    }
    if (turning_) {
      endTurn();
      return;
    }
    PointerEvent press = e;
    press.type = PointerType::Down;
    if (pane_.toolPointer(press, pane_.plotMap())) {
      (void)pane_.toolPointer(e, pane_.plotMap());
    } else {
      offer(e.pos);
    }
  }
}

bool TurnView::settle(float dt) {
  if (ends_ == turn::Ends{} || orbit_.snapping()) return false;
  const cam3d::Pose& p = orbit_.pose;
  const bool there = turn::awayOf(p) == turn::awayOf(p, ends_) && turn::frontOf(p) == turn::frontOf(p, ends_);
  const auto less = [&](float& e) { e = there ? turn::kEnds : std::max(turn::kEnds, e - 75.0f * dt / 0.15f); };
  less(ends_.flat), less(ends_.front);
  return !there;
}

void TurnView::viewChanged(bool stops, const turn::Lens& was) {
  if (stops) setModeNow(TurnMode::Turned);
  const Rect before = turn::outlineOf(was, turnedTop());
  turn::keepIn(orbit_.pose, turn::outlineOf(lensAt(orbit_.pose), turnedTop()), turnedRect(), &before);
  moved_ = true;
  pointed_.clear();
  wake(), changed();
}

bool TurnView::panBegin(Vec2) {
  if (!on_) return false;
  panPose_ = panSet_ = orbit_.pose, panWay_ = {};
  return true;
}
void TurnView::panBy(Vec2 d) {
  if (pointer_) pane_.toolsLeave(), hand_.reset(), pointer_.reset();  // (nothing is pointed at until the pointer moves by itself again)
  const bool stops = orbit_.snapping();
  orbit_.stopSnap();
  if (stops || !(orbit_.pose == panSet_)) panPose_ = orbit_.pose, panWay_ = {};  // (zoomed or turned meanwhile: on from there)
  panWay_.x += d.x, panWay_.y += d.y;
  orbit_.pose = panPose_;
  const turn::Lens was = lensAt(orbit_.pose);
  turn::moveBy(orbit_.pose, panWay_, turnedRect());
  viewChanged(stops, was);
  panSet_ = orbit_.pose;
}

void TurnView::onHoverChanged(bool hovered) {
  if (hovered || dragged_.valid() || pulls() || turning_ || shifting_) return;
  pane_.toolsLeave();
  hand_.reset();
  pointer_.reset(), pointed_.clear();
  hover_ = {}, pullsAt_.reset(), wheelKey_ = 0;
  changed();
}

void TurnView::onCaptureLost() {
  (void)cancel();
  (void)pane_.cancelGesture();
  pane_.over_ = false;
}

void TurnView::letGo() {
  if (std::exchange(dragged_, {}).valid() && edited_.lines != nullptr) edited_.lines->end(false);
}

void TurnView::takeBack() {
  letGo();
  if (pulls()) (void)edited_.lines->cancel(), pullsAt_.reset(), wake(), changed();
}

bool TurnView::cancel() {
  const bool any = dragged_.valid() || pulls() || turning_ || shifting_, pulled = std::exchange(pulled_, false) && turning_;
  takeBack();
  armed_ = false;
  turning_ = lifts_ = false;
  if (std::exchange(shifting_, false)) pane_.panEnd();
  if (pulled) setMode(TurnMode::Flat);  // (taken out of the flat picture: as if it had not been)
  if (any) changed();
  return any;
}

bool TurnView::key(const KeyEvent& e) {
  if (e.key == key::kLCtrl || e.key == key::kRCtrl) mods_ = static_cast<Mods>(e.down ? mods_ | mod::kCtrl : mods_ & ~mod::kCtrl);  // (aim() goes on with it)
  if (!on_ || !e.down || edited_.lines == nullptr || (e.mods & mod::kChordMask) != mod::kNone || (e.key != key::kDelete && e.key != key::kBackspace)) return false;
  const doc::DeviceId id = edited_.lines->selected();
  if (dragged_.valid() || pulls() || band(id) == nullptr) return false;
  (void)edited_.lines->remove(id);
  changed();
  return true;
}

Cursor TurnView::cursorAt(Vec2 p) const {
  if (byHand()) return Cursor::Move;
  if (nodeAt(p) != nullptr || dragged_.valid() || pulls() || (pane_.holder_ == nullptr && endAt(p))) return Cursor::Pointer;
  const PlotTool* t = pane_.holder_ != nullptr ? pane_.holder_ : hand();
  if (t == nullptr) return Cursor::Arrow;
  const std::optional<Vec2> at = placeAt(p, pane_.holder_ != nullptr);
  return at ? t->cursorAt(*at, landMap(at->x)) : Cursor::Arrow;
}

// ---- the tool in hand (VS.13) -----------------------------------------------------------------------------------------------

PlotTool* TurnView::hand() const noexcept { return pane_.tool() != nullptr ? pane_.tool() : mode_ != TurnMode::Front ? pane_.highlight_ : nullptr; }

PlotMap TurnView::landMap(std::optional<float> x) const noexcept {
  if (pieces_.empty()) return mapOf({});
  const IRect r = pane_.plotRect();
  return mapOf(pieces_[pieceAt(x ? boxAt(2.0f * (*x - static_cast<float>(r.x)) / static_cast<float>(std::max(1, r.w)) - 1.0f) : now_)]);
}

PlotMap TurnView::mapOf(const Piece& p) const noexcept {
  PlotMap m;
  m.rect = pane_.plotRect();
  m.tick0 = p.song(window_.t0);
  m.ticksPerPx = (window_.t1 - window_.t0) / std::max(1, m.rect.w);
  m.row0 = pane_.row0(), m.row1 = pane_.row1();
  m.scale = tree() ? tree()->scale() : 1.0f;
  m.run = run_;
  m.turn = p.turn;
  for (size_t i = 0; i + 1 < pieces_.size(); ++i) {
    const Piece &a = pieces_[i], &b = pieces_[i + 1];
    if (a.turn == p.turn) m.ends = p.song(a.to), m.after = b.by - p.by;
    if (b.turn == p.turn) m.begins = p.song(b.from), m.before = a.by - p.by;
  }
  return m;
}

// `held`: the tool has the press: beside the land it is at its edge.
std::optional<Vec2> TurnView::placeAt(Vec2 p, bool held) const {
  if (!on_ || !timed_ || window_.t1 <= window_.t0 || (!held && orbit_.snapping())) return std::nullopt;  // (nothing is aimed at while it is on its way)
  const PlotMap m = landMap();
  const auto put = [&](float F, float T) {
    return Vec2{static_cast<float>(m.rect.x) + 0.5f * (T + 1.0f) * static_cast<float>(m.rect.w), m.yOf(across_.rowOf(std::clamp(F, -1.0f, 1.0f)))};
  };
  if (mode_ == TurnMode::Front) {  // (no time to be seen: the frequency, in the front edge)
    float F = 0.0f, H = 0.0f;
    const auto t = static_cast<float>(std::clamp(2.0 * (now_ - window_.t0) / (window_.t1 - window_.t0) - 1.0, -1.0, 1.0));
    if (!turn::onPlane(view_, p, t, F, H) || (!held && (std::fabs(F) > 1.0f || std::fabs(H) > turn::kHeight))) return std::nullopt;
    return put(F, t);
  }
  const std::optional<Land::Place> at = held ? std::optional(land_.led({p.x + grip_.x, p.y + grip_.y}, from_)) : touched(p);
  return at ? std::optional(put(at->F, at->T)) : std::nullopt;
}

bool TurnView::overSong(Vec2 p) const {
  if (mode_ == TurnMode::Front) return true;  // (it is at now)
  const double tick = window_.t0 + 0.5 * (static_cast<double>(land_.past({p.x + grip_.x, p.y + grip_.y}, from_).T) + 1.0) * (window_.t1 - window_.t0);
  return tick >= (pieces_.empty() ? std::max(0.0, window_.t0) : pieces_.front().from) && tick <= window_.t1 && !goneAt(tick);
}

std::optional<Land::Place> TurnView::touched(Vec2 p) const {
  float best = EqLines::kGrab * (tree() ? tree()->scale() : 1.0f);
  std::optional<Land::Place> out;
  for (size_t i = 0; i + 1 < grips_.size(); ++i) {
    const Grip &a = grips_[i], &b = grips_[i + 1];
    if (!a.on) continue;
    const Vec2 way{b.px.x - a.px.x, b.px.y - a.px.y};
    const float s = std::clamp(((p.x - a.px.x) * way.x + (p.y - a.px.y) * way.y) / std::max(way.x * way.x + way.y * way.y, 1e-6f), 0.0f, 1.0f);
    const float d = std::hypot(a.px.x + s * way.x - p.x, a.px.y + s * way.y - p.y);
    if (d < best) best = d, out = Land::Place{mix(a.at.F, b.at.F, s), mix(a.at.H, b.at.H, s), mix(a.at.T, b.at.T, s)};
  }
  if (!out) out = land_.under(p);
  if (out && goneAt(boxAt(out->T))) out.reset();  // (no land there)
  return out;
}

bool TurnView::give(const PointerEvent& e) {
  const bool held = pane_.holder_ != nullptr || pane_.over_;
  PlotTool* t = pane_.holder_ != nullptr ? pane_.holder_ : hand();
  if (t == nullptr) {
    if (held && e.type == PointerType::Up && e.button == pane_.held_) pane_.over_ = false;  // (cancelled, and then put away)
    return held;
  }
  // The box went to another place of the song under a hand that holds a time. What runs by on the way is not what it is meant for, nor is
  // what lies nearest when it is beside the song then (before its start, say): nothing is done, and no ring drawn, until it is over the
  // song again. (A hand that goes over an edge of the land by itself is led along it: placeAt.)
  const bool goes = slip_ != 0.0 || unfolds_;
  if (e.type == PointerType::Down) left_ = goes, jumped_ = false;
  if (left_ && pane_.holder_ != nullptr && e.type == PointerType::Move && t->timing()) {
    if (goes || !overSong(e.pos)) {
      if (hand_) t->leave(), hand_.reset(), changed();
      return true;
    }
    left_ = false;
  }
  std::optional<Vec2> at = held && sizing_ ? std::optional(Vec2{sizeAt_.x + e.pos.x - sizeFrom_.x, sizeAt_.y + e.pos.y - sizeFrom_.y}) : placeAt(e.pos, held);
  if (!at && held) at = hand_;
  if (!at) {
    if (hand_ && e.type == PointerType::Move) t->leave(), hand_.reset(), changed();
    return held;
  }
  // (Of what was heard again nearer to now nothing is left there for a brush.)
  if (pane_.holder_ != nullptr && e.type == PointerType::Move && t->timing() && t->leaps() && !t->runsOn() && mode_ != TurnMode::Front && !(held && sizing_) &&
      goneAt(boxAt(2.0f * (at->x - static_cast<float>(pane_.plotRect().x)) / static_cast<float>(std::max(1, pane_.plotRect().w)) - 1.0f))) {
    if (hand_) t->leave(), hand_.reset(), changed();
    return true;
  }
  // Where the song jumps under it a brush goes on, a highlight as if there were no jump; what is about one stretch of the song stays on
  // the side where it began.
  const float x0 = static_cast<float>(pane_.plotRect().x), wide = static_cast<float>(std::max(1, pane_.plotRect().w));
  const Piece* on = pieces_.empty() ? nullptr : &pieces_[pieceAt(boxAt(2.0f * (at->x - x0) / wide - 1.0f))];
  if (on != nullptr && e.type == PointerType::Down) heldTurn_ = on->turn, heldBy_ = on->by;
  if (on != nullptr && jumped_ && !goes && pane_.holder_ != nullptr) {
    // The song jumped since: its side is the one it is over now; a highlight goes on the shorter way, in the turn that is nearest to it.
    jumped_ = false;
    heldTurn_ = on->turn;
    const double box = boxAt(2.0f * (at->x - x0) / wide - 1.0f);
    for (const Piece& p : pieces_)
      if (std::fabs(box + p.by - heldTick_) < std::fabs(box + heldBy_ - heldTick_)) heldBy_ = p.by;
  }
  const bool runs = on != nullptr && t->runsOn() && (pane_.holder_ != nullptr || e.type == PointerType::Down);
  if (on != nullptr && pane_.holder_ != nullptr && !runs && !t->leaps() && on->turn != heldTurn_) {
    on = &*std::min_element(pieces_.begin(), pieces_.end(), [&](const Piece& a, const Piece& b) { return std::abs(a.turn - heldTurn_) < std::abs(b.turn - heldTurn_); });
    at->x = std::clamp(at->x, x0 + 0.5f * (depthOf(on->from) + 1.0f) * wide, x0 + 0.5f * (depthOf(on->to) + 1.0f) * wide);
  }
  PointerEvent there = e;
  there.pos = *at;
  hand_ = at;
  if (e.type == PointerType::Down) {
    if (edited_.lines != nullptr && edited_.lines != t && edited_.lines->selected().valid()) edited_.lines->select({});
    if (const std::optional<Land::Place> met = touched(e.pos)) {
      from_ = *met;
      const Vec2 seen = view_(from_.F, from_.H, from_.T);
      grip_ = {seen.x - e.pos.x, seen.y - e.pos.y};
    }
  }
  PlotMap map = on != nullptr ? mapOf(*on) : landMap();
  if (runs) map.tick0 = window_.t0 + heldBy_, map.land = folds_ ? &time_ : &plain_, map.landBy = heldBy_;
  if (runs) heldTick_ = map.tick0 + (static_cast<double>(there.pos.x) - map.rect.x) * map.ticksPerPx;
  const bool took = pane_.toolPointer(there, map, true);
  if (pane_.holder_ != nullptr) readPointer();
  if (pane_.holder_ == nullptr) sizing_ = false, heldBy_ = 0.0;
  else if (e.type == PointerType::Down) sizing_ = pane_.holder_->sizing(), sizeFrom_ = e.pos, sizeAt_ = *at;
  if (took || e.type == PointerType::Move) changed();
  return took;
}

void TurnView::lastMove(bool frame) {
  const std::optional<PointerEvent> e = frame ? moves_.frame() : moves_.last();
  if (!e || !(dragged_.valid() || pulls())) return;
  if (frame) wake();
  if (pulls()) pullTo(*e);
  else dragNode(*e);
}

// The song ran on under a hand that holds a tool: what it does there goes on, also while the pointer is still.
void TurnView::carry() {
  if (!pointer_ || pane_.holder_ == nullptr || !pane_.holder_->timing()) return;
  PointerEvent e;
  e.type = PointerType::Move;
  e.pos = *pointer_;
  e.mods = mods_;
  (void)give(e);
}

void TurnView::aim(Mods mods) {
  if (!pointer_ || hand() == nullptr || pane_.holder_ != nullptr || dragged_.valid() || pulls() || turning_) return;
  PointerEvent e;
  e.type = PointerType::Move;
  e.pos = *pointer_;
  e.mods = mods;
  if (nodeAt(*pointer_) == nullptr && !endAt(*pointer_)) {
    (void)give(e);
  } else if (hand_) {
    hand()->leave(), hand_.reset(), changed();
  }
}

Vec2 TurnView::onLand(double tick, double hz) const {
  double at = tick - time_.at(now_).by;  // (in a loop it may be there more than once: the one nearest to now)
  bool there = false;
  for (const Piece& p : pieces_)
    if (const double x = tick - p.by; x >= p.from && x <= p.to && !p.gone(x) && (!there || std::fabs(x - now_) < std::fabs(at - now_))) at = x, there = true;
  const float F = across_.at(rowOfHz(hz)), T = depthOf(at);
  return view_(F, land_.cloth(F, T), T);
}

// Looked at in strips of time, over the peaks there and down to the floor: what is lit goes down to it between them.
std::optional<IRect> TurnView::placeOf(const HighlightShape& s) const {
  if (!laidOut() || s.empty()) return std::nullopt;
  if (pieces_.empty()) return std::nullopt;
  const std::span<const Piece> passes = nearPieces();
  const size_t strips = std::max(kLeastLooks, kLooks / passes.size());
  const double each = std::min(s.bounds().x1 - s.bounds().x0, window_.t1 - window_.t0) / static_cast<double>(strips);
  const double back = boxAt(rows_.front().T), front = boxAt(rows_.back().T);
  Rect box{1e6f, 1e6f, -1e6f, -1e6f};
  for (const Piece& p : passes) {
    s.cut(HighlightShape::Cut::X, 0.0, each, p.song(std::max(p.from, back)), p.song(std::min(p.to, front)), cuts_);
    for (const HighlightShape::Stretch& c : cuts_) {
      const double lo = std::max(c.lo, across_.row0), hi = std::min(c.hi, across_.row1);
      if (hi < lo) continue;
      for (const double tick : {c.a, c.b}) {
        if (p.gone(tick - p.by)) continue;
        const float T = depthOf(tick - p.by);
        for (int k = 0; k <= kLooksUp; ++k) {
          const float F = across_.at(lo + (hi - lo) * k / kLooksUp);
          for (const float H : {-turn::kHeight, land_.cloth(F, T)}) {
            const Vec2 at = view_(F, H, T);
            box = {std::min(box.x0, at.x), std::min(box.y0, at.y), std::max(box.x1, at.x), std::max(box.y1, at.y)};
          }
        }
      }
    }
  }
  if (box.x1 < box.x0) return std::nullopt;
  const auto px = [](float v) { return static_cast<int32_t>(std::floor(std::clamp(v, -1e6f, 1e6f))); };
  const IRect out = intersect(IRect{px(box.x0), px(box.y0), px(box.x1) - px(box.x0) + 1, px(box.y1) - px(box.y0) + 1}, rect());
  if (out.empty()) return std::nullopt;
  return out;
}

// The highlight's card stands beside it (HighlightReadout::reposition). Where that is comes out while the land is drawn, so the next frame
// says it. Not because a song that plays takes the highlight along: the card would never lie still under a pointer. A hand that draws one says
// so itself.
void TurnView::tellPlace() {
  if (highlight_ == nullptr || !highlight_->has() || highlight_->drawing()) return;
  const Seen seen{orbit_.pose, rect(), across_.row0, across_.row1, flatTicks_};
  const bool first = !toldFrom_;
  if (playing_ && toldFrom_ == seen) return;
  toldFrom_ = seen;
  const std::optional<IRect> lies = placeOf(highlight_->shape());
  if (!first && lies == told_) return;
  told_ = lies, tells_ = true;
  requestFrame();
}

std::optional<TurnView::Spot> TurnView::spotAt(Vec2 p) const {
  const std::optional<Vec2> at = placeAt(p, false);
  if (!at) return std::nullopt;
  const PlotMap m = landMap(at->x);
  return Spot{m.tickAt(at->x), static_cast<double>(m.hzAt(at->y))};
}

// The depths of a piece that are there.
struct TurnView::Reach {
  float begin, last, gone0, gone1;
  Reach(const TurnView& v, const Piece& on)
      : begin(std::max(v.rows_.front().T, v.depthOf(on.from))), last(std::min(v.rows_.back().T, v.depthOf(on.to))), gone0(v.depthOf(on.gone0)), gone1(v.depthOf(on.gone1)) {}
  bool has(float T) const noexcept { return T >= begin && T <= last && !(T > gone0 && T < gone1); }
  bool ends(float T, float by) const noexcept {  // near a depth where the land ends or begins
    const auto close = [&](float at) { return std::fabs(T - at) <= by; };
    return close(begin) || close(last) || (gone0 < gone1 && (close(gone0) || close(gone1)));
  }
  float border(float in, float out) const noexcept { return out > last ? last : out < begin ? begin : in <= gone0 ? gone0 : gone1; }  // between a depth that is and one that is not
};

// Its lines over the land: bent with it, faint where something of it stands before them.
void TurnView::layOver(DrawList& dl, const PlotMap& m, const Piece& on, std::span<const Vec2> points, const Laid& how) {
  if (points.size() < 2) return;
  const Reach reach(*this, on);
  stepAlong(m, points, how.step);
  lookAlong(reach, rope_, how.step, 0, rope_.size());
  for (Rope& r : rope_) r.in = r.in && reach.has(r.T);
  strokeAlong(dl, rope_, how, m.scale);
}

void TurnView::stepAlong(const PlotMap& m, std::span<const Vec2> points, float step) {
  acrossRows_.set(across_);
  rope_.clear();
  const float deep = 2.0f / static_cast<float>(std::max(1, m.rect.w));
  float way = 0.0f;  // along the line, in the picture: its dashes stay where they are, however it is turned
  for (size_t i = 0; i + 1 < points.size(); ++i) {
    const Vec2 a = points[i], b = points[i + 1];
    const float length = std::hypot(b.x - a.x, b.y - a.y);
    const int n = std::max(1, static_cast<int>(std::ceil(length / (step * m.scale))));
    for (int k = i == 0 ? 0 : 1; k <= n; ++k) {
      const float s = static_cast<float>(k) / static_cast<float>(n);
      const Vec2 at{mix(a.x, b.x, s), mix(a.y, b.y, s)};
      Rope r{acrossRows_.at(m.rowAt(at.y)), deep * (at.x - static_cast<float>(m.rect.x)) - 1.0f, -turn::kHeight, way + s * length, -turn::kHeight};
      r.in = std::fabs(r.F) <= 1.0f;
      rope_.push_back(r);
    }
    way += length;
  }
}

void TurnView::lookAlong(const Reach& reach, std::span<Rope> rope, float step, size_t from, size_t to) {
  const std::ptrdiff_t n = std::ssize(rope), wide = std::lround(kRopeReach / step), a = static_cast<std::ptrdiff_t>(from), z = static_cast<std::ptrdiff_t>(to);
  if (z <= a) return;
  const bool round = n > 2 * wide && std::fabs(rope.front().F - rope.back().F) + std::fabs(rope.front().T - rope.back().T) < 1e-3f;  // (its two ends are one point)
  for (Rope& r : rope.subspan(from, to - from)) r.ground = r.in && reach.has(r.T) ? land_.cloth(r.F, r.T) : -turn::kHeight;
  // How high: the highest of what is near, then the mean of that. (high[i]: of rope[a − wide + i])
  ropeHeights_.resize(static_cast<size_t>(z - a + 4 * wide));
  float* const high = ropeHeights_.data();
  for (std::ptrdiff_t i = a - 2 * wide; i < z + 2 * wide; ++i)
    high[i - a + 2 * wide] = rope[static_cast<size_t>(round ? (i + 2 * (n - 1)) % (n - 1) : std::clamp<std::ptrdiff_t>(i, 0, n - 1))].ground;
  for (std::ptrdiff_t i = 0; i < z - a + 2 * wide; ++i) high[i] = *std::max_element(high + i, high + i + 2 * wide + 1);
  if (!round) {  // (beyond its ends: as at them)
    for (std::ptrdiff_t i = 0; i < wide - a; ++i) high[i] = high[wide - a];
    for (std::ptrdiff_t i = n - a + wide; i < z - a + 2 * wide; ++i) high[i] = high[n - 1 - a + wide];
  }
  const float over = kLaidOver * turn::kHeight, share = 1.0f / static_cast<float>(2 * wide + 1);
  for (std::ptrdiff_t i = a; i < z; ++i) {
    float sum = 0.0f;
    for (std::ptrdiff_t k = 0; k <= 2 * wide; ++k) sum += high[i - a + k];
    Rope& r = rope[static_cast<size_t>(i)];
    r.H = sum * share + over;
    r.seen = !r.in || !reach.has(r.T) || ((i & 1) != 0 ? rope[static_cast<size_t>(i - 1)].seen : land_.seen({r.F, r.H, r.T}));  // (every second step will do)
  }
  // A crest that stands before a few steps of it, or a gap in what does, is not worth two ends.
  const auto gap = static_cast<size_t>(std::lround(kRopeGap / step));
  for (size_t i = std::max<size_t>(1, from); i < to && i + 1 < rope.size(); ++i) {
    if (rope[i].seen == rope[i - 1].seen) continue;
    size_t k = i;
    while (k < rope.size() && rope[k].seen == rope[i].seen) ++k;
    if (k < rope.size() && k - i <= gap)
      for (size_t j = i; j < k; ++j) rope[j].seen = rope[i - 1].seen;
  }
}

void TurnView::strokeAlong(DrawList& dl, std::span<const Rope> rope, const Laid& how, float scale) {
  struct Look {
    bool seen = true, on = true;
    bool operator==(const Look&) const = default;
  } look;
  laid_.clear();
  const auto end = [&] {
    if (laid_.size() >= 2 && look.on && alphaOf(how.colour) != 0) {  // (VS.37: one that is only there to be taken hold of has its grips from rope_)
      const float strong = look.seen ? 1.0f : kBehind;
      if (how.spare) straightened(laid_, kStraight);
      if (how.under && look.seen) {
        shade_ = laid_;
        if (how.spare) straightened(shade_, kStraightUnder);
        strokePolyline(dl, shade_, mulAlpha(rgba(0, 0, 0, 120), strong), how.width + 2.0f * scale);
      }
      strokePolyline(dl, laid_, mulAlpha(how.colour, strong), how.width);
    }
    laid_.clear();
  };
  const float dash = kRopeDash * kMarkDash * scale, period = kRopeDash * (kMarkDash + kMarkGap) * scale;
  for (const Rope& r : rope) {
    if (!r.in) {
      end();
      continue;
    }
    const Look now{r.seen, !how.dashed || std::fmod(r.way, period) < dash};
    const Vec2 px = view_(r.F, r.H, r.T);
    if (now != look) {
      if (!laid_.empty()) laid_.push_back(px);
      end();
      look = now;
    }
    laid_.push_back(px);
  }
  end();
}

// The light line around the highlight, which the flat picture has as well (HighlightTool::paint). From the front there is no time to be seen,
// and a line around some of it would be a scribble.
template <class F>
void TurnView::eachEdge(const PlotMap& m, const Piece& on, F&& f) {
  const float x0 = m.xOf(on.song(on.from)) - kBeyond * m.scale, x1 = m.xOf(on.song(on.to)) + kBeyond * m.scale;
  highlight_->edge(m, [&](const PlotTool::Line& line) {
    partsWithin(line.points, x0, x1, part_, [&](std::span<const Vec2> way) {
      thinned(way, kThin * kEdgeStep * m.scale, thin_);
      f(std::span<const Vec2>(thin_), Laid{line.colour, line.width, line.under, false, kEdgeStep, true});
    });
  });
}

void TurnView::keepEdge(const PlotMap& m) {
  Rim& e = rim_;
  if (highlight_ == nullptr || !highlight_->shows() || front_ >= 1.0f || pieces_.empty()) return;
  const double gone = std::fabs(window_.t0 - e.from) / flatTicks_ * static_cast<double>(m.rect.w);  // px
  const bool there = e.laid && e.across == across_ && e.high == m.rect.h && e.ticks == flatTicks_ && e.run == run_ && e.turn == pieces_.back().turn && gone <= static_cast<double>((kBeyond - 2.0f * kRopeReach) * m.scale);
  if (!there) {
    e.laid = true;
    e.across = across_, e.high = m.rect.h, e.from = window_.t0, e.ticks = flatTicks_, e.run = run_, e.turn = pieces_.back().turn;
    e.steps.clear(), e.parts.clear();
    for (const Piece& p : nearPieces()) {
      const PlotMap map = mapOf(p);
      eachEdge(map, p, [&](std::span<const Vec2> points, const Laid& how) {
        if (points.size() < 2) return;
        stepAlong(map, points, how.step);
        e.how = how;
        e.steps.insert(e.steps.end(), rope_.begin(), rope_.end());
        e.parts.push_back({p.turn, e.steps.size()});
      });
    }
  } else if (e.t0 != window_.t0) {
    const auto by = static_cast<float>(2.0 * (e.t0 - window_.t0) / flatTicks_);
    for (Rope& r : e.steps) r.T += by;
  }
  const bool some = playing_ && there;
  if (!some && there && e.whole && e.t0 == window_.t0 && e.view == view_ && e.land == land_.stamp()) return;
  e.whole = !some, e.t0 = window_.t0, e.view = view_, e.land = land_.stamp();
  const size_t part = std::exchange(e.next, (e.next + 1) % kEdgeParts);
  size_t i = 0;
  for (const Rim::Part& p : e.parts) {
    const std::span<Rope> steps = std::span(e.steps).subspan(i, p.end - i);
    i = p.end;
    const auto on = std::find_if(pieces_.begin(), pieces_.end(), [&](const Piece& x) { return x.turn == p.turn; });
    if (on == pieces_.end()) continue;
    const Reach reach(*this, *on);
    const size_t n = steps.size();
    lookAlong(reach, steps, e.how.step, some ? n * part / kEdgeParts : 0, some ? n * (part + 1) / kEdgeParts : n);
    if (!some) continue;
    const float now = depthOf(now_), about = 2.0f * kNearNow * m.scale / static_cast<float>(std::max(1, m.rect.w));
    const auto close = [&](size_t k) { return std::fabs(steps[k].T - now) <= about || reach.ends(steps[k].T, about); };
    for (size_t k = 0, to = 0; k < n; k = to + 1) {
      for (to = k; to < n && close(to); ++to) {}
      lookAlong(reach, steps, e.how.step, k, to);
    }
  }
}

void TurnView::layEdge(DrawList& dl, const PlotMap& m, const Piece& on) {
  if (highlight_ == nullptr || !highlight_->shows() || front_ >= 1.0f) return;
  const uint32_t from = dl.vtxCurrentIdx();
  if (beside_ != nullptr) {  // (on the way between Flat and 3D all of it moves)
    eachEdge(m, on, [&](std::span<const Vec2> points, const Laid& how) { layOver(dl, m, on, points, how); });
  } else {
    const Reach reach(*this, on);
    size_t i = 0;
    for (const Rim::Part& p : rim_.parts) {
      const std::span<const Rope> steps = std::span<const Rope>(rim_.steps).subspan(i, p.end - i);
      i = p.end;
      if (p.turn != on.turn) continue;
      rope_.clear();
      bool was = false;
      for (Rope r : steps) {
        const bool in = r.in && reach.has(r.T);
        if (!rope_.empty() && was && r.in && in != rope_.back().in) {  // it goes on to where the land ends
          const Rope a = rope_.back();
          Rope end = in ? r : a;
          end.T = reach.border(end.T, in ? a.T : r.T);
          const float s = (end.T - a.T) / (r.T - a.T);
          end.F = mix(a.F, r.F, s), end.H = mix(a.H, r.H, s), end.in = true;
          rope_.push_back(end);
        }
        was = std::exchange(r.in, in);
        rope_.push_back(r);
      }
      strokeAlong(dl, rope_, rim_.how, m.scale);
    }
  }
  if (front_ > 0.0f) dl.fadeSince(from, 1.0f - front_);
}

// The tool in hand: its lines, the brush's ring; and a thin line from the pointer that holds it to where it is, when that is elsewhere.
void TurnView::paintTool(PaintContext& ctx, float alpha) {
  const PlotTool* t = pane_.holder_ != nullptr ? pane_.holder_ : hand();
  if (t == nullptr) t = highlight_;  // (on the way to the front it has no hand any more, and its light line goes)
  grips_.clear();
  if (t == nullptr || alpha <= 0.0f || rows_.empty()) return;
  const PlotMap m = landMap();
  if (beside_ == nullptr) keepEdge(m);
  else rim_.laid = false;
  const uint32_t all = ctx.dl.vtxCurrentIdx();
  const bool held = pane_.holder_ != nullptr && pointer_ && hand_ && !sizing_ && mode_ != TurnMode::Front;
  const float wide = static_cast<float>(std::max(1, m.rect.w)), high = static_cast<float>(std::max(1, m.rect.h));
  const float F = held ? across_.at(m.rowAt(hand_->y)) : 0.0f, T = held ? 2.0f * (hand_->x - static_cast<float>(m.rect.x)) / wide - 1.0f : 0.0f;
  float nearest = std::numeric_limits<float>::max(), H = 0.0f;
  // On the way (Side) what it has in both is drawn once, on the nearer one; the rest of the one goes as the other's comes.
  const float comes = turn::smooth(way_);
  const auto on = [&](const Piece& p, float strong) {
    const uint32_t from = ctx.dl.vtxCurrentIdx();
    const PlotMap map = mapOf(p);
    layEdge(ctx.dl, map, p);
    if (const MarkLook look = picture_.marks().look; look == MarkLook::Cloud || look == MarkLook::Contours)
      t->held([&](const PlotTool::Held& h) {
        picture_.outlineOf(h.band, h.from, p.song(p.from), p.song(p.to), [&](const EqMarks::Outline& o) {
          outline_.clear();
          for (const OutlinePoint& q : o.points) outline_.push_back({map.xOf(q.tick), map.yOf(static_cast<double>(q.row))});
          layOver(ctx.dl, map, p, outline_, {withAlpha(o.colour, h.chosen ? 235 : 160), (h.chosen ? 1.5f : 1.0f) * m.scale, true, o.dynamic});
        });
      });
    t->lines(map, [&](const PlotTool::Line& line) {
      layOver(ctx.dl, map, p, line.points, {line.colour, line.width, line.under, line.dashed});
      if (line.grips && mode_ != TurnMode::Front)
        for (const Rope& r : rope_) {
          const bool there = r.in && r.seen;
          if (!grips_.empty() && !there) grips_.back().on = false;
          if (there) grips_.push_back({view_(r.F, r.H, r.T), {r.F, r.H, r.T}, &r != &rope_.back()});
        }
      if (!held || !line.under) return;
      // How high the nearest of them lies round the hand: the middle of the ring, or on the line. (Not the ground there: a cut is a hole.)
      const auto away = [&](const Rope& r) { return std::hypot((r.F - F) * high, (r.T - T) * wide); };
      float least = nearest, sum = 0.0f;
      for (const Rope& r : rope_) least = r.in ? std::min(least, away(r)) : least;
      if (least >= nearest) return;
      nearest = least;
      int n = 0;
      for (const Rope& r : rope_)
        if (r.in && away(r) <= 2.0f * least + 10.0f * m.scale) sum += r.H, ++n;
      H = sum / static_cast<float>(n);
    });
    if (strong < 1.0f) ctx.dl.fadeSince(from, strong);
  };
  // What it has in a loop is there as often as the loop is.
  const auto pieces = [&, flat = flat_] {
    for (const Piece& p : nearPieces()) {
      const bool both = !both_.empty() && p.by == 0.0;
      if ((p.gone0 > p.from || p.gone1 < p.to) && (!both || !flat)) on(p, both ? 1.0f : comes);
    }
  };
  if (comes > 0.0f) onLand(pieces);
  if (beside_ != nullptr && comes < 1.0f) {
    const bool other = !flat_;
    if (other) swapSides(), flat_ = true;
    for (const Piece& p : pieces_) {
      const auto part = [&](double from, double to, float strong) {
        Piece q = p;
        q.from = std::max(from, p.from), q.to = std::min(to, p.to);
        if (q.to > q.from) on(q, strong);
      };
      if (both_.empty()) {
        part(p.from, p.to, 1.0f - comes);
        continue;
      }
      part(p.from, both_.from, 1.0f - comes);
      if (!other) part(both_.from, both_.to, 1.0f);
      part(both_.to, p.to, 1.0f - comes);
    }
    if (other) swapSides(), flat_ = false;
  }
  if (nearest < std::numeric_limits<float>::max()) {
    const Vec2 plumb[2] = {*pointer_, view_(F, H, T)};
    const auto far = [&](Vec2 to) { return std::hypot(to.x - plumb[0].x, to.y - plumb[0].y) > kPlumb * m.scale; };
    if (far(plumb[1]) && far(view_(F, land_.cloth(F, T), T))) {  // (round a hand on a ridge the ring lies lower, and the hand is on the land)
      strokePolyline(ctx.dl, plumb, rgba(0, 0, 0, 90), 3.0f * m.scale);
      strokePolyline(ctx.dl, plumb, rgba(255, 255, 255, 120), m.scale);
      ctx.dl.addCircleFilled(plumb[1], 2.5f * m.scale, rgba(255, 255, 255, 190));
    }
  }
  ctx.dl.fadeSince(all, alpha);
}

// ---- the bands ------------------------------------------------------------------------------------------------------------

void TurnView::dragNode(const PointerEvent& e) {
  const doc::PaintBand* b = band(dragged_);
  if (b == nullptr) return;
  const float s = tree()->scale(), unit = kEqSize * s;
  if (resting_ && std::max(std::fabs(e.pos.x - dragPress_.x), std::fabs(e.pos.y - dragPress_.y)) < kSlop * s) return;
  resting_ = false;  // (and all of the way counts, as with an EQ line)
  if (dragWay_.turned(e.pos, e.mods)) dragFrom_ = dragAt_;
  const Vec2 from{dragFrom_.x / unit, dragFrom_.y / unit};
  const Vec2 to = panel::draggedTo(from, dragWay_.from(), e.pos, e.mods, unit);
  const float T = static_cast<float>(2.0 * (now_ - window_.t0) / (window_.t1 - window_.t0) - 1.0);
  float F = 0.0f, H = 0.0f;
  if (!turn::onPlane(view_, {to.x * unit, to.y * unit}, T, F, H)) return;
  if (const std::optional<EqLines::End> end = EqLines::endOf(*b); end && b->still() && atEnd(*end, F) <= kEndBack * s) {  // a filter goes where it came from: the rest is a pull
    edited_.lines->end(false);
    if (const doc::DeviceId id = std::exchange(dragged_, {}); !edited_.lines->pull(*end, id)) return;
    pullsAt_ = end, endLeft_ = true;
    edited_.lines->pullTo(std::nullopt);
    return wake(), changed();
  }
  doc::ops::PaintBandEdit m;
  m.band = b->id;
  m.hz = std::clamp(hzOfRow(across_.rowOf(std::clamp(F, -1.0f, 1.0f))), static_cast<double>(dsp::SourceColumn::kFMin), panel::kTopHz);
  if (doc::bandTypeHasGain(b->type)) {
    m.gainDb = std::clamp(static_cast<double>((H - stand_.at) / stand_.perDb), -kEqDb, kEqDb);
    H = stand_.at + static_cast<float>(*m.gainDb) * stand_.perDb;
  } else {
    m.q = dsp::evalCurveUnits(b->q.curve, dragQ_.move(e.pos, e.mods, 0.0, -1.0 / (200.0 * static_cast<double>(std::max(s, 0.5f))), 0.0, 1.0));
  }
  dragAt_ = view_(std::clamp(F, -1.0f, 1.0f), H, T);
  if (edited_.lines->begin("Move Band") && edited_.lines->edit(m, "Move Band")) wake(), changed();
}

// ---- a filter from an end (VS.35) ------------------------------------------------------------------------------------------

Vec2 TurnView::endPlace(EqLines::End e) const noexcept {
  const float is = total_.empty() ? 0.0f : e == EqLines::End::Low ? total_.front() : total_.back();
  return view_(e == EqLines::End::Low ? -1.0f : 1.0f, stand_.heightOf(std::max(is, 0.0f)), std::clamp(depthOf(now_), -1.0f, 1.0f));
}

std::optional<EqLines::End> TurnView::endAt(Vec2 p) const noexcept {
  if (!editable() || !stands_ || !wall_ || facing() < kFacing || tree() == nullptr) return std::nullopt;
  const float s = tree()->scale();
  std::optional<EqLines::End> out;
  float best = kEndReach * s;
  for (const EqLines::End e : {EqLines::End::Low, EqLines::End::High}) {
    const Vec2 at = endPlace(e);
    // (The brush can reach all of the land; else it begins under the curve's end.)
    const bool lands = p.y > at.y + kEndBelow * s || (pane_.tool() != nullptr && pane_.tool() != edited_.lines && mode_ != TurnMode::Front);
    if (const float d = std::hypot(at.x - p.x, at.y - p.y); d <= best && !(lands && land_.under(p))) best = d, out = e;
  }
  return out;
}

// How far the place F of the front edge is from that end of it, px: 0 past it.
float TurnView::atEnd(EqLines::End e, float F) const noexcept {
  const float out = e == EqLines::End::Low ? -1.0f : 1.0f, T = std::clamp(depthOf(now_), -1.0f, 1.0f);
  const Vec2 is = view_(F, stand_.at, T), at = view_(out, stand_.at, T);
  return F * out >= 1.0f ? 0.0f : std::hypot(is.x - at.x, is.y - at.y);
}

void TurnView::pullTo(const PointerEvent& e) {
  const float s = tree()->scale(), T = std::clamp(depthOf(now_), -1.0f, 1.0f);
  if (resting_ && std::max(std::fabs(e.pos.x - dragPress_.x), std::fabs(e.pos.y - dragPress_.y)) < kSlop * s) return;
  resting_ = false;
  float F = 0.0f, H = 0.0f;
  if (!turn::onPlane(view_, e.pos, T, F, H)) return;
  const float away = atEnd(*pullsAt_, F);
  const bool back = away <= kEndBack * s;
  if (away > kEndReach * s) endLeft_ = true;
  // (Only once it has been away: a click that is not quite still takes nothing away.)
  if (back && endLeft_) edited_.lines->pullTo(std::nullopt);
  else edited_.lines->pullTo(hzOfRow(across_.rowOf(std::clamp(F, -1.0f, 1.0f))));
  changed();
}

// At either end the fall of the filter that comes from there: faint while the pointer is somewhere else in the view.
void TurnView::paintEnds(PaintContext& ctx) const {
  if (!editable() || !pointer_ || !wall_ || facing() < kFacing || turning_ || pulls() || pane_.holder_ != nullptr) return;
  const float s = ctx.scale.factor, T = std::clamp(depthOf(now_), -1.0f, 1.0f);
  for (const EqLines::End e : {EqLines::End::Low, EqLines::End::High}) {
    const bool hot = pullsAt_ == e;
    if (!hot && (edited_.lines->filterAt(e) != nullptr || endAt(endPlace(e)) != e)) continue;  // (its node is there; or the brush is in hand, and the land)
    const float out = e == EqLines::End::Low ? -1.0f : 1.0f, foot = std::max(stand_.foot(), -turn::kHeight);
    std::array<Vec2, 5> fall;
    for (size_t k = 0; k < fall.size(); ++k) {
      const float x = static_cast<float>(k) / static_cast<float>(fall.size() - 1);
      fall[k] = view_(out * (0.88f + 0.12f * x), mix(stand_.at, foot, x * x), T);
    }
    strokePolyline(ctx.dl, fall, rgba(0, 0, 0, hot ? 150 : 90), (hot ? 5.0f : 3.5f) * s);
    strokePolyline(ctx.dl, fall, withAlpha(ctx.res.theme->device.response, hot ? 255 : 130), (hot ? 2.4f : 1.5f) * s);
  }
}

bool TurnView::wheelNode(const PointerEvent& e) {
  const Node* n = nodeAt(e.pos);
  if (n == nullptr || dragged_.valid() || e.wheel.y == 0.0f || (e.mods & mod::kCtrl) != 0) return false;
  const doc::PaintBand& b = *band(n->band);
  if ((e.mods & mod::kAlt) == 0 && EqLines::endOf(b) && edited_.lines->slope(b.id, static_cast<double>(e.wheel.y))) return wake(), changed(), true;  // (its slope, as in Flat)
  if ((e.mods & mod::kAlt) != 0) {
    const auto s = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(b.stages) + (e.wheel.y > 0.0f ? 1 : -1), 1, 64));
    if (doc::bandTypeHasStages(b.type) && s != b.stages) run(doc::ops::setBandStages(*ctx_.doc(), b.id, s), "Band Stages");
    return true;
  }
  if (wheelKey_ == 0 || wheeled_ != b.id) {  // (a run of notches is one step; never read back, so what the knob rounds does not add up)
    wheelKey_ = uint64_t{0x5452} << 32 | ctx_.store().ids().device().value;
    wheeled_ = b.id;
    wheelQ_ = b.q.positionAt(now_);
  }
  wheelQ_ = std::clamp(wheelQ_ + ((e.mods & mod::kShift) != 0 ? 0.004 : 0.02) * static_cast<double>(e.wheel.y), 0.0, 1.0);
  doc::ops::PaintBandEdit q;
  q.band = b.id, q.q = dsp::evalCurveUnits(b.q.curve, wheelQ_);
  const doc::DeviceId id = b.id;
  if (edited_.lines->edit(q, "Band Q", wheelKey_)) edited_.lines->select(id), wake(), changed();
  return true;
}

bool TurnView::addAt(Vec2 at) {
  float F = 0.0f, H = 0.0f;
  const auto tNow = static_cast<float>(2.0 * (now_ - window_.t0) / (window_.t1 - window_.t0) - 1.0);
  if (!turn::onPlane(view_, at, tNow, F, H) || std::fabs(F) > 1.0f) return false;
  // (A sum can be higher than any band goes: up there its curve alone is the EQ's.)
  const double row = across_.rowOf(F);
  const bool curve = onCurve(view_, stand_, curveRow_, total_, row, F, H, tNow, kNearEdge * tree()->scale());
  if (std::fabs(H - stand_.at) > stand_.half && !(curve && std::fabs(curveAt(stand_, curveRow_, total_, row) - stand_.at) > stand_.half)) return false;
  // (what is seen through the plane's raised edge is the land, as readPointer() says: a double-click there is not about the EQ)
  if (stand_.there > 0.0f && land_.under(at) && !curve) return false;
  doc::ops::PaintBandEdit add;
  add.hz = std::clamp(hzOfRow(across_.rowOf(std::clamp(F, -1.0f, 1.0f))), static_cast<double>(dsp::SourceColumn::kFMin), panel::kTopHz);
  add.gainDb = std::clamp(static_cast<double>((H - stand_.at) / stand_.perDb), -kEqDb, kEqDb);
  if (edited_.lines->edit(add, "Add Band")) pointed_.clear(), wake(), changed();
  return true;
}

void TurnView::run(const doc::ops::EditResult& r, const char* label) {
  const Status st = r.ok() ? ctx_.store().dispatch(r->command) : Status(r.error());
  if (!st.ok()) ctx_.setStatus(std::string(label) + ": " + st.error().message);
}

void TurnView::openMenu(const Node& n, Vec2 at) {
  const doc::PaintBand& b = *band(n.band);
  const doc::Device* d = doc::findDevice(*ctx_.doc(), b.id).device;
  const doc::DeviceValue* solo = d != nullptr ? d->setting(doc::kBandSoloSetting) : nullptr;
  // (The menu goes with the window it was opened from, which owns this.)
  const auto choose = [this](auto op) {
    return [this, op] { run(op(*ctx_.doc(), ctx_.store().ids()), "EQ Band"); };
  };
  (void)openContextMenu(*this, at,
                        panel::bandMenu({b.id, true, doc::bandTypeHasStages(b.type), !b.active, solo != nullptr && solo->value >= 0.5, true, b.type, b.stages, doc::bandTypeHasGain(b.type), b.dynamic}, choose,
                                        [this, id = b.id] {
                                          if (editable()) (void)edited_.lines->remove(id);
                                        }));
}

// ---- the way back (VS.32) --------------------------------------------------------------------------------------------------

TurnView::Place TurnView::place() const noexcept {
  const cam3d::Pose at = orbit_.snapping() ? orbit_.target() : orbit_.pose;
  return {mode_, at, home(), mode_ == TurnMode::Turned && at == home_, about_, moved_};
}

void TurnView::goTo(const Place& to) {
  (void)cancel();
  if (to.mode == TurnMode::Flat && !on_) return;
  pane_.wheeledAt_.reset();
  cam3d::Pose at = to.atHome ? home() : to.pose;
  if (!to.atHome && to.mode != TurnMode::Flat && !(to.home == home())) turn::keepIn(at, turn::outlineOf(turn::projector(at, pane_.plotRect().toRect(), turnedRect(), turnedTop()), turnedTop()), turnedRect());  // (the pane has another size since)
  if (to.mode == TurnMode::Turned) home_ = home();
  if (to.mode != TurnMode::Flat) leave();
  setModeNow(to.mode);
  if (at == orbit_.pose) orbit_.stopSnap();
  else ends_ = turn::endsOf(orbit_.pose, at, ends_), orbit_.turnTo(at, kGlideSeconds, turn::leadOf(orbit_.pose, at));
  about_ = to.about, moved_ = to.moved;
  wake();
  changed();
}

void TurnView::setSlope(float slope) {
  slope = std::clamp(slope, kLeastSlope, kMostSlope);
  if (slope == this->slope()) return;
  picture_.setSlope(slope);
  tilt_->setValue(static_cast<double>(slope));
  if (onSlope) onSlope();
  pane_.markDirty();
  wake(), changed();
}

void TurnView::setAhead(bool on) {
  if (on == coming_->on()) return;
  coming_->setOn(on);
  coming_->onToggle(on);
}

}  // namespace pq::views::visualizer
