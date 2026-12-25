// EQ.4 (docs/plans/EQ.md "Displays (EQ.4)"): the RESPONSE DISPLAYS — element kinds any group's panel can place:
//
//   response   the analytic magnitude response of a group (slot 0: a Signal binding on the group's output `y`, which
//              names the group and is the analyser's tap; slot 1: optionally its input `input`, the dimmed input
//              spectrum). x = log(1 + f / 10 Hz) over 0 … 20 kHz (0 Hz at the left edge: the band Frequency knob's own
//              travel), y = dB (±6 / 12 / 24 / 48: the zoom chip). Layers: the analyser behind (devices::SpectrumPlot,
//              on the same axis), the grid, each band's own curve (faint, filled toward 0 dB in its colour), the total
//              (bright, glowing; dashed when Approximate, none and "no curve" when Unavailable), the nodes; behind them, of an
//              EQ with strokes, the area its curve goes through over the song (VS.53, stroke_reach.h). The bound
//              group decides what is drawn:
//                an EQ (doc::eqInfo)   the ACTIVE CHAIN's total (the chain group's response: Stereo / L/R / M/S alike;
//                                      the Edit Chain block picks it) and its bands as nodes; in L/R and M/S the other
//                                      chain's total and nodes at 35 % alpha behind
//                a band (doc::bandInfo) its own curve and its one node
//                any other group       its In → Out curve, no nodes
//              Each band's own curve is the band group's own GroupResponse (exact for any band circuit, a user's too).
//              EQ.4d: the element is a stack of three AREAS, each opened / closed by its title chip (MAG, PHASE,
//              DELAY; view state), all three open at once if wanted; a closed area keeps a thin bar with its chip, the
//              open ones share the rest (3 : 1 : 1), so the element keeps its size:
//                magnitude   the above
//                phase       the active chain's total as phase in degrees — WRAPPED to ±180° (the default: a fixed
//                            scale, so a 16-stage cut's thousands of degrees never flatten the strip), or UNWRAPPED
//                            (auto-scaled; the WRAP / UNWRAP chip); the selected band's faint behind. Wrapped, a thin
//                            dotted line in the curve's colour joins the two ends of each wrap (at the crossing).
//                delay       group delay τ = −dφ/dω in ms, 0 at the floor, auto-scaled upward; true values (a cut's
//                            negative delay goes below the floor, in a shaded band of at most a quarter of the strip).
//              Group delay is a forward difference over ε_k = 10⁻³ of the grid step at each point, from a second
//              evaluation on the grid shifted by ε (its own GroupResponses key): the phase step 2π·ε·τ stays below π
//              for τ < 1 / (2ε) (≥ 2.5 s at 20 kHz), so it never aliases; the value is τ(f + ε/2) to second order. (The
//              neighbouring-point difference it replaces folded whenever 2π·Δf·τ > π: a 23-stage Q 5 allpass.) The
//              unwrapped phase uses the same τ to pick each step's turn count.
//   bandtype   a band's Type as its glyph and short code (LP, HP, BP, NO, PK, LS, HS, AP) in the band's colour, a
//              menu on click (the EQ's strip columns).
//
// VS.11 (band_gain.h; pq/dsp/band_dynamics.h): a DYNAMIC band's Gain is the most it does. The magnitude area then has both: the
// full curves thin and faint, and strong what is applied now — a band's H_now = 1 + s · (H − 1) with its share s off its tap, the
// total moved by what its dynamic bands leave out (a pure series of bands: their dB add up). Stopped, they do nothing and the
// strong curve says so. The nodes stay at Gain; phase and delay are those of the full curves.
// An EQ's magnitude area also has a small button (left of SPEC, from kOpenMinW on) that opens the Visualizer on it.
//
// Gestures on `response` (edits through the PanelTarget; one undo step each): double-click empty space adds a Bell
// there (addBand; an EQ only), a node drags frequency (x) and gain (y; Q for the gainless types), the wheel on a node
// turns Q (a run of notches: one step), Alt + wheel steps Stages, Shift: fine, double-click a node resets its gain to
// 0 dB, right-click a node: Type, Stages, Bypass, Solo, Delete; a click selects (PanelTarget::selectGroup: the strip
// column lights up), Delete removes the selected band.
//
// Cost: the curves come from views::GroupResponses (the app's compile's lowering, prepared once per structural
// revision; one evaluation per changed response, shared by the panel's displays); a display re-derives a curve's dB / phase only when that evaluation is
// new, so a drag on one band of 32 re-evaluates that band and its chain, nothing else. The geometry is drawn every
// paint (the curves are live layers); a band's fill and line cover only the span where it is off 0 dB, and have only the points
// they need (VS.53: eq_plot.h thinCurve, as the Visualizer's); zoomed in, where they lie apart, all of them, with a spline through them.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "band_gain.h"
#include "curve_db.h"
#include "elements_internal.h"
#include "eq_plot.h"
#include "stroke_reach.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/lanes.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/band_dynamics.h"
#include "pq/ui/fine_drag.h"
#include "pq/ui/lines.h"
#include "pq/ui/overlay.h"
#include "pq/views/devices/spectrum_plot.h"
#include "pq/views/panel/group_responses.h"
#include "pq/views/panel/item_strip.h"
#include "pq/views/panel/response_display.h"

namespace pq::views::panel {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

// ---- the axis ------------------------------------------------------------------------------------------------------
// The frequencies a display evaluates at: kPoints uniform in x (one shared evaluation per group: GroupResponses).
constexpr uint32_t kPoints = 768;
// PL.2: a display drawn small (a circuit seen from far) has fewer: kPxPoints for a pixel it is wide, and kPeakPoints within the width of
// its sharpest band, whose peak else lay between two of them (and with 5, near Q 10, a phase that turns too fast to be drawn was not
// found to: BR.G). A curve says by its size which grid it is on.
constexpr uint32_t kFewPoints[] = {192, 384};
constexpr double kPxPoints = 3.0, kPeakPoints = 6.0;
struct Grid {
  uint64_t key = 0, shiftedKey = 0;  // (GroupResponses')
  std::vector<double> hz;
  std::vector<double> shifted;  // … each by 10⁻³ of the step to the next (the delay area's second evaluation)
  explicit Grid(uint32_t n) : key(n), shiftedKey(n + 1), hz(n), shifted(n) {
    for (uint32_t k = 0; k < n; ++k) hz[k] = hzOfT(static_cast<double>(k) / (n - 1));
    hz[0] = hzOfT(0.25 / (n - 1));  // (not DC itself: a cut's response there is 0, a loop's may be singular)
    for (uint32_t k = 0; k < n; ++k) shifted[k] = hz[k] + 1e-3 * (k + 1 < n ? hz[k + 1] - hz[k] : hz[k] - hz[k - 1]);
  }
};
const Grid& gridOf(size_t points) {
  static const Grid all(kPoints), few[] = {Grid(kFewPoints[0]), Grid(kFewPoints[1])};
  static_assert(std::size(kFewPoints) == 2);
  for (const Grid& g : few)
    if (g.hz.size() == points) return g;
  return all;
}
// `px`: how wide it is drawn; `sharpest`: the highest Q in it (infinite: not known).
const Grid& gridFor(double px, double sharpest) {
  const double octaves = kAxisSpan / std::numbers::ln2;  // (the axis' length where it is logarithmic)
  const double need = std::max(kPxPoints * px, kPeakPoints * octaves * sharpest / 1.44);  // (a peak of Q is 1.44 / Q octaves wide)
  for (const uint32_t n : kFewPoints)
    if (need <= n) return gridOf(n);
  return gridOf(kPoints);
}

// ---- what a display shows, from the document ------------------------------------------------------------------------

struct BandRef {
  doc::DeviceId group;
  doc::Binding freq, q, gain, stages, type;  // the role blocks' values (unbound: the band has none)
  doc::Binding share;                        // VS.11: the share it applies now (unbound: a static band)
  BandShare applied;                         // … as polled
  uint32_t index = 0;                        // its place in its chain: its colour and number
  bool off = false, solo = false;
  bool painted = false;            // its strokes play it (edit_modules.h "A PAINTED band")
  double hz0 = 1000.0, db0 = 0.0;  // at the knobs
  double hz = 1000.0, db = 0.0;    // the node: there, or where its lanes have them at the playhead (bug-mod-ghost: the ghost pass draws it where modulation has it)
  uint32_t typeV = 4, stagesV = 1;
  bool hasGain() const noexcept { return gain.bound() && (!type.bound() || doc::bandTypeHasGain(typeV)); }
  bool hasStages() const noexcept { return stages.bound() && (!type.bound() || doc::bandTypeHasStages(typeV)); }
};

doc::Binding valueOf(doc::DeviceId block) {
  return block.valid() ? doc::controlBinding(block, std::string(doc::kValueParam)) : doc::Binding{};
}

// Whether chain group `chain` holds exactly `bands` wired In → b1 → … → bn → Out by main links and nothing else (no
// other member, no other wire into or out of a member): its response is then the product of the bands' own ones.
bool pureSeries(const doc::Project& p, doc::DeviceId chain, const std::vector<doc::BandInfo>& bands) {
  const doc::DeviceLoc loc = doc::findDevice(p, chain);
  if (loc.device == nullptr) return false;
  auto at = [&](doc::DeviceId id) -> size_t {  // 1 … n: the band's place; 0: not a band of it
    for (size_t i = 0; i < bands.size(); ++i)
      if (bands[i].group == id) return i + 1;
    return 0;
  };
  auto listens = [&](doc::DeviceId id) {
    return std::any_of(bands.begin(), bands.end(), [&](const doc::BandInfo& b) { return b.listen.valid() && b.listen == id; });
  };
  size_t members = 0;
  for (const doc::DevicePtr& d : loc.list())
    if (d->group == chain) {
      if (at(d->id) == 0) return false;
      ++members;
    }
  if (members != bands.size()) return false;
  size_t links = 0;
  const size_t n = bands.size();
  for (const doc::Wire& w : doc::wiresOf(p)) {
    const bool fromIn = w.from == chain && w.port == doc::kGroupInPort;
    const bool toOut = !w.toMixer() && w.to == chain && w.param == doc::kGroupOutPort;
    size_t a = at(w.from), z = w.toMixer() ? 0 : at(w.to);
    if (a != 0 && w.port == doc::kGroupInPort) a = 0;  // (a band's own In / Out terminal: inside it)
    if (z != 0 && w.param == doc::kGroupOutPort) z = 0;
    if (!fromIn && !toOut && a == 0 && z == 0) continue;
    if (fromIn && !w.toMixer() && listens(w.to)) continue;  // VS.11: what a dynamic band hears is not on the signal's path
    if (w.toMixer() || w.fromNoteSource()) return false;
    const size_t from = fromIn ? 0 : a, to = toOut ? n + 1 : z;
    if ((!fromIn && (a == 0 || w.port != doc::kMainPort)) || (!toOut && (z == 0 || w.param != doc::kMainPort)) || to != from + 1)
      return false;
    ++links;
  }
  return links == n + 1;
}

// IS.9: whether a cable from or to a block of `t` is another in `b` than in `a` (sorted by id). Chunks both share are passed by their
// address (chunk_list.h): after an edit a few dozen cables are left to compare, of tens of thousands. (More than kMost: "yes", without
// comparing them all. A list made anew shares nothing.)
bool cablesDiffer(const doc::WireList& a, const doc::WireList& b, const doc::Track& t) {
  constexpr uint32_t kMost = 512;
  const auto x = a.chunks(), y = b.chunks();
  uint32_t looked = 0;
  const auto anyOf = [&](const doc::WireList::Chunk& c, const doc::WireList& other) {
    if ((looked += c.count) > kMost) return true;
    const auto span = c.span();
    return std::any_of(span.begin(), span.end(), [&](const doc::Wire& w) {
      const doc::Wire* o = other.find(w.id);
      return (o == nullptr || !(*o == w)) && (t.deviceIndex(w.from) >= 0 || t.deviceIndex(w.to) >= 0);
    });
  };
  for (size_t i = 0, j = 0; i < x.size() || j < y.size();) {
    if (i < x.size() && j < y.size() && x[i].items == y[j].items) {
      ++i, ++j;
    } else if (j == y.size() || (i < x.size() && !(y[j].span().back().id < x[i].span().back().id))) {
      if (anyOf(x[i++], b)) return true;
    } else if (anyOf(y[j++], a)) {
      return true;
    }
  }
  return false;
}

struct Shown {
  doc::Snapshot snap;
  const doc::Track* track = nullptr;  // the bound group's in `snap`, as last read
  doc::DeviceId bound;
  bool eq = false;
  uint32_t mode = 0, active = 0;  // EQ: Mode (doc::EqMode) and the chain the Edit Chain block picks (0 in Stereo)
  doc::DeviceId chain[2];         // EQ: the chain groups; else [0] the bound group
  std::vector<std::unique_ptr<BandRef>> bands[2];
  bool series[2] = {false, false};             // a chain that is a pure series of its bands (its total: their product)
  std::vector<doc::DeviceId> members[2];       // its bands' groups, in series order
  std::vector<uint8_t> passes[2];              // per band: switched off (passes through)

  bool split() const noexcept { return eq && mode != 0; }
  // Re-read for snapshot `s` (the bands' objects are kept while the band list is the same: their bindings stay where a
  // target caches them, and a drag holds one).
  // IS.9: what is read is the group's own track and its cables, both shared by the snapshots that did not change them: an edit elsewhere
  // costs a look at the tracks and at what changed in the cables. (Reading an EQ walks all cables a dozen times, for each one on screen.)
  void sync(const doc::Snapshot& s, doc::DeviceId g) {
    if (s == snap && g == bound) return;
    const bool unchanged = g == bound && track != nullptr && s && doc::findTrackPtr(*s, track->id) == track &&
                           (s->wires == snap->wires || !cablesDiffer(doc::wiresOf(*snap), doc::wiresOf(*s), *track));
    snap = s;
    if (unchanged) return;
    bound = g;
    track = s && g.valid() ? doc::findDevice(*s, g).track : nullptr;
    eq = false;
    mode = active = 0;
    chain[0] = chain[1] = {};
    series[0] = series[1] = false;
    std::vector<doc::BandInfo> found[2];
    auto units = [&](doc::DeviceId id, double def) {
      const doc::Device* d = id.valid() && s ? doc::findDevice(*s, id).device : nullptr;
      return d != nullptr ? doc::valueBlockUnits(*d) : def;
    };
    if (s && g.valid()) {
      if (std::optional<doc::EqInfo> e = doc::eqInfo(*s, g)) {
        eq = true;
        mode = static_cast<uint32_t>(std::clamp<long>(std::lround(units(e->mode, 0.0)), 0, 2));
        active = mode == 0 ? 0u : (std::lround(units(e->editChain, 0.0)) >= 1 ? 1u : 0u);
        chain[0] = e->chain[0];
        chain[1] = e->chain[1];
        for (uint32_t c = 0; c < 2; ++c) series[c] = pureSeries(*s, e->chain[c], e->bands[c]);
        found[0] = std::move(e->bands[0]);
        found[1] = std::move(e->bands[1]);
      } else {
        chain[0] = g;
        if (std::optional<doc::BandInfo> b = doc::bandInfo(*s, g)) found[0].push_back(*b);
      }
    }
    for (uint32_t c = 0; c < 2; ++c) {
      std::vector<std::unique_ptr<BandRef>>& v = bands[c];
      bool same = v.size() == found[c].size();
      for (size_t i = 0; same && i < v.size(); ++i) {
        const doc::BandInfo& b = found[c][i];
        same = v[i]->group == b.group && v[i]->freq.device == b.frequency && v[i]->q.device == b.q && v[i]->gain.device == b.gain &&
               v[i]->stages.device == b.stages && v[i]->type.device == b.type &&
               v[i]->share.device == (b.isDynamic ? b.dynamics : doc::DeviceId{});
      }
      if (!same) {
        v.clear();
        for (const doc::BandInfo& b : found[c]) {
          auto r = std::make_unique<BandRef>();
          r->group = b.group;
          r->freq = valueOf(b.frequency);
          r->q = valueOf(b.q);
          r->gain = valueOf(b.gain);
          r->stages = valueOf(b.stages);
          r->type = valueOf(b.type);
          if (b.isDynamic) r->share = doc::signalBinding(b.dynamics, std::string(doc::kBandShareOutput));
          v.push_back(std::move(r));
        }
      }
      for (size_t i = 0; i < v.size(); ++i) {
        BandRef& r = *v[i];
        r.index = static_cast<uint32_t>(i);
        const doc::Device* gd = doc::findDevice(*s, r.group).device;
        r.off = gd != nullptr && !gd->active;
        const doc::DeviceValue* solo = gd != nullptr ? gd->setting(doc::kBandSoloSetting) : nullptr;
        r.solo = solo != nullptr && solo->value >= 0.5;
        r.hz = r.hz0 = units(r.freq.device, 1000.0);
        r.db = r.db0 = units(r.gain.device, 0.0);
        r.typeV = static_cast<uint32_t>(std::clamp<long>(std::lround(units(r.type.device, 4.0)), 0, 7));
        // (VS.42: a drawn High Pass or Low Pass has its strokes in its Frequency.)
        r.painted = found[c][i].painted && doc::ops::strokesPosition(*s, doc::bandTypeOpenAt(r.typeV) ? r.freq.device : r.gain.device).has_value();
        r.stagesV = static_cast<uint32_t>(std::clamp<long>(std::lround(units(r.stages.device, 1.0)), 1, 64));
      }
      members[c].clear();
      passes[c].clear();
      for (const auto& b : v) {
        members[c].push_back(b->group);
        passes[c].push_back(b->off ? 1 : 0);
      }
    }
  }
  // The groups whose responses are drawn: a chain's total (the inactive one only when split) — its bands when it is a
  // pure series, else the chain group — and the active chain's bands when `allBands`.
  void groups(std::vector<doc::DeviceId>& out, bool allBands) const {
    out.clear();
    for (const uint32_t c : {active, 1 - active}) {
      if (c != active && !split()) continue;
      if (series[c]) out.insert(out.end(), members[c].begin(), members[c].end());
      else if (chain[c].valid()) out.push_back(chain[c]);
    }
    if (allBands && !series[active])
      for (const auto& b : bands[active]) out.push_back(b->group);
  }
  // Chain c's total.
  const GroupResponses::Curve* total(GroupResponses& r, uint32_t c, std::span<const double> hz, uint64_t key) const {
    if (series[c]) return r.series(chain[c], members[c], passes[c], hz, key);
    return r.curve(chain[c], hz, key);
  }
  const BandRef* find(doc::DeviceId g, uint32_t* chainOf = nullptr) const noexcept {
    for (uint32_t c = 0; c < 2; ++c)
      for (const auto& b : bands[c])
        if (b->group == g) {
          if (chainOf != nullptr) *chainOf = c;
          return b.get();
        }
    return nullptr;
  }
};

// A curve derived from an evaluation (kept until the evaluation is a new one).
struct Derived {
  uint64_t version = 0, version2 = 0;  // the evaluation(s) it was derived from
  uint16_t ch = 0;                     // FD.10: the lane (In ch -> Out ch) it was derived for
  graph::ResponseKind kind = graph::ResponseKind::Unavailable;
  std::vector<float> v;  // per grid point
  bool valid() const noexcept { return version != 0 && kind != graph::ResponseKind::Unavailable; }
  void clear() noexcept {
    version = version2 = 0;
    ch = 0;
    kind = graph::ResponseKind::Unavailable;
  }
};

// FD.10: H at point k on channel `ch` — the shown lane's (In ch → Out ch; a narrower response: its last channel).
std::complex<double> laneAt(const GroupResponses::Curve& c, uint32_t k, uint16_t ch) noexcept {
  return c.at(k, std::min<uint16_t>(ch, static_cast<uint16_t>(c.in - 1)), std::min<uint16_t>(ch, static_cast<uint16_t>(c.out - 1)));
}

// |H| in dB (In ch → Out ch; ch 0 unless a lane is shown).
void deriveDb(const GroupResponses::Curve* c, Derived& d, uint16_t ch) {
  if (c == nullptr) return d.clear();
  if (c->version == d.version && d.ch == ch) return;
  d.version = c->version;
  d.ch = ch;
  d.kind = c->kind;
  d.v.resize(c->points());
  const size_t i = std::min<uint16_t>(ch, static_cast<uint16_t>(c->in - 1)), j = std::min<uint16_t>(ch, static_cast<uint16_t>(c->out - 1));
  curveDb(c->h.data() + i * c->out + j, size_t{c->in} * c->out, static_cast<uint32_t>(d.v.size()), d.v.data());
}

// Group delay in ms at each grid point: −arg(H(f + ε) / H(f)) / (2π·ε) (the principal arg: exact while 2π·ε·τ < π).
// A point where H is 0 or not finite keeps the previous value.
void deriveDelay(const GroupResponses::Curve* c, const GroupResponses::Curve* s, Derived& d, uint16_t ch) {
  if (c == nullptr || s == nullptr || c->h.size() != s->h.size()) return d.clear();
  if (c->version == d.version && s->version == d.version2 && d.ch == ch) return;
  d.version = c->version;
  d.version2 = s->version;
  d.ch = ch;
  d.kind = c->kind == graph::ResponseKind::Unavailable || s->kind == graph::ResponseKind::Unavailable ? graph::ResponseKind::Unavailable
           : c->kind == graph::ResponseKind::Approximate || s->kind == graph::ResponseKind::Approximate ? graph::ResponseKind::Approximate
                                                                                                         : graph::ResponseKind::Exact;
  d.v.resize(c->points());
  const std::vector<double>& f = gridOf(d.v.size()).hz;
  const std::vector<double>& g = gridOf(d.v.size()).shifted;
  float last = 0.0f;
  for (uint32_t k = 0; k < d.v.size(); ++k) {
    const std::complex<double> a = laneAt(*c, k, ch), b = laneAt(*s, k, ch);
    const std::complex<double> r = b * std::conj(a);
    const double ms = -std::arg(r) / (2.0 * std::numbers::pi * (g[k] - f[k])) * 1000.0;
    d.v[k] = last = std::isfinite(ms) && std::norm(r) > 0.0 ? static_cast<float>(ms) : last;
  }
}

// Phase in degrees: wrapped to (−180°, 180°], or unwrapped — each step's turn count from the group delay `tau` (ms per
// grid point, trapezoid over the step; the phase step between neighbours can be many turns), or without `tau` the
// principal step.
void derivePhase(const GroupResponses::Curve* c, bool unwrap, const Derived* tau, Derived& d, uint16_t ch) {
  if (c == nullptr || (unwrap && (tau == nullptr || !tau->valid()))) return d.clear();
  const uint64_t key = c->version * 2 + (unwrap ? 1 : 0), key2 = unwrap ? tau->version2 : 0;
  if (key == d.version && key2 == d.version2 && d.ch == ch) return;
  d.version = key;
  d.version2 = key2;
  d.ch = ch;
  d.kind = c->kind;
  d.v.resize(c->points());
  const auto n = static_cast<uint32_t>(d.v.size());
  constexpr double kPi = std::numbers::pi;
  if (!unwrap) {
    for (uint32_t k = 0; k < n; ++k) d.v[k] = static_cast<float>(std::arg(laneAt(*c, k, ch)) * 180.0 / kPi);
    return;
  }
  const std::vector<double>& f = gridOf(n).hz;
  double prev = std::arg(laneAt(*c, 0, ch)), acc = prev;
  d.v[0] = static_cast<float>(acc * 180.0 / kPi);
  for (uint32_t k = 1; k < n; ++k) {
    const double a = std::arg(laneAt(*c, k, ch));
    const double principal = std::remainder(a - prev, 2.0 * kPi);
    const double predicted = -2.0 * kPi * (f[k] - f[k - 1]) * 0.5 * (tau->v[k - 1] + tau->v[k]) * 1e-3;
    const double turns = std::isfinite(predicted) ? std::round((predicted - principal) / (2.0 * kPi)) : 0.0;
    acc += principal + 2.0 * kPi * turns;
    prev = a;
    d.v[k] = static_cast<float>(acc * 180.0 / kPi);
  }
}

// The knob position of `b` that gives `units` (a value block's curve: Hz, dB through its output conversion, Q).
double positionOf(PanelTarget& t, const doc::Binding& b, double units) {
  const BoundInfo& i = t.info(b);
  if (!i.valid) return t.position(b);
  return std::clamp(dsp::curvePosition(i.curve, dsp::curveOutput(i.curve, units), t.position(b)), 0.0, 1.0);
}

// A small chip (a toggle / chooser drawn on a display): on → tinted.
void chip(ui::FacePainter& p, const ui::Theme& th, const Rect& r, std::string_view text, bool on, bool hot) {
  p.roundedRect(r, 2.5f, on ? ui::mulAlpha(th.device.response, 0.22f) : ui::mulAlpha(th.device.display, 0.85f));
  outlineRect(p, r, 2.5f, 0.8f, on ? ui::mulAlpha(th.device.response, 0.7f) : ui::mulAlpha(th.device.responseGrid, hot ? 4.0f : 2.5f));
  p.text({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}, text, 6.0f, on ? th.device.response : th.device.displayText);
}

bool inside(const Rect& r, Vec2 l) noexcept { return l.x >= r.x0 && l.x <= r.x1 && l.y >= r.y0 && l.y <= r.y1; }

// ---- response ------------------------------------------------------------------------------------------------------

constexpr std::array<std::string_view, 2> kResponseSlots = {"signal", "input"};
constexpr std::array<std::string_view, 1> kValueSlot = {"value"};
constexpr double kZooms[] = {6.0, 12.0, 24.0, 48.0};

class ResponseDisplay final : public Element, public StripPart {
public:
  using Element::Element;

  bool interactive() const noexcept override { return true; }
  ui::Cursor cursor() const noexcept override {
    if (drag_.on) return ui::Cursor::Move;
    if (hover_ >= 0 || hoverChip_ >= 0) return ui::Cursor::Pointer;
    return ui::Cursor::Inherit;  // FD.13: the plot between the bands is the host's (a block: its move cursor)
  }

  // bug-mod-ghost: the SILHOUETTE. In the ghost pass t.responses() holds the driven controls where live modulation has
  // them (GroupResponses::usePositions), so the same total, evaluated there, is the modulated response: drawn
  // translucent over the solid curve (at the knobs), with each band's node where the modulation has it. Its own derived
  // curves: the solid ones stay as they are (re-derived only when an evaluation is new).
  void paintGhost(ui::FacePainter& p, const ElementEnv& env) override {
    PanelTarget& t = *env.target;
    GroupResponses* r = t.responses();
    if (r == nullptr || binding() == nullptr || env.theme == nullptr) return;
    const uint16_t lane = laneOf(t);
    paintGhostStrips(p, *env.theme, *r, lane);  // BR.A: the phase and delay areas follow the modulation too
    if (!area_[kMag].open) return;
    const ui::Theme& th = *env.theme;
    const Grid& gr = *grid_;
    const uint32_t act = shown_.active;
    deriveDb(shown_.total(*r, act, gr.hz, gr.key), ghostTotal_, lane);
    const Span& A = area_[kMag];
    ui::DrawList& dl = p.drawList();
    dl.pushClip(devRect(p, A));
    const Rgba m = th.device.response;
    if (ghostTotal_.valid()) {
      curvePoints(ghostTotal_.v, 0, sizeOf(ghostTotal_), pts_);
      p.fillUnder(pts_, yOf(0.0), ui::mulAlpha(m, 0.30f), ui::mulAlpha(m, 0.04f));
      p.polyline(pts_, 3.0f, ui::mulAlpha(m, 0.25f));
      p.polyline(pts_, 1.3f, m);
    }
    const auto& bands = shown_.bands[act];
    ghostBand_.resize(bands.size());
    for (size_t i = 0; i < bands.size(); ++i) {
      const BandRef& b = *bands[i];
      const bool f = b.freq.bound() && t.ghostPosition(b.freq).has_value();
      const bool g = b.hasGain() && t.ghostPosition(b.gain).has_value();
      if (b.off || (!f && !g && !(b.q.bound() && t.ghostPosition(b.q)))) continue;
      const double ghz = b.freq.bound() ? dsp::evalCurveUnits(t.info(b.freq).curve, std::clamp(t.position(b.freq), 0.0, 1.0)) : b.hz;
      const float x = xOf(ghz);
      float y = yOf(0.0);
      if (b.hasGain()) {
        y = yOf(dsp::evalCurveUnits(t.info(b.gain).curve, std::clamp(t.position(b.gain), 0.0, 1.0)));
      } else {  // on its own modulated curve, as the solid node on its own
        deriveDb(r->curve(b.group, gr.hz, gr.key), ghostBand_[i], lane);
        if (ghostBand_[i].valid()) y = std::clamp(yOf(nearest(ghostBand_[i], x)), A.y0 + 4.0f, A.y1 - 4.0f);
      }
      const Rgba col = bandColour(b.index);
      p.disc({x, y}, 5.4f, th.device.display);
      p.disc({x, y}, 4.4f, col);
    }
    dl.popClip();
  }

  // BR.A: the silhouette on the phase and delay areas — the active chain's total at the ghost positions, derived as the
  // solid ones are (the delay from the shifted grid's second evaluation, which also gives an unwrapped phase its turns)
  // and drawn translucent on the solid curves' scales (as laid out by the last live paint).
  // FD.10: the lane the target's controls show (ViewContext::laneTab), 0 for All: the channel the curves are drawn of.
  // SL.2: the lane's CHANNEL on the module's cable (PanelTarget::laneChannelShown: stereo lane k is channels 2k, 2k + 1
  // with the same control values, drawn by its left) — not the lane index.
  static uint16_t laneOf(const PanelTarget& t) { return static_cast<uint16_t>(t.laneChannelShown().value_or(0)); }
  void paintGhostStrips(ui::FacePainter& p, const ui::Theme& th, GroupResponses& r, uint16_t lane) {
    const bool phase = area_[kPhase].open, delay = area_[kDelay].open;
    if (!phase && !delay) return;
    const uint32_t act = shown_.active;
    const Grid& gr = *grid_;
    const GroupResponses::Curve* tot = shown_.total(r, act, gr.hz, gr.key);
    if (phase && !unwrap_) derivePhase(tot, false, nullptr, ghostPhase_, lane);
    if (delay || (phase && (unwrap_ || turnsFast(ghostPhase_)))) deriveDelay(tot, tot != nullptr ? shown_.total(r, act, gr.shifted, gr.shiftedKey) : nullptr, ghostDelay_, lane);
    else ghostDelay_.clear();
    if (phase && unwrap_) derivePhase(tot, true, &ghostDelay_, ghostPhase_, lane);
    const Rgba m = th.device.response;
    auto draw = [&](int32_t a, const Derived& d) {
      if (!d.valid()) return;
      const Span& A = area_[a];
      ui::DrawList& dl = p.drawList();
      dl.pushClip(devRect(p, A));
      const bool wrapped = a == kPhase && !unwrap_;
      forRuns(d.v, wrapped, wrapped ? denseSteps(ghostDelay_, dense_) : nullptr, [&](uint32_t x0, uint32_t x1) {
        stripPoints(d.v, x0, x1, A, a == kDelay, pts_);
        p.polyline(pts_, 3.0f, ui::mulAlpha(m, 0.25f));
        p.polyline(pts_, 1.3f, m);
      }, [](float) {}, [&](uint32_t k0, uint32_t k1) { paintDense(p, A, pointX(k0, d.v.size()), pointX(k1, d.v.size()), ui::mulAlpha(m, 0.5f), nullptr); });
      dl.popClip();
    };
    if (phase) draw(kPhase, ghostPhase_);
    if (delay) draw(kDelay, ghostDelay_);
  }

  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    if (!env.hovered && !drag_.on) hover_ = -1, hoverChip_ = -1;
    layout(t);
    zoom_ = t.viewValue(id(), "zoom", 24.0);
    wide_ = desc_.w * p.transform().scale;
    refresh(t);
    syncReach(t);
    probe_.seen(MetaFace::clockNow());  // VS.11: as the spectra: the paint takes the taps, a poll does not
    busy_ = true;
    (void)pollShares(t);
    busy_ = false;
    for (int32_t a = 0; a < kAreas; ++a) {
      if (!area_[a].open) {
        paintBar(p, th, a);
        continue;
      }
      if (a == kMag) paintMagnitude(p, th, t);
      else if (a == kPhase) paintPhase(p, th, t);
      else paintDelay(p, th, t);
    }
  }

  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    using K = FacePointer::Kind;
    layout(t);
    refresh(t);
    const bool inMag = area_[kMag].open && e.local.y >= area_[kMag].y0 && e.local.y <= area_[kMag].y1;
    switch (e.kind) {
      case K::Move: {
        if (drag_.on) {
          dragTo(e, t);
          return true;
        }
        const int32_t c = chipAt(e.local), n = c < 0 && inMag ? nodeAt(e.local, e.pxPerUnit) : -1;
        const bool changed = n != hover_ || c != hoverChip_;
        hover_ = n;
        hoverChip_ = c;
        return changed;
      }
      case K::Down: {
        endWheel(t);
        if (const int32_t c = chipAt(e.local); c >= 0 && e.button == ui::PointerButton::Left) {
          toggleChip(c, t);
          return true;
        }
        if (!inMag) return false;
        const int32_t n = nodeAt(e.local, e.pxPerUnit);
        if (e.button == ui::PointerButton::Right) {
          if (n < 0) return false;
          select(n, t);
          openMenu(n, e, t);
          return true;
        }
        if (e.button != ui::PointerButton::Left) return false;
        if (n >= 0) {
          const BandRef& b = band(n);
          select(n, t);
          if (e.clicks >= 2) {
            if (b.painted && b.hasGain()) t.reset(b.gain);  // (0 dB would be the end of its strokes: the target says so)
            else if (b.hasGain()) t.setOnce(b.gain, positionOf(t, b.gain, 0.0), "Reset Band Gain");
            return true;
          }
          drag_ = {};
          drag_.on = true;
          drag_.band = n;
          drag_.way.press(e.device);
          drag_.start = drag_.at = nodePos(b);
          drag_.q.press(e.device, b.q.bound() ? t.position(b.q) : 0.0);
          t.begin(b.freq, "Move Band");
          return true;
        }
        if (e.clicks >= 2 && shown_.eq) {
          addAt(e.local, t);
          return true;
        }
        // FD.13 (user 2026-12-05: "I can't seem to grab an EQ"): a press on the plot where there is no band leaves the
        // band selection and goes on to the host — on a block, a grab of the block (the plot is most of an EQ's face).
        t.selectGroup({});
        return false;
      }
      case K::Up:
        if (!drag_.on) return false;
        drag_.on = false;
        t.end();
        return true;
      case K::Wheel: return inMag && wheel(e, t);
      case K::Leave: {
        const bool changed = hover_ >= 0 || hoverChip_ >= 0;
        hover_ = hoverChip_ = -1;
        return changed;
      }
    }
    return false;
  }
  bool dragging() const noexcept override { return drag_.on; }

  // ---- MD.4: the nodes are CONTROLS (their band's Frequency and Gain): a cable dropped on a node drives its Frequency,
  // a Depth cable's range shows on the node (the group panel's rings: Element::depthTrackFor) — the Frequency's as a
  // band under the node along the plot's x (the knob's own travel: x = the Frequency knob's position), the Gain's as a
  // ring round it. As of the last layout (paint / pointer).
  static constexpr float kNodeHalf = 6.0f;
  void visitControls(const ControlVisitor& fn) const override {
    if (!area_[kMag].open) return;
    for (const auto& ref : shown_.bands[shown_.active]) {
      const BandRef& b = *ref;
      const Vec2 c = nodePos(b);
      if (c.y < area_[kMag].y0 || c.y > area_[kMag].y1) continue;
      const Rect r{c.x - kNodeHalf, c.y - kNodeHalf, c.x + kNodeHalf, c.y + kNodeHalf};
      if (b.freq.bound()) fn(b.freq, r);
      if (b.hasGain()) fn(b.gain, r);
    }
  }
  const doc::Binding* controlAt(Vec2 local) const override {
    const bool inMag = area_[kMag].open && local.y >= area_[kMag].y0 && local.y <= area_[kMag].y1;
    if (const int32_t n = inMag ? nodeAt(local, 1.0f) : -1; n >= 0) {
      const BandRef& b = band(n);
      if (b.freq.bound()) return &b.freq;
      if (b.hasGain()) return &b.gain;
    }
    return Element::controlAt(local);
  }
  std::optional<ControlAnchor> anchorFor(const doc::Binding& want, bool shownOnly) const override {
    if (area_[kMag].open)
      for (const auto& ref : shown_.bands[shown_.active])
        if ((ref->freq.bound() && ref->freq == want) || (ref->hasGain() && ref->gain == want))
          return ControlAnchor{nodePos(*ref), kNodeHalf, 0.0f};
    return Element::anchorFor(want, shownOnly);
  }
  std::optional<ControlAnchor> itemAnchor(doc::DeviceId band) const override {  // VS.45: the node of a band whose column is not shown
    const std::optional<Vec2> c = area_[kMag].open && band.valid() ? nodeOf(band) : std::nullopt;
    return c ? std::optional<ControlAnchor>(ControlAnchor{*c, kNodeHalf, 0.0f}) : std::nullopt;
  }
  std::optional<DepthTrack> depthTrackFor(const doc::Binding& b, const Rect& r) const override {
    for (const auto& ref : shown_.bands[shown_.active])
      if (ref->freq.bound() && ref->freq == b) {
        const float y = (r.y0 + r.y1) * 0.5f;
        return DepthTrack::linear({0.0f, y}, {desc_.w, y}, {0.0f, 1.0f}, kNodeHalf + 2.5f).clipTo({0.0f, 0.0f, desc_.w, desc_.h});
      }
    return Element::depthTrackFor(b, r);
  }
  void cancelDrag(PanelTarget& t) override {
    if (!drag_.on) return;
    drag_.on = false;
    t.cancel();
  }
  void endWheel(PanelTarget& t) override {
    if (!wheel_) return;
    wheel_ = false;
    t.end();
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override {
    if (!e.down || (e.mods & ui::mod::kChordMask) != 0) return false;
    if (e.key != ui::key::kDelete && e.key != ui::key::kBackspace) return false;
    uint32_t chain = 0;
    const BandRef* b = shown_.find(t.selectedGroup(), &chain);
    if (b == nullptr || !shown_.eq || chain != shown_.active) return false;
    const doc::DeviceId g = b->group;
    t.selectGroup({});
    t.run([g](const doc::Project& p, doc::IdSource& ids) { return doc::ops::removeBand(p, ids, g); });
    return true;
  }
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override {
    title = shown_.eq ? "EQ Response" : "Response";
    body = "The analytic response of " + (shown_.eq ? std::string("the chain being edited") : std::string("the group")) +
           ": magnitude, phase and group delay, each opened or closed by its title chip (MAG, PHASE, DELAY).";
    if (shown_.eq) body += " Double-click: add a band.";
    if (hoverChip_ == kOpenChip) title = "Open in the Visualizer", body = "Opens the Visualizer on this EQ: its bands as lines on the sound of the track.";
    if (!shown_.bands[shown_.active].empty())
      body += " Drag a node: frequency and gain (Q for cuts and pass filters; Shift: fine). Wheel: Q, Alt + wheel: stages. "
              "Double-click a node: 0 dB. Right-click: type, stages, bypass, solo, delete.";
    const auto& bands = shown_.bands[shown_.active];
    if (std::any_of(bands.begin(), bands.end(), [](const auto& b) { return b->painted; }))
      body += " A small node is a painted band: it goes where its strokes have it at the playhead, and is faint at 0 dB where they do "
              "nothing. Dragging it changes all of its strokes together.";
    (void)t;
  }

  // ---- the analyser ----
  VoiceTapReader* voiceReader(PanelTarget& t) const override {
    reader_.feed = spectrumOn(t) ? feedOf(t, 0) : nullptr;
    if (reader_.feed == nullptr && area_[kMag].open)
      for (const auto& b : shown_.bands[shown_.active])
        if (b->share.bound() && !b->off && reader_.feed == nullptr) reader_.feed = t.signalFeed(b->share);
    return reader_.feed != nullptr ? &reader_ : nullptr;
  }
  // AQ.9: the feeds are held while it is painted: the paint takes them, a poll does not (a folded EQ in a panel kept
  // both spectra computed).
  bool pollVoices(PanelTarget& t) override {
    if (out_.feed() == nullptr && !sharesHeld()) return false;
    const double now = MetaFace::clockNow();
    const PaintProbe::Seen seen = probe_.poll(now);
    if (seen == PaintProbe::Seen::Hidden) {
      letGo();
      return false;
    }
    busy_ = true;
    const bool moved = pollShares(t);  // VS.11
    if (!spectrumOn(t)) {
      letGoSpectra();
      busy_ = false;
      return moved || seen == PaintProbe::Seen::Ask;
    }
    syncFeeds(t);
    bool changed = out_.frame(now, true) || moved;
    if (in_.feed() != nullptr) changed = in_.frame(now, true) || changed;
    busy_ = false;
    return changed || seen == PaintProbe::Seen::Ask;
  }
  void bind(PanelTarget& /*t*/, FaceHost* host) override { host_ = host; }
  void setShown(bool shown) override {
    if (!shown) letGo();
  }
  void stillShown() override { probe_.seen(MetaFace::clockNow()); }
  // VS.53: the area of its strokes is worked out a step at a time, between the paints: it is drawn anew when it is there.
  bool ticking() const noexcept override { return reachRead_ || (reach_ != nullptr && reach_->busy()); }
  bool frameTick(PanelTarget& t) override { return workReach(t); }
  bool animating() const noexcept override {
    if (out_.feed() != nullptr && out_.feed()->live()) return true;
    const auto& v = shown_.bands[shown_.active];
    return std::any_of(v.begin(), v.end(), [](const auto& b) { return b->applied.live(); });
  }

  // Tests.
  void showShare(doc::DeviceId band, float share) {  // VS.11: as if its tap said so
    for (const auto& v : shown_.bands)
      for (const auto& b : v)
        if (b->group == band) b->applied.showForTest(share);
  }
  float nowDb(float x) const {
    if (!nowTotal_.valid()) return std::numeric_limits<float>::quiet_NaN();
    return nearest(nowTotal_, x);
  }
  void drawAllPoints(bool all) noexcept { allPoints_ = all; }
  void evaluateAllPoints(bool all) noexcept { allEvaluated_ = all; }  // PL.2
  void showSpectrum(devices::SpectrumSnapshot s) { out_.setShownForTest(std::move(s), 256.0f); }
  float drawnDb(float x) const {
    const Derived& d = total_[shown_.active];
    if (!d.valid()) return std::numeric_limits<float>::quiet_NaN();
    return nearest(d, x);
  }
  std::optional<test::Reach> reach(float x) const {  // VS.53
    if (reach_ == nullptr || reach_->low().empty()) return std::nullopt;
    const auto k = static_cast<size_t>(std::lround(std::clamp(x / desc_.w, 0.0f, 1.0f) * (StrokeReach::kPlaces - 1)));
    return test::Reach{reach_->low()[k], reach_->high()[k], reachFill_};
  }
  const StrokeReach* reachWork() const noexcept { return reach_.get(); }
  float ghostPhase(float x) const {  // BR.A
    if (!ghostPhase_.valid()) return std::numeric_limits<float>::quiet_NaN();
    return nearest(ghostPhase_, x);
  }
  float ghostDb(float x) const {
    if (!ghostTotal_.valid()) return std::numeric_limits<float>::quiet_NaN();
    return nearest(ghostTotal_, x);
  }
  float pointX(size_t k, size_t of = kPoints) const noexcept { return desc_.w * static_cast<float>(k) / static_cast<float>(of - 1); }
  size_t points() const noexcept { return grid_->hz.size(); }  // PL.2
  std::optional<Vec2> nodeOf(doc::DeviceId g) const {
    for (const auto& b : shown_.bands[shown_.active])
      if (b->group == g) return nodePos(*b);
    return std::nullopt;
  }
  float yOfDb(double db) const noexcept { return yOf(db); }
  bool series() const noexcept { return shown_.series[shown_.active]; }
  // EQ.4d: the areas (as laid out in the last paint / pointer event), the phase and delay areas' values and scales.
  test::ResponseArea areaOf(int32_t a) const noexcept { return {area_[a].open, area_[a].y0, area_[a].y1}; }
  bool unwrapped(const PanelTarget& t) const { return unwrapOn(t); }
  float stripAt(int32_t a, float x) const {
    const Derived& d = a == kPhase ? phaseTotal_ : delayTotal_;
    if (!d.valid()) return std::numeric_limits<float>::quiet_NaN();
    return nearest(d, x);
  }
  std::pair<double, double> stripScale(int32_t a) const noexcept {
    return a == kPhase ? std::pair<double, double>{phaseLo_, phaseHi_} : std::pair<double, double>{delayLo_, delayHi_};
  }
  float delayY(double ms) const noexcept { return yOfDelay(ms); }
  const std::vector<float>& wraps() const noexcept { return wraps_; }
  const std::vector<std::pair<float, float>>& denseSpans() const noexcept { return denseSpans_; }
  Vec2 chipCentre(int32_t c) const noexcept {
    const Rect r = chipRect(c);
    return {(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f};
  }

private:
  struct Reader final : VoiceTapReader {
    devices::SpectrumFeed* feed = nullptr;
    uint32_t read(std::span<FaceVoice>) override { return 0; }
    uint64_t serial() const noexcept override { return 0; }
    bool live() const noexcept override { return feed != nullptr && feed->live(); }
  };
  struct Drag {
    bool on = false;
    int32_t band = -1;
    ui::FineDrag way;
    Vec2 start{0.0f, 0.0f}, at{0.0f, 0.0f};  // the node's place where `way` begins, and now
    ui::FineValue q;
  };

  // ---- view state and the areas ----
  enum : int32_t { kMag = 0, kPhase = 1, kDelay = 2, kAreas = 3 };
  static constexpr float kGap = 2.0f, kBar = 15.0f;          // between areas; a closed area's bar
  static constexpr float kWeight[kAreas] = {3.0f, 1.0f, 1.0f};  // how the open areas share the height
  static constexpr std::string_view kOpenKey[kAreas] = {"magnitude", "phase", "delay"};
  static constexpr double kOpenDefault[kAreas] = {1.0, 1.0, 0.0};
  struct Span {
    float y0 = 0.0f, y1 = 0.0f;
    bool open = false;
  };
  bool areaOpen(const PanelTarget& t, int32_t a) const { return t.viewValue(id(), kOpenKey[a], kOpenDefault[a]) >= 0.5; }
  bool spectrumOn(const PanelTarget& t) const { return areaOpen(t, kMag) && t.viewValue(id(), "spectrum", 1.0) >= 0.5; }
  bool inputOn(const PanelTarget& t) const { return binding(1) != nullptr && t.viewValue(id(), "input", 0.0) >= 0.5; }
  bool unwrapOn(const PanelTarget& t) const { return t.viewValue(id(), "unwrap", 0.0) >= 0.5; }
  // The areas top to bottom: a closed one a bar, the open ones sharing the rest by kWeight (the element keeps its size).
  void layout(const PanelTarget& t) {
    open_ = shown_.eq && desc_.w >= kOpenMinW && t.hasVisualizer();
    float free = desc_.h - kGap * (kAreas - 1), weights = 0.0f;
    for (int32_t a = 0; a < kAreas; ++a) {
      area_[a].open = areaOpen(t, a);
      if (area_[a].open) weights += kWeight[a];
      else free -= kBar;
    }
    float y = 0.0f;
    for (int32_t a = 0; a < kAreas; ++a) {
      const float h = area_[a].open ? std::max(free, 0.0f) * kWeight[a] / weights : kBar;
      area_[a].y0 = y;
      area_[a].y1 = y + h;
      y += h + kGap;
    }
  }
  // Chips: 0 SPEC, 1 IN, 2 the dB zoom (on the magnitude area), 3 / 4 / 6 the areas' titles (MAG, PHASE, DELAY: open /
  // close; a closed area's whole bar), 5 WRAP / UNWRAP (on the phase area). test::ResponseChip names them.
  static int32_t titleChip(int32_t a) noexcept { return a == kMag ? 3 : a == kPhase ? 4 : 6; }
  Rect chipRect(int32_t c) const noexcept {
    if (c == kOpenChip) return openRect();
    if (c >= 3) {
      const int32_t a = c == 3 ? kMag : c == 6 ? kDelay : kPhase;
      const float y0 = area_[a].y0 + 3.0f, y1 = area_[a].y0 + 12.0f;
      if (c == 5) return {32.0f, y0, 62.0f, y1};
      return {3.0f, y0, c == 3 ? 23.0f : 29.0f, y1};
    }
    // From the right of the magnitude area: the zoom, IN, SPEC.
    const float wz = 20.0f, wi = 13.0f, ws = 20.0f, y0 = area_[kMag].y0 + 3.0f, y1 = area_[kMag].y0 + 13.0f, r = desc_.w - 3.0f;
    if (c == 2) return {r - wz, y0, r, y1};
    if (c == 1) return {r - wz - 3.0f - wi, y0, r - wz - 3.0f, y1};
    const float x1 = binding(1) != nullptr ? r - wz - wi - 6.0f : r - wz - 3.0f;
    return {x1 - ws, y0, x1, y1};
  }
  // VS.11: chip 7, the button that opens the Visualizer: left of the row above, where the readout still has its room.
  static constexpr int32_t kOpenChip = 7;
  static constexpr float kOpenMinW = 250.0f;
  Rect openRect() const noexcept {
    const Rect r = chipRect(0);
    return {r.x0 - 16.0f, r.y0, r.x0 - 3.0f, r.y1};
  }
  int32_t chipAt(Vec2 l) const noexcept {
    for (int32_t a = 0; a < kAreas; ++a) {
      const Span& s = area_[a];
      if (!s.open) {
        if (l.y >= s.y0 && l.y <= s.y1 && l.x >= 0.0f && l.x <= desc_.w) return titleChip(a);
        continue;
      }
      if (inside(chipRect(titleChip(a)), l)) return titleChip(a);
    }
    if (open_ && area_[kMag].open && inside(openRect(), l)) return kOpenChip;
    if (area_[kMag].open)
      for (int32_t c = 0; c < 3; ++c)
        if ((c != 1 || binding(1) != nullptr) && inside(chipRect(c), l)) return c;
    if (area_[kPhase].open && inside(chipRect(5), l)) return 5;
    return -1;
  }
  void toggleChip(int32_t c, PanelTarget& t) {
    if (c == kOpenChip) return t.openVisualizer(shown_.bound);  // VS.11
    if (c == 0) t.setViewValue(id(), "spectrum", t.viewValue(id(), "spectrum", 1.0) >= 0.5 ? 0.0 : 1.0);
    if (c == 1) t.setViewValue(id(), "input", inputOn(t) ? 0.0 : 1.0);
    if (c == 2) {
      const double z = t.viewValue(id(), "zoom", 24.0);
      size_t k = 0;
      while (k < std::size(kZooms) && kZooms[k] <= z + 1e-9) ++k;
      t.setViewValue(id(), "zoom", kZooms[k % std::size(kZooms)]);
    }
    for (int32_t a = 0; a < kAreas; ++a)
      if (c == titleChip(a)) t.setViewValue(id(), kOpenKey[a], areaOpen(t, a) ? 0.0 : 1.0);
    if (c == 5) t.setViewValue(id(), "unwrap", unwrapOn(t) ? 0.0 : 1.0);
    if (!spectrumOn(t)) letGoSpectra();
  }
  // VS.11: what the dynamic bands of the chain shown apply now. True: one moved.
  bool pollShares(PanelTarget& t) {
    const bool open = area_[kMag].open;
    bool moved = false;
    for (uint32_t c = 0; c < 2; ++c)
      for (const auto& b : shown_.bands[c]) {
        if (!b->share.bound()) continue;
        if (open && c == shown_.active && !b->off) moved = b->applied.poll(t, b->share, waker()) || moved;
        else b->applied.release();
      }
    return moved;
  }
  devices::SpectrumFeed* feedOf(PanelTarget& t, size_t slot) const {
    const doc::Binding* b = binding(slot);
    return b != nullptr && b->kind == doc::BindingKind::Signal ? t.signalFeed(*b) : nullptr;
  }
  void letGoSpectra() {
    out_.setFeed(nullptr, {});
    in_.setFeed(nullptr, {});
  }
  void letGo() {
    letGoSpectra();
    for (const auto& v : shown_.bands)
      for (const auto& b : v) b->applied.release();
  }
  bool sharesHeld() const noexcept {  // VS.11
    const auto& v = shown_.bands[shown_.active];
    return std::any_of(v.begin(), v.end(), [](const auto& b) { return b->applied.feed() != nullptr; });
  }
  // Sound after silence: the host polls again (a poll or a paint under way goes on by itself).
  std::function<void()> waker() {
    return [this] {
      if (!busy_ && host_ != nullptr) host_->wakePoll();
    };
  }
  void syncFeeds(PanelTarget& t) {
    if (!styled_) {
      devices::SpectrumPlotStyle s;
      s.bands = s.grid = s.freqLabels = s.dbLabels = false;
      s.floorDb = -90.0f;
      s.ceilDb = -6.0f;
      s.colourFollow = true;  // VZ.2: the EQ's dim analyser keeps its colours on its own window (not −80 … 0 dBFS)
      s.glow = 0.7f;
      s.fill = 0.45f;
      s.alpha = 0.6f;
      s.lineWidth = 1.2f;
      out_.setStyle(s);
      s.glow = 0.0f;
      s.fill = 0.25f;
      s.alpha = 0.28f;
      in_.setStyle(s);
      styled_ = true;
    }
    if (devices::SpectrumFeed* f = feedOf(t, 0); f != out_.feed()) out_.setFeed(f, waker());
    devices::SpectrumFeed* fi = inputOn(t) ? feedOf(t, 1) : nullptr;
    if (fi != in_.feed()) in_.setFeed(fi, waker());
  }

  // ---- geometry ----
  float yOf(double db) const noexcept {
    const float top = area_[kMag].y0 + 6.0f, bot = area_[kMag].y1 - 14.0f, mid = (top + bot) * 0.5f, half = (bot - top) * 0.5f;
    return mid - static_cast<float>(db / zoom_) * half;
  }
  double dbOf(float y) const noexcept {
    const float top = area_[kMag].y0 + 6.0f, bot = area_[kMag].y1 - 14.0f, mid = (top + bot) * 0.5f, half = (bot - top) * 0.5f;
    return (mid - y) / std::max(half, 1e-3f) * zoom_;
  }
  float xOf(double hz) const noexcept { return static_cast<float>(tOfHz(hz)) * desc_.w; }
  void curvePoints(const std::vector<float>& db, uint32_t a, uint32_t b, std::vector<Vec2>& out) const {
    out.resize(b - a);
    const float lo = area_[kMag].y0 - 4.0f, hi = area_[kMag].y1 + 4.0f;
    for (uint32_t k = a; k < b; ++k) out[k - a] = {pointX(k, db.size()), std::clamp(yOf(db[k]), lo, hi)};
  }
  static uint32_t sizeOf(const Derived& d) noexcept { return static_cast<uint32_t>(d.v.size()); }
  // A valid curve's value at its point nearest to x.
  float nearest(const Derived& d, float x) const noexcept {
    return d.v[static_cast<size_t>(std::lround(std::clamp(x / desc_.w, 0.0f, 1.0f) * static_cast<float>(d.v.size() - 1)))];
  }
  // VS.53: where the points lie less than 1.5 px apart a line gets only those it needs, straight in between. Zoomed in, where they lie
  // further apart, it gets all of them: ui::strokeSeries lays a spline through them (from the same 1.5 px on).
  bool thins(const ui::FacePainter& p, uint32_t points) const noexcept {
    return !allPoints_ && desc_.w * p.transform().scale < 1.5f * static_cast<float>(points - 1);
  }
  static void curveLine(ui::FacePainter& p, std::span<const Vec2> pts, bool thinned, float wide, Rgba c) {
    if (thinned) p.polyline(pts, wide, c);
    else p.series(pts, wide, c);
  }
  // The points [a, b) of a curve as its line and its fill need them, into pts_, and their dB into dbs_. Whether they are thinned.
  bool linePoints(const ui::FacePainter& p, const std::vector<float>& db, uint32_t a, uint32_t b) {
    if (!thins(p, static_cast<uint32_t>(db.size()))) {
      curvePoints(db, a, b, pts_);
      dbs_.assign(db.begin() + a, db.begin() + b);
      return false;
    }
    const ui::FaceTransform& ft = p.transform();
    curvePoints(db, a, b, full_);
    for (Vec2& x : full_) x = ft.map(x);
    thinCurve(full_, std::span<const float>(db).subspan(a, b - a), pts_);
    dbs_.resize(pts_.size());
    size_t k = 0;
    for (size_t i = 0; i < pts_.size(); ++i, ++k) {
      while (k + 1 < full_.size() && (full_[k].x != pts_[i].x || full_[k].y != pts_[i].y)) ++k;
      pts_[i] = ft.unmap(pts_[i]);
      dbs_[i] = db[a + k];
    }
    return true;
  }
  const BandRef& band(int32_t i) const { return *shown_.bands[shown_.active][static_cast<size_t>(i)]; }
  // A node: at its gain for the gain types, else on its own curve at its frequency.
  Vec2 nodePos(const BandRef& b, uint32_t chain = ~0u) const {
    const float x = xOf(b.hz);
    if (b.hasGain()) return {x, yOf(b.db)};
    if (chain == ~0u || chain == shown_.active)
      if (b.index < band_.size() && band_[b.index].valid()) {
        // WF.2: between the two points either side (it took the nearest: the node stepped along a steep flank).
        const auto& v = band_[b.index].v;
        const float k = std::clamp(x / desc_.w, 0.0f, 1.0f) * static_cast<float>(v.size() - 1);
        const auto k0 = std::min(static_cast<size_t>(k), v.size() - 2);
        const float db = v[k0] + (v[k0 + 1] - v[k0]) * (k - static_cast<float>(k0));
        return {x, std::clamp(yOf(db), area_[kMag].y0 + 4.0f, area_[kMag].y1 - 4.0f)};
      }
    return {x, yOf(0.0)};
  }
  // A painted band whose strokes do nothing at the playhead: faint, on the 0 dB line, where a dozen of them may lie. Only its dot is
  // taken hold of there: a double click between them still makes a band.
  static bool still(const BandRef& b) noexcept {
    if (!b.painted || b.hasGain()) return b.painted && std::fabs(b.db) < 0.05;
    const std::optional<float> open = doc::bandTypeOpenAt(b.typeV);
    return open && std::fabs(b.hz - *open * kTopHz) < 1e-3;
  }
  int32_t nodeAt(Vec2 l, float pxPerUnit) const {
    const auto& v = shown_.bands[shown_.active];
    for (const bool painted : {false, true}) {  // (the user's own first: painted ones may lie all around it)
      const float r = nodeReach(pxPerUnit);
      int32_t best = -1;
      float bestD = std::numeric_limits<float>::max();
      for (size_t i = 0; i < v.size(); ++i) {
        if (v[i]->painted != painted) continue;
        const Vec2 c = nodePos(*v[i]);
        const float d = (c.x - l.x) * (c.x - l.x) + (c.y - l.y) * (c.y - l.y), near = still(*v[i]) ? 0.4f * r : r;
        if (d <= near * near && d <= bestD) best = static_cast<int32_t>(i), bestD = d;
      }
      if (best >= 0) return best;
    }
    return -1;
  }

  // ---- the model and the curves ----
  // PL.2: the highest Q its curves have now: at the knobs, at the playhead or where modulation has it, a cascade's as much sharper.
  // Infinite where the curves are not those of its bands only.
  double sharpest(const PanelTarget& t) const {
    constexpr double kUnknown = std::numeric_limits<double>::infinity();
    double q = 0.0;
    for (const uint32_t c : {shown_.active, 1 - shown_.active}) {
      if (c != shown_.active && !shown_.split()) continue;
      if (shown_.eq ? !shown_.series[c] : shown_.bands[c].empty()) return kUnknown;
      for (const auto& b : shown_.bands[c]) {
        if (b->off) continue;
        if (!b->q.bound() || !t.info(b->q).valid) return kUnknown;
        double at = std::max(t.position(b->q), t.shownPosition(b->q).value_or(0.0));
        if (const std::optional<double> g = t.ghostPosition(b->q)) at = std::max(at, *g);
        q = std::max(q, dsp::evalCurveUnits(t.info(b->q).curve, std::clamp(at, 0.0, 1.0)) * std::sqrt(static_cast<double>(b->stagesV)));
      }
    }
    return q;
  }
  void refresh(PanelTarget& t) {
    GroupResponses* r = t.responses();
    const doc::Binding* b = binding();
    if (r == nullptr || b == nullptr) {
      total_[0].clear();
      total_[1].clear();
      band_.clear();
      now_.clear();
      nowTotal_.clear();
      waiting_ = false;
      phaseTotal_.clear();
      phaseSel_.clear();
      delayTotal_.clear();
      delaySel_.clear();
      return;
    }
    shown_.sync(r->doc(), b->device);
    for (const auto& v : shown_.bands)
      for (const auto& x : v)
        {  // (each time: the playhead moves them, and re-enabling automation, not the document)
          const auto at = [&](const doc::Binding& c, double own) {
            const std::optional<double> p = !c.bound() ? std::nullopt : x->painted ? std::optional<double>(t.position(c)) : t.shownPosition(c);
            return p ? dsp::evalCurveUnits(t.info(c).curve, *p) : own;
          };
          x->hz = at(x->freq, x->hz0);
          x->db = at(x->gain, x->db0);
        }
    shown_.groups(want_, true);
    if (!r->want(want_)) {  // IS.9: not now: what was derived before stays
      waiting_ = true;
      return;
    }
    waiting_ = r->waiting();  // VS.53
    const uint16_t lane = laneOf(t);
    const bool small = !allPoints_ && !allEvaluated_ && kPxPoints * wide_ <= std::end(kFewPoints)[-1];
    grid_ = &gridFor(wide_, small ? sharpest(t) : std::numeric_limits<double>::infinity());
    const std::vector<double>& hz = grid_->hz;
    const uint64_t key = grid_->key;
    const uint32_t act = shown_.active;
    // Only what an open area draws is derived (a closed area costs nothing).
    if (area_[kMag].open) {
      deriveDb(shown_.total(*r, act, hz, key), total_[act], lane);
      if (shown_.split()) deriveDb(shown_.total(*r, 1 - act, hz, key), total_[1 - act], lane);
      else total_[1 - act].clear();
      const auto& bands = shown_.bands[act];
      band_.resize(bands.size());
      now_.resize(bands.size());
      for (size_t i = 0; i < bands.size(); ++i) {
        const GroupResponses::Curve* c = bands[i]->off ? nullptr : r->curve(bands[i]->group, hz, key);
        deriveDb(c, band_[i], lane);
        deriveNow(c, *bands[i], now_[i], lane);
      }
      deriveNowTotal();
    }
    const bool phase = area_[kPhase].open, delay = area_[kDelay].open, unwrap = phase && unwrapOn(t);
    unwrap_ = unwrap;  // (BR.A: the ghost pass's target has no view state of its own)
    if (!phase && !delay) return;
    // The selected band (of the active chain, on), faint behind the total.
    uint32_t chain = 0;
    const BandRef* sel = shown_.find(t.selectedGroup(), &chain);
    if (sel != nullptr && (chain != act || sel->off)) sel = nullptr;
    if (sel != nullptr) selColour_ = bandColour(sel->index);
    const GroupResponses::Curve* tot = shown_.total(*r, act, hz, key);
    const GroupResponses::Curve* one = sel != nullptr ? r->curve(sel->group, hz, key) : nullptr;
    // The delay (the delay area; the unwrapped phase's turn counts; BR.G: where the wrapped phase turns too fast to draw):
    // the second evaluation, on the shifted grid. It costs as much as the first, and an automated band is evaluated at every frame: not
    // for a wrapped phase that turns too fast nowhere.
    if (phase && !unwrap) {
      derivePhase(tot, false, nullptr, phaseTotal_, lane);
      derivePhase(one, false, nullptr, phaseSel_, lane);
    }
    if (!delay && !unwrap && !turnsFast(phaseTotal_) && !turnsFast(phaseSel_)) {
      delayTotal_.clear();
      delaySel_.clear();
    } else {
      const std::vector<double>& sh = grid_->shifted;
      deriveDelay(tot, tot != nullptr ? shown_.total(*r, act, sh, grid_->shiftedKey) : nullptr, delayTotal_, lane);
      deriveDelay(one, one != nullptr ? r->curve(sel->group, sh, grid_->shiftedKey) : nullptr, delaySel_, lane);
    }
    if (unwrap) {
      derivePhase(tot, true, &delayTotal_, phaseTotal_, lane);
      derivePhase(one, true, &delaySel_, phaseSel_, lane);
    }
  }

  // VS.11: a dynamic band's curve as it is applied now, 1 + s (H - 1) (cleared: it is static). Derived again when the
  // evaluation is a new one or the share moved.
  static void deriveNow(const GroupResponses::Curve* c, const BandRef& b, Derived& d, uint16_t ch) {
    if (c == nullptr || !b.share.bound()) return d.clear();
    const auto s = static_cast<double>(b.applied.now());
    const uint64_t key = 1 + static_cast<uint64_t>(std::lround(s * 65536.0));
    if (c->version == d.version && key == d.version2 && d.ch == ch) return;
    d.version = c->version;
    d.version2 = key;
    d.ch = ch;
    d.kind = c->kind;
    d.v.resize(c->points());
    float last = 0.0f;
    for (uint32_t k = 0; k < d.v.size(); ++k) {
      const double a = std::norm(1.0 + s * (laneAt(*c, k, ch) - 1.0));
      d.v[k] = last = std::isfinite(a) ? static_cast<float>(10.0 * std::log10(std::max(a, 1e-18))) : last;
    }
  }
  // The total of now: the full one less what the dynamic bands of a pure series leave out (cleared: none, or another circuit,
  // whose total cannot be taken apart: its full one is drawn as before).
  void deriveNowTotal() {
    const Derived& full = total_[shown_.active];
    const auto& bands = shown_.bands[shown_.active];
    const bool any = std::any_of(now_.begin(), now_.end(), [](const Derived& d) { return d.valid(); });
    if (!any || !full.valid() || (shown_.eq && !shown_.series[shown_.active])) return nowTotal_.clear();
    nowTotal_.version = full.version;
    nowTotal_.kind = full.kind;
    nowTotal_.v = full.v;
    for (size_t i = 0; i < bands.size(); ++i)
      if (now_[i].valid() && band_[i].valid())
        for (size_t k = 0; k < nowTotal_.v.size(); ++k) nowTotal_.v[k] += now_[i].v[k] - band_[i].v[k];
  }

  // VS.53: how far its strokes take the EQ over the song. A paint says when the document or what is overridden is another one (syncReach);
  // the EQ is read and worked out between the paints, a step of kReachUs a frame (workReach).
  static constexpr double kReachUs = 400.0;
  void syncReach(PanelTarget& t) {
    GroupResponses* r = t.responses();
    if (r == nullptr || !shown_.eq || shown_.split() || !shown_.snap || !area_[kMag].open) {
      dropReach();
      return;
    }
    const std::span<const doc::ParamRef> off = r->overrides();
    const bool rests = reachRate_ == r->sampleRate() && std::equal(off.begin(), off.end(), reachOff_.begin(), reachOff_.end());
    if (reachOf_ == shown_.snap && rests) return;
    if (reachBound_ != shown_.bound) dropReach();
    const doc::Track* track = doc::findDevice(*shown_.snap, shown_.bound).track;
    // (Snapshots share what an edit did not touch: another track's, a fader, a clip has nothing to do with this EQ.)
    const doc::Track* was = reachOf_ != nullptr && track != nullptr ? doc::findTrackPtr(*reachOf_, track->id) : nullptr;
    const bool same = was != nullptr && reachOf_->wires == shown_.snap->wires && (was == track || (was->devices == track->devices && was->lanes == track->lanes));
    reachOf_ = shown_.snap;
    reachBound_ = shown_.bound;
    reachRate_ = r->sampleRate();
    reachOff_.assign(off.begin(), off.end());
    if (!same || !rests) reachRead_ = true;
  }
  void dropReach() noexcept {
    reach_.reset();
    reachOf_ = nullptr;
    reachRead_ = false;
    reachDrawn_ = 0;  // (another one counts its versions from there again)
  }
  // Between the paints; true: the area is another one. One step a frame, whoever asks (the transport, the readout timer, a document that
  // changed): the tree's time is one value for a frame.
  bool workReach(PanelTarget& t) {
    if (!ticking()) return false;
    const ui::Widget* w = host_ != nullptr ? host_->hostWidget() : nullptr;
    if (w != nullptr && w->tree() != nullptr)
      if (const double now = w->tree()->now(); std::exchange(reachNow_, now) == now) return false;
    const auto t0 = std::chrono::steady_clock::now();
    const uint64_t was = reach_ != nullptr ? reach_->version() : 0;
    double left = kReachUs;
    if (reachRead_ && (reach_ == nullptr || !reach_->busy())) {  // (what is begun is ended first: while a knob is dragged there is another document each frame)
      reachRead_ = false;
      GroupResponses* r = t.responses();  // (there: syncReach asked it)
      reachOf_ = r->doc();                // (it may have gone on since the paint)
      reachRate_ = r->sampleRate();
      reachOff_.assign(r->overrides().begin(), r->overrides().end());
      std::vector<doc::PaintEq> eqs;  // it alone
      if (const doc::Track* track = doc::findDevice(*reachOf_, reachBound_).track; track != nullptr && !track->lanes.empty())
        for (const doc::PaintEq& e : r->paintEqs(track->id))
          if (e.id == reachBound_) eqs.push_back(e);
      doc::playKnobs(eqs, reachOff_);
      std::shared_ptr<const doc::PaintEq> eq = eqs.empty() ? nullptr : std::make_shared<const doc::PaintEq>(std::move(eqs.front()));
      if (eq != nullptr && reach_ == nullptr) reach_ = std::make_unique<StrokeReach>();
      if (reach_ != nullptr) (void)reach_->set(std::move(eq), reachRate_);
      left -= std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    }
    if (reach_ != nullptr && left > 0.0) (void)reach_->work(left);
    return reach_ != nullptr && reach_->version() != was;
  }

  // The area between the least and the most, faint, and its edges where it is open. Not scaled down: what is beyond the display's range is
  // cut at its frame. The more of the display it covers, the fainter its fill: all over it says nothing, and only the edges are left.
  void paintReach(ui::FacePainter& p, const ui::Theme& th) {
    if (reach_ == nullptr || reach_->low().empty()) return;
    const std::vector<float>&lo = reach_->low(), &hi = reach_->high();
    constexpr uint32_t n = StrokeReach::kPlaces;
    const ui::FaceTransform& ft = p.transform();
    const bool thinned = thins(p, n);
    const std::array<float, 6> key = {static_cast<float>(zoom_), area_[kMag].y0, area_[kMag].y1, desc_.w, ft.scale, thinned ? 1.0f : 0.0f};
    if (reachDrawn_ != reach_->version() || reachKey_ != key) {
      reachDrawn_ = reach_->version();
      reachKey_ = key;
      reachPts_.resize(2 * size_t{n});
      const auto z = static_cast<float>(zoom_);
      float covered = 0.0f;
      for (uint32_t k = 0; k < n; ++k) {
        const float x = desc_.w * static_cast<float>(k) / (n - 1);
        reachPts_[k] = {x, yOf(hi[k])};
        reachPts_[n + k] = {x, yOf(lo[k])};
        covered += std::clamp(hi[k], -z, z) - std::clamp(lo[k], -z, z);
      }
      const float open = 1.0f - covered / (2.0f * z * static_cast<float>(n));
      reachFill_ = open * open;
      reachIdx_.clear();
      for (uint32_t k = 0; k + 1 < n; ++k)
        if (hi[k] - lo[k] > kReachOpen || hi[k + 1] - lo[k + 1] > kReachOpen)
          for (const uint32_t i : {k, n + k, k + 1, n + k, n + k + 1, k + 1}) reachIdx_.push_back(i);
      // The edges, where it is open: as linePoints().
      reachEdge_.clear();
      reachEdges_.clear();
      for (uint32_t k = 0; k < n;) {
        while (k < n && hi[k] - lo[k] <= kReachOpen) ++k;
        uint32_t e = k;
        while (e < n && hi[e] - lo[e] > kReachOpen) ++e;
        if (e - k > 1)
          for (const uint32_t side : {0u, n}) {
            if (thinned) {
              ui::PxPolyline line(pts_);
              for (uint32_t i = side + k; i < side + e; ++i) line.add({reachPts_[i].x * ft.scale, reachPts_[i].y * ft.scale});
              line.finish();
              for (const Vec2 x : pts_) reachEdge_.push_back({x.x / ft.scale, x.y / ft.scale});
            } else {
              reachEdge_.insert(reachEdge_.end(), reachPts_.begin() + side + k, reachPts_.begin() + side + e);
            }
            reachEdges_.push_back(reachEdge_.size());
          }
        k = e;
      }
    }
    const Rgba c = th.device.response;
    reachCols_.assign(reachPts_.size(), ui::mulAlpha(c, kReachFill * reachFill_));
    p.mesh(reachPts_, reachCols_, reachIdx_);
    size_t from = 0;
    for (const size_t to : reachEdges_) {
      curveLine(p, std::span<const Vec2>(reachEdge_).subspan(from, to - from), thinned, 0.8f, ui::mulAlpha(c, kReachEdge));
      from = to;
    }
  }

  // ---- the areas ----
  Rect devRect(const ui::FacePainter& p, const Span& a) const noexcept {
    const ui::FaceTransform& tr = p.transform();
    return {tr.origin.x, tr.origin.y + a.y0 * tr.scale, tr.origin.x + desc_.w * tr.scale, tr.origin.y + a.y1 * tr.scale};
  }
  void paintBar(ui::FacePainter& p, const ui::Theme& th, int32_t a) {
    const Span& s = area_[a];
    paintPlate(p, th, desc_.w, s.y0, s.y1, false);
    chip(p, th, chipRect(titleChip(a)), a == kMag ? "MAG" : a == kPhase ? "PHASE" : "DELAY", false, hoverChip_ == titleChip(a));
    outlineRect(p, {0.5f, s.y0 + 0.5f, desc_.w - 0.5f, s.y1 - 0.5f}, 4.0f, 1.0f, ui::mulAlpha(th.device.responseGrid, 1.6f));
  }

  void paintMagnitude(ui::FacePainter& p, const ui::Theme& th, PanelTarget& t) {
    const Span& A = area_[kMag];
    const float w = desc_.w;
    ui::DrawList& dl = p.drawList();
    const Rect dev = devRect(p, A);
    paintPlate(p, th, w, A.y0, A.y1);
    dl.pushClip(dev);
    // The analyser behind: the output, the input dimmed.
    if (spectrumOn(t)) {
      probe_.seen(MetaFace::clockNow());
      busy_ = true;
      syncFeeds(t);
      devices::SpectrumAxis ax{dev.x0, dev.x1, static_cast<float>(kAxisHz), static_cast<float>(kTopHz)};
      if (inputOn(t) && in_.feed() != nullptr) {
        in_.wake();
        in_.paintSpectrum(dl, dev, ax, p.transform().scale);
      }
      out_.wake();
      out_.paintSpectrum(dl, dev, ax, p.transform().scale);
      busy_ = false;
    }
    // dB rules.
    const auto y = [this](double db) { return yOf(db); };
    paintDbRules(p, th, w, zoom_, y);
    const float y0 = yOf(0.0);
    paintReach(p, th);
    // The inactive chain's total, translucent behind.
    if (shown_.split()) {
      const Derived& o = total_[1 - shown_.active];
      if (o.valid()) {
        const bool thinned = linePoints(p, o.v, 0, sizeOf(o));
        curveLine(p, pts_, thinned, 1.2f, ui::mulAlpha(th.device.response, 0.35f));
      }
    }
    // Each band's own curve, faint, filled toward 0 dB.
    const auto& bands = shown_.bands[shown_.active];
    if (bands.size() > 1 || !shown_.eq)
      for (size_t i = 0; i < bands.size() && i < band_.size(); ++i) {
        if (!band_[i].valid() || bands[i]->off) continue;
        if (now_[i].valid()) {  // VS.11: the most it does, faint; below as it is now
          const bool thinned = linePoints(p, band_[i].v, 0, sizeOf(band_[i]));
          curveLine(p, pts_, thinned, 0.9f, ui::mulAlpha(bandColour(bands[i]->index), 0.3f));
        }
        const Derived& d = now_[i].valid() ? now_[i] : band_[i];
        uint32_t a = 0, b = 0;
        if (!bandSpan(d.v, a, b)) continue;
        (void)linePoints(p, d.v, a, b);
        const Rgba c = bandColour(bands[i]->index);
        const bool sel = bands[i]->group == t.selectedGroup();
        p.fillUnder(pts_, y0, ui::mulAlpha(c, bandFill(sel)), ui::mulAlpha(c, kBandFill0));
        paintBandLine(p, pts_, dbs_, c, sel, dev_, cols_);
      }
    // The total.
    if (nowTotal_.valid()) {  // VS.11: with every dynamic band at its Gain, faint; below as it is now
      const bool thinned = linePoints(p, total_[shown_.active].v, 0, sizeOf(total_[shown_.active]));
      curveLine(p, pts_, thinned, 1.0f, ui::mulAlpha(th.device.response, 0.4f));
    }
    const Derived& tot = nowTotal_.valid() ? nowTotal_ : total_[shown_.active];
    if (tot.valid()) {
      const bool thinned = linePoints(p, tot.v, 0, sizeOf(tot));
      const Rgba m = th.device.response;
      p.fillUnder(pts_, y0, ui::mulAlpha(m, kTotalFill), ui::mulAlpha(m, kTotalFill0));
      if (tot.kind == graph::ResponseKind::Approximate) {
        p.dashed(pts_, 1.5f, 4.0f, 3.0f, m);
      } else {
        paintTotalLine(p, pts_, m, thinned);
      }
    }
    if (const std::string s = unknownText(tot); !s.empty()) p.text({w * 0.5f, A.y0 + 12.0f}, s, 6.5f, th.device.displayText);
    paintNodes(p, th, t);
    // dB labels on the right, frequency labels along the bottom.
    paintDbLabels(p, th, w, zoom_, y);
    paintFreqLabels(p, th, w, A.y1 - 5.5f, 5.8f);
    paintReadout(p, th, t);
    // The chips.
    if (open_) {  // VS.11: a window with columns of sound in it
      const Rect r = openRect();
      chip(p, th, r, "", false, hoverChip_ == kOpenChip);
      const Rgba c = hoverChip_ == kOpenChip ? th.device.response : th.device.displayText;
      constexpr float kBars[4] = {0.45f, 0.9f, 0.65f, 0.3f};
      for (int32_t k = 0; k < 4; ++k) {
        const float x = r.x0 + 3.2f + 2.2f * static_cast<float>(k), h = (r.y1 - r.y0 - 4.0f) * kBars[k];
        p.line({x, r.y1 - 2.0f}, {x, r.y1 - 2.0f - h}, 1.2f, c);
      }
    }
    chip(p, th, chipRect(3), "MAG", true, hoverChip_ == 3);
    for (int32_t c = 0; c < 3; ++c) {
      const bool on = c == 0 ? spectrumOn(t) : c == 1 ? inputOn(t) : true;
      std::string label = c == 0 ? "SPEC" : c == 1 ? "IN" : fmt("\xC2\xB1%.0f", zoom_);
      if (c == 1 && binding(1) == nullptr) continue;
      chip(p, th, chipRect(c), label, on && (c != 1 || spectrumOn(t)), hoverChip_ == c);
    }
    dl.popClip();
    outlineRect(p, {0.5f, A.y0 + 0.5f, w - 0.5f, A.y1 - 0.5f}, 4.0f, 1.0f, ui::mulAlpha(th.device.responseGrid, 1.6f));
  }

  // VS.53: what the total does not have, in words: "" when it has every band, and while the compile of a new structure is on its way
  // (nothing is wrong then, and it is here in a moment).
  std::string unknownText(const Derived& total) const {
    if (waiting_) return {};
    if (!total.valid()) return "no curve";
    const auto& bands = shown_.bands[shown_.active];
    std::string which;
    size_t n = 0;
    if (shown_.series[shown_.active])
      for (size_t i = 0; i < bands.size() && i < band_.size(); ++i)
        if (!bands[i]->off && !band_[i].valid()) which += (n++ == 0 ? "" : ", ") + std::to_string(bands[i]->index + 1);
    return n == 0 ? std::string() : (n == 1 ? "without band " : "without bands ") + which + ": no curve known";
  }

  // The phase / delay areas' value → y.
  static float stripY(const Span& a, double v, double lo, double hi) noexcept {
    const float top = a.y0 + 4.0f, bot = a.y1 - 4.0f;
    return bot - static_cast<float>((v - lo) / std::max(hi - lo, 1e-9)) * (bot - top);
  }
  // Delay: 0 at the floor; below it (a negative delay) the shaded band, at the same scale when it fits in a quarter of
  // the strip, else squeezed into that quarter.
  float yOfDelay(double ms) const noexcept {
    const Span& a = area_[kDelay];
    const float top = a.y0 + 4.0f, bot = a.y1 - 4.0f;
    const float floorY = delayFloorY_;
    if (ms >= 0.0) return floorY - static_cast<float>(ms / std::max(delayHi_, 1e-12)) * (floorY - top);
    return floorY + static_cast<float>(ms / std::min(delayLo_, -1e-12)) * (bot - floorY);
  }
  void stripPoints(const std::vector<float>& v, uint32_t a, uint32_t b, const Span& s, bool delay, std::vector<Vec2>& out) const {
    out.resize(b - a);
    for (uint32_t k = a; k < b; ++k) {
      const double x = std::isfinite(v[k]) ? v[k] : 0.0;
      const float y = delay ? yOfDelay(x) : stripY(s, x, phaseLo_, phaseHi_);
      out[k - a] = {pointX(k, v.size()), std::clamp(y, s.y0 - 4.0f, s.y1 + 4.0f)};
    }
  }
  // The selected band's curve (faint) and the total's on a strip.
  template <class Runs>
  void paintStripCurves(ui::FacePainter& p, const ui::Theme& th, const Span& s, const Derived& tot, const Derived& sel, bool delay,
                        Runs&& runs) {
    if (sel.valid())
      runs(sel.v, [&](uint32_t a, uint32_t b) {
        stripPoints(sel.v, a, b, s, delay, pts_);
        p.series(pts_, 0.9f, ui::mulAlpha(selColour_, 0.55f));
      }, ui::mulAlpha(selColour_, 0.3f), false);
    if (tot.valid()) {
      const Rgba m = th.device.response;
      runs(tot.v, [&](uint32_t a, uint32_t b) {
        stripPoints(tot.v, a, b, s, delay, pts_);
        p.series(pts_, 3.0f, ui::mulAlpha(m, 0.12f));
        if (tot.kind == graph::ResponseKind::Approximate) p.dashed(pts_, 1.2f, 4.0f, 3.0f, ui::mulAlpha(m, 0.9f));
        else p.series(pts_, 1.2f, ui::mulAlpha(m, 0.9f));
      }, ui::mulAlpha(m, 0.4f), true);
    } else if (!waiting_) {
      p.text({desc_.w * 0.5f, (s.y0 + s.y1) * 0.5f}, "no curve", 6.0f, th.device.displayText);
    }
  }

  void paintPhase(ui::FacePainter& p, const ui::Theme& th, PanelTarget& t) {
    const Span& A = area_[kPhase];
    const float w = desc_.w;
    const bool wrapped = !unwrapOn(t);
    paintPlate(p, th, w, A.y0, A.y1);
    p.drawList().pushClip(devRect(p, A));
    // The scale: wrapped ±180° (rules at ±90°); unwrapped auto over the total and the selected band, ≤ 3 spans.
    double lo = -180.0, hi = 180.0, step = 90.0;
    if (!wrapped) {
      float vlo = 0.0f, vhi = 0.0f;
      bool any = false;
      for (const Derived* d : {&phaseTotal_, &phaseSel_})
        if (d->valid())
          for (const float v : d->v)
            if (std::isfinite(v)) vlo = any ? std::min(vlo, v) : v, vhi = any ? std::max(vhi, v) : v, any = true;
      static constexpr double kDeg[] = {5, 10, 15, 30, 45, 90, 180, 360, 720, 1440, 2880, 5760, 11520, 23040, 46080};
      step = kDeg[std::size(kDeg) - 1];
      for (const double st : kDeg) {
        lo = std::floor(vlo / st - 1e-6) * st;
        hi = std::ceil(vhi / st + 1e-6) * st;
        if (hi - lo < st) hi = lo + st;
        if ((hi - lo) / st <= 3.0 + 1e-9) {
          step = st;
          break;
        }
      }
      if ((hi - lo) / step > 3.0 + 1e-9) lo = std::floor(vlo / step) * step, hi = std::ceil(vhi / step) * step;
      hi = std::max(hi, lo + step);
    }
    phaseLo_ = lo;
    phaseHi_ = hi;
    // BR.G: rules closer than a label's height (a short strip) label only the inner one nearest the middle.
    const bool roomy = std::fabs(stripY(A, lo + step, lo, hi) - stripY(A, lo, lo, hi)) >= 7.5f;
    const double mid = lo + step * std::max(1.0, std::floor((hi - lo) / step * 0.5));
    for (double v = lo; v <= hi + 1e-9; v += step) {
      const float y = stripY(A, v, lo, hi);
      const bool zero = std::fabs(v) < 1e-9;
      p.line({0.0f, y}, {w, y}, zero ? 0.9f : 0.6f, zero ? ui::mulAlpha(th.device.responseGrid, 2.6f) : th.device.responseGrid);
      if (v > lo + 1e-9 && v < hi - 1e-9 && (roomy || std::fabs(v - mid) < 1e-6 * step))
        p.textAligned({w - 3.0f, y - 3.0f}, std::fabs(v) < 1e-9 ? std::string("0\xC2\xB0") : fmt("%+.0f\xC2\xB0", v), 6.0f,
                      th.device.displayText, 1.0f);
    }
    // A wrapped curve is cut where it wraps (no vertical line across the strip); at each cut a thin dotted line in its
    // colour joins its end at one edge (±180°) to its continuation at the other (EQ.4c), at the interpolated crossing.
    const float yTop = stripY(A, 180.0, lo, hi), yBot = stripY(A, -180.0, lo, hi);
    // BR.G: where it turns faster than that can show (denseSteps), a shaded band over the whole scale instead.
    wraps_.clear();
    denseSpans_.clear();
    paintStripCurves(p, th, A, phaseTotal_, phaseSel_, false, [&](const std::vector<float>& v, auto&& draw, Rgba markerCol, bool total) {
      forRuns(v, wrapped, wrapped ? denseSteps(total ? delayTotal_ : delaySel_, dense_) : nullptr, draw, [&](float k) {
        const float x = w * k / static_cast<float>(v.size() - 1);
        if (total) wraps_.push_back(x);
        const Vec2 seg[2] = {{x, yTop}, {x, yBot}};
        p.dashed(seg, 0.7f, 1.0f, 2.0f, markerCol);
      }, [&](uint32_t k0, uint32_t k1) { paintDense(p, A, pointX(k0, v.size()), pointX(k1, v.size()), markerCol, total ? &denseSpans_ : nullptr); });
    });
    chip(p, th, chipRect(4), "PHASE", true, hoverChip_ == 4);
    chip(p, th, chipRect(5), wrapped ? "WRAP" : "UNWRAP", !wrapped, hoverChip_ == 5);
    p.drawList().popClip();
    outlineRect(p, {0.5f, A.y0 + 0.5f, w - 0.5f, A.y1 - 0.5f}, 4.0f, 1.0f, ui::mulAlpha(th.device.responseGrid, 1.6f));
  }

  void paintDelay(ui::FacePainter& p, const ui::Theme& th, PanelTarget& t) {
    (void)t;
    const Span& A = area_[kDelay];
    const float w = desc_.w, top = A.y0 + 4.0f, bot = A.y1 - 4.0f;
    paintPlate(p, th, w, A.y0, A.y1);
    p.drawList().pushClip(devRect(p, A));
    // The scale: 0 at the floor up to the largest delay drawn plus a little headroom, in ≤ 4 nice steps (ms).
    float vmin = 0.0f, vmax = 0.0f;
    for (const Derived* d : {&delayTotal_, &delaySel_})
      if (d->valid())
        for (const float v : d->v)
          if (std::isfinite(v)) vmin = std::min(vmin, v), vmax = std::max(vmax, v);
    static constexpr double kMs[] = {0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000};
    const double want = std::max(static_cast<double>(vmax) * 1.08, kMs[0]);
    double step = kMs[std::size(kMs) - 1];
    for (const double st : kMs)
      if (std::ceil(want / st - 1e-9) <= 4.0) {
        step = st;
        break;
      }
    delayHi_ = std::max(std::ceil(want / step - 1e-9), 1.0) * step;
    // True negative values (a cut's group delay near its centre) below the floor: ignored when they are only rounding.
    const bool negative = vmin < -std::max(1e-6, 1e-3 * delayHi_);
    delayLo_ = negative ? static_cast<double>(vmin) : 0.0;
    const double share = negative ? std::min(-delayLo_ / (delayHi_ - delayLo_), 0.25) : 0.0;
    delayFloorY_ = bot - static_cast<float>(share) * (bot - top);
    if (negative) p.roundedRect({0.0f, delayFloorY_, w, bot + 1.0f}, 0.0f, ui::mulAlpha(th.device.responseGrid, 0.9f));
    // The rules (0: the floor, brighter), then the labels on the right: 0 and the top first, the others where they do
    // not crowd a placed one; the unit beside the top; the most negative value inside its band when it has room.
    const char* f = step < 0.01 ? "%.3f" : step < 0.1 ? "%.2f" : step < 1.0 ? "%.1f" : "%.0f";
    const int32_t ticks = static_cast<int32_t>(std::lround(delayHi_ / step));
    for (int32_t i = 0; i <= ticks; ++i) {
      const float y = yOfDelay(step * i);
      p.line({0.0f, y}, {w, y}, i == 0 ? 1.0f : 0.6f, i == 0 ? ui::mulAlpha(th.device.responseGrid, 3.0f) : th.device.responseGrid);
    }
    float placed[24];
    size_t n = 0;
    auto label = [&](float y, const std::string& text, float px, Rgba col) {
      for (size_t k = 0; k < n; ++k)
        if (std::fabs(placed[k] - y) < 7.0f) return;
      if (n < std::size(placed)) placed[n++] = y;
      p.textAligned({w - 3.0f, y}, text, px, col, 1.0f);
    };
    label(delayFloorY_ - 3.0f, "0", 6.0f, th.device.displayText);
    const std::string topText = fmt(f, delayHi_);
    label(yOfDelay(delayHi_) + 3.6f, topText, 6.0f, th.device.displayText);
    p.textAligned({w - 5.0f - 0.56f * 6.0f * static_cast<float>(topText.size()), yOfDelay(delayHi_) + 3.8f}, "ms", 5.0f,
                  ui::mulAlpha(th.device.displayText, 0.7f), 1.0f);
    for (int32_t i = 1; i < ticks; ++i) label(yOfDelay(step * i) - 3.0f, fmt(f, step * i), 6.0f, th.device.displayText);
    if (negative && bot - delayFloorY_ >= 5.0f)
      label((delayFloorY_ + bot) * 0.5f + 0.5f, fmt(-delayLo_ < 0.1 ? "%.3f" : -delayLo_ < 1.0 ? "%.2f" : "%.1f", delayLo_), 4.2f,
            ui::mulAlpha(th.device.displayText, 0.8f));
    paintStripCurves(p, th, A, delayTotal_, delaySel_, true, [&](const std::vector<float>& v, auto&& draw, Rgba, bool) {
      forRuns(v, false, draw, [](float) {});
    });
    chip(p, th, chipRect(6), "DELAY", true, hoverChip_ == 6);
    p.drawList().popClip();
    outlineRect(p, {0.5f, A.y0 + 0.5f, w - 0.5f, A.y1 - 0.5f}, 4.0f, 1.0f, ui::mulAlpha(th.device.responseGrid, 1.6f));
  }

  // Runs [a, b) of points to draw as one line: all of them, or (wrapped) cut where the phase wraps; each cut also
  // reports its crossing (a fractional point index): where the unwrapped phase, linear between the two points, passes
  // the odd multiple of 180° (so it does not move with the grid's resolution).
  // BR.G: `dense` (denseSteps; null: none) marks steps drawn as a dense span [k0, k1] (point indices) instead: no line,
  // no wrap marker inside it; the curve resumes at its last point.
  template <class F, class W>
  static void forRuns(const std::vector<float>& v, bool wrapped, F&& draw, W&& wrap) {
    forRuns(v, wrapped, nullptr, draw, wrap, [](uint32_t, uint32_t) {});
  }
  template <class F, class W, class D>
  static void forRuns(const std::vector<float>& v, bool wrapped, const std::vector<uint8_t>* dense, F&& draw, W&& wrap, D&& span) {
    const auto n = static_cast<uint32_t>(v.size());
    uint32_t a = 0;
    for (uint32_t k = 1; k <= n; ++k) {
      if (k < n && dense != nullptr && (*dense)[k] != 0) {
        if (k - a >= 2) draw(a, k);
        uint32_t e = k;
        while (e < n && (*dense)[e] != 0) ++e;
        span(k - 1, e - 1);
        a = e - 1;
        k = e - 1;  // (the loop's ++k: the first step after the span)
        continue;
      }
      if (k == n || (wrapped && std::fabs(v[k] - v[k - 1]) > 180.0f)) {
        if (k - a >= 2) draw(a, k);
        a = k;
        if (k == n) continue;
        const float d = v[k] - v[k - 1] + (v[k] < v[k - 1] ? 360.0f : -360.0f);  // the unwrapped step
        const float edge = d > 0.0f ? 180.0f : -180.0f;
        wrap(static_cast<float>(k - 1) + (d != 0.0f ? std::clamp((edge - v[k - 1]) / d, 0.0f, 1.0f) : 0.5f));
      }
    }
  }

  // BR.G (bug_reports/2026-11-08_12-29-32): the wrapped phase's steps that turn faster than once per kTurnUnits of the
  // axis — the true step from the group delay tau (ms; 2 pi df tau, as the unwrapped phase counts its turns), which the
  // wrapped values alone alias once it passes pi per point. Drawn as lines these were a thicket of short segments (a
  // 23-stage allpass turns ~0.7 times per point near its centre). Gaps shorter than half a turn's width between two
  // dense steps are closed so a span does not flicker apart. Null when no step is dense (or tau is unknown).
  static constexpr float kTurnUnits = 8.0f;
  // Whether a wrapped phase may have such a step: one of its own is at least that long (the shortest way round). A true one that is a
  // whole turn away from a short one is not found: tau, sampled at the same points, does not get there without passing the long ones.
  bool turnsFast(const Derived& wrapped) const noexcept {
    if (!wrapped.valid()) return false;
    const float limit = 0.5f * 360.0f * pointX(1, wrapped.v.size()) / kTurnUnits;  // (half of denseSteps' limit)
    for (size_t k = 1; k < wrapped.v.size(); ++k) {
      const float d = std::fabs(wrapped.v[k] - wrapped.v[k - 1]);
      if (!(std::min(d, 360.0f - d) <= limit)) return true;
    }
    return false;
  }
  const std::vector<uint8_t>* denseSteps(const Derived& tau, std::vector<uint8_t>& mask) const {
    if (!tau.valid()) return nullptr;
    const auto n = static_cast<uint32_t>(tau.v.size());
    const std::vector<double>& f = gridOf(n).hz;
    const double dx = static_cast<double>(desc_.w) / (n - 1);
    const double limit = 2.0 * std::numbers::pi * dx / kTurnUnits;  // radians per step
    const uint32_t gap = static_cast<uint32_t>(std::max(1.0, std::round(0.5 * kTurnUnits / std::max(dx, 1e-6))));
    mask.assign(n, 0);
    uint32_t last = 0;  // the last dense step (0: none yet)
    for (uint32_t k = 1; k < n; ++k) {
      const double step = 2.0 * std::numbers::pi * (f[k] - f[k - 1]) * 0.5 * (static_cast<double>(tau.v[k - 1]) + tau.v[k]) * 1e-3;
      if (!(std::fabs(step) > limit)) continue;
      if (last != 0 && k - last - 1 <= gap) std::fill(mask.begin() + last + 1, mask.begin() + k, uint8_t{1});
      mask[k] = 1;
      last = k;
    }
    return last != 0 ? &mask : nullptr;
  }
  // A dense span: the band the phase sweeps there (all of +-180 degrees), in the curve's colour, edged at its ends.
  void paintDense(ui::FacePainter& p, const Span& A, float x0, float x1, Rgba col, std::vector<std::pair<float, float>>* out) const {
    const float yTop = stripY(A, 180.0, -180.0, 180.0), yBot = stripY(A, -180.0, -180.0, 180.0);
    p.roundedRect({x0, yTop, x1, yBot}, 0.0f, ui::mulAlpha(col, 0.45f));
    const Vec2 l[2] = {{x0, yTop}, {x0, yBot}}, r[2] = {{x1, yTop}, {x1, yBot}};
    p.polyline(l, 0.8f, col);
    p.polyline(r, 0.8f, col);
    if (out != nullptr) out->push_back({x0, x1});
  }

  void paintNodes(ui::FacePainter& p, const ui::Theme& th, PanelTarget& t) {
    if (shown_.split())
      for (const auto& b : shown_.bands[1 - shown_.active]) {
        const Vec2 c = nodePos(*b, 1 - shown_.active);
        const float r = b->painted ? 2.0f : 3.0f;
        p.disc(c, r + 0.6f, ui::mulAlpha(th.device.display, 0.6f));
        p.disc(c, r, ui::mulAlpha(b->off ? th.device.bandOff : bandColour(b->index), 0.35f));
      }
    const auto& v = shown_.bands[shown_.active];
    for (size_t i = 0; i < v.size(); ++i)  // the painted ones, under the user's own
      if (const BandRef& b = *v[i]; b.painted) {
        const Vec2 c = nodePos(b);
        paintModulation(p, th, t, b, c);
        paintPaintedNode(p, th, c, b.off ? th.device.bandOff : bandColour(b.index), b.off, b.group == t.selectedGroup(),
                         static_cast<int32_t>(i) == hover_ || (drag_.on && drag_.band == static_cast<int32_t>(i)),
                         static_cast<float>(std::clamp(std::fabs(b.db), 0.0, 1.0)));
      }
    for (size_t i = 0; i < v.size(); ++i) {
      const BandRef& b = *v[i];
      if (b.painted) continue;
      const Vec2 c = nodePos(b);
      const Rgba col = b.off ? th.device.bandOff : bandColour(b.index);
      const bool sel = b.group == t.selectedGroup(), hot = static_cast<int32_t>(i) == hover_ || (drag_.on && drag_.band == static_cast<int32_t>(i));
      // Wires drive a control of the band: its modulation (a knob's ring): the swept range along the control's axis,
      // or a ring when the host has no live range.
      paintModulation(p, th, t, b, c);
      if (!b.off) paintLanes(p, th, t, b, c, col);
      if (!b.off) paintNodeGlow(p, c, col, sel || hot);
      paintNode(p, th, c, col, i + 1, b.off, sel, hot);
    }
  }
  // LV.1 (ValueElement::paintLanes on a node): the lanes of a band whose Frequency / Gain is lane-plural — a tick each
  // across the node's row at its frequency, across its column at its gain (off: a hollow dot; the lane shown on its page:
  // longer, in the ink), a spread's range a faint bar beside them. Nothing without lanes (laneTicks: 0).
  void paintLanes(ui::FacePainter& p, const ui::Theme& th, PanelTarget& t, const BandRef& b, Vec2 c, Rgba col) {
    auto axis = [&](const doc::Binding& x, bool horizontal) {
      if (!x.bound()) return;
      PanelTarget::LaneTick ticks[doc::kMaxLaneTabs];
      const uint32_t n = t.laneTicks(x, ticks, doc::kMaxLaneTabs);
      if (n == 0) return;
      const dsp::Curve& cv = t.info(x).curve;
      auto at = [&](double pos) {
        const double u = dsp::evalCurveUnits(cv, std::clamp(pos, 0.0, 1.0));
        return horizontal ? xOf(u) : yOf(u);
      };
      auto pt = [&](float along, float across) { return horizontal ? Vec2{along, c.y + across} : Vec2{c.x + across, along}; };
      if (const std::optional<PanelTarget::SpreadBand> sb = t.spreadBand(x)) {
        const float a0 = at(sb->lo), a1 = at(sb->hi);
        p.line(pt(a0, 8.5f), pt(a1, 8.5f), 1.6f, ui::mulAlpha(col, sb->lanePage ? 0.25f : 0.6f));
      }
      for (uint32_t i = 0; i < n; ++i) {
        const float a = at(ticks[i].position);
        if (ticks[i].off) p.ring(pt(a, 0.0f), 1.6f, 0.9f, ui::mulAlpha(th.device.bandText, 0.7f));
        else if (ticks[i].shown) p.line(pt(a, -6.0f), pt(a, 6.0f), 1.8f, th.face.handle);
        else p.line(pt(a, -4.0f), pt(a, 4.0f), 1.2f, ui::mulAlpha(col, 0.85f));
      }
    };
    axis(b.freq, true);
    if (b.hasGain()) axis(b.gain, false);
  }
  void paintModulation(ui::FacePainter& p, const ui::Theme& th, PanelTarget& t, const BandRef& b, Vec2 c) {
    bool any = false;
    auto live = [&](const doc::Binding& x, bool horizontal) {
      if (!x.bound()) return;
      const ui::ModulationRing* m = t.modulation(x);
      if (m == nullptr || !m->active) {
        any = any || t.driven(x);
        return;
      }
      any = true;
      const BoundInfo& i = t.info(x);
      auto at = [&](float pos) {
        const double u = dsp::evalCurveUnits(i.curve, std::clamp(static_cast<double>(pos), 0.0, 1.0));
        return horizontal ? xOf(u) : yOf(u);
      };
      const float a = at(m->lo), z = at(m->hi);
      const Rgba col = th.face.valueDriven;
      if (horizontal) p.line({a, c.y}, {z, c.y}, 2.0f, col);
      else p.line({c.x, a}, {c.x, z}, 2.0f, col);
      // (bug-mod-ghost: where the modulation has it now is the node's ghost)
    };
    live(b.freq, true);
    if (b.hasGain()) live(b.gain, false);
    else if (b.q.bound()) any = any || t.driven(b.q);
    if (any) p.ring(c, 9.0f, 1.2f, th.face.valueDriven);
  }
  void paintReadout(ui::FacePainter& p, const ui::Theme& th, PanelTarget& t) {
    int32_t i = drag_.on ? drag_.band : hover_;
    if (i < 0) {
      uint32_t chain = 0;
      const BandRef* s = shown_.find(t.selectedGroup(), &chain);
      if (s == nullptr || chain != shown_.active) return;
      i = static_cast<int32_t>(s->index);
    }
    if (i < 0 || static_cast<size_t>(i) >= shown_.bands[shown_.active].size()) return;
    const BandRef& b = band(i);
    const Rgba col = b.off ? th.device.bandOff : bandColour(b.index);
    paintBandText(p, th, {27.0f, area_[kMag].y0 + 8.0f},
                  {b.hz, b.db, b.hasGain(), b.type.bound(), b.off, b.q.bound() ? t.format(b.q, t.position(b.q)) : std::string(), b.typeV, b.hasStages() ? b.stagesV : 1u,
                   std::string(b.painted ? "painted" : "") + (b.painted && b.share.bound() ? ", " : "") +
                       (b.share.bound() ? bandNow(dsp::bandDynamicsGainDb(b.applied.now(), b.db)) : std::string())},
                  col);
  }

  // ---- gestures ----
  void select(int32_t i, PanelTarget& t) { t.selectGroup(band(i).group); }
  void dragTo(const FacePointer& e, PanelTarget& t) {
    if (drag_.band < 0 || static_cast<size_t>(drag_.band) >= shown_.bands[shown_.active].size()) return;
    const BandRef& b = band(drag_.band);
    if (drag_.way.turned(e.device, e.mods)) drag_.start = drag_.at;
    const Vec2 l = draggedTo(drag_.start, drag_.way.from(), e.device, e.mods, e.pxPerUnit);
    drag_.at = {std::clamp(l.x, 0.0f, desc_.w), std::clamp(l.y, yOf(zoom_), yOf(-zoom_))};
    const double hz = std::clamp(hzOfT(std::clamp(l.x / desc_.w, 0.0f, 1.0f)), 0.0, kTopHz);
    t.setPosition(b.freq, positionOf(t, b.freq, hz));
    if (b.hasGain()) {
      t.setPosition(b.gain, positionOf(t, b.gain, std::clamp(dbOf(l.y), -zoom_, zoom_)));
    } else if (b.q.bound()) {
      t.setPosition(b.q, drag_.q.move(e.device, e.mods, 0.0, -1.0 / (200.0 * std::max(e.uiScale, 0.5f)), 0.0, 1.0));
    }
  }
  bool wheel(const FacePointer& e, PanelTarget& t) {
    if (!e.valueGestures || drag_.on || e.wheel.y == 0.0f) return false;
    const int32_t n = nodeAt(e.local, e.pxPerUnit);
    if (n < 0) return false;
    const BandRef& b = band(n);
    const float dir = e.wheel.y > 0.0f ? 1.0f : -1.0f;
    if ((e.mods & ui::mod::kAlt) != 0) {  // stages, one step per notch
      endWheel(t);
      if (!b.hasStages()) return true;
      const doc::DeviceId g = b.group;
      const uint32_t s = static_cast<uint32_t>(std::clamp<int64_t>(static_cast<int64_t>(b.stagesV) + (dir > 0 ? 1 : -1), 1, 64));
      if (s != b.stagesV) t.run([g, s](const doc::Project& p, doc::IdSource&) { return doc::ops::setBandStages(p, g, s); });
      return true;
    }
    if (!b.q.bound()) return true;
    if (wheel_ && wheelBand_ != b.group) endWheel(t);
    if (!wheel_) {  // a run of notches: one gesture until the host ends it
      wheel_ = true;
      wheelBand_ = b.group;
      wheelPos_ = t.position(b.q);
      t.begin(b.q, "Band Q");
    }
    const double step = (e.mods & ui::mod::kShift) != 0 ? 0.004 : 0.02;
    wheelPos_ = std::clamp(wheelPos_ + step * static_cast<double>(e.wheel.y), 0.0, 1.0);
    t.setPosition(b.q, wheelPos_);
    return true;
  }
  void addAt(Vec2 l, PanelTarget& t) {
    const doc::DeviceId eq = shown_.bound;
    const uint32_t chain = shown_.active;
    const double hz = std::clamp(hzOfT(std::clamp(l.x / desc_.w, 0.0f, 1.0f)), 1.0, kTopHz);
    const double db = std::clamp(dbOf(l.y), -24.0, 24.0);
    std::vector<doc::DeviceId> before;
    for (const auto& b : shown_.bands[chain]) before.push_back(b->group);
    if (!t.run([=](const doc::Project& p, doc::IdSource& ids) { return doc::ops::addBand(p, ids, eq, chain, 4, hz, db); })) return;
    // The new band is selected.
    if (GroupResponses* r = t.responses(); r != nullptr && r->doc())
      if (std::optional<doc::EqInfo> e = doc::eqInfo(*r->doc(), eq))
        for (const doc::BandInfo& b : e->bands[chain])
          if (std::find(before.begin(), before.end(), b.group) == before.end()) t.selectGroup(b.group);
  }
  void openMenu(int32_t n, const FacePointer& e, PanelTarget& t) {
    ui::Widget* host = t.menuHost();
    if (host == nullptr) return;
    const BandRef& b = band(n);
    const doc::DeviceId g = b.group;
    PanelTarget* target = &t;
    auto run = [target](PanelTarget::EditBuilder f) { return [target, f = std::move(f)] { (void)target->run(f); }; };
    std::vector<ui::MenuItem> menu = bandMenu({g, b.type.bound(), b.hasStages(), b.off, b.solo, shown_.eq, b.typeV, b.stagesV, b.hasGain(), b.share.bound()}, run, [target, g] {
      target->selectGroup({});
      (void)target->run([g](const doc::Project& p, doc::IdSource& ids) { return doc::ops::removeBand(p, ids, g); });
    });
    (void)ui::openContextMenu(*host, e.device, std::move(menu));
  }

  Shown shown_;
  bool open_ = false;  // VS.11: the button is offered (last layout)
  bool waiting_ = false;  // VS.53: the app's compile of this structure is not here yet, IS.9: or its curves are put off (last refresh)
  std::vector<doc::DeviceId> want_;
  Span area_[kAreas];
  Derived total_[2];
  std::vector<Derived> band_;
  std::vector<Derived> now_;         // VS.11: a dynamic band's curve as it is applied now (cleared: a static one)
  Derived nowTotal_;                 // … and the total with them (cleared: no dynamic band)
  Derived ghostTotal_;               // bug-mod-ghost: the silhouette (the active chain's total at the ghost positions)
  std::vector<Derived> ghostBand_;   // a modulated band's own curve there (its node rides on it)
  Derived phaseTotal_, phaseSel_, delayTotal_, delaySel_;
  Derived ghostPhase_, ghostDelay_;  // BR.A: the phase / delay silhouettes
  bool unwrap_ = false;             // the phase area unwrapped (last refresh)  // the phase / delay areas: the total, the selected band
  Rgba selColour_ = 0;
  double phaseLo_ = -180.0, phaseHi_ = 180.0, delayLo_ = 0.0, delayHi_ = 1.0;  // their scales (last paint)
  float delayFloorY_ = 0.0f;                                                    // the y of 0 ms (last paint)
  // VS.53: how far its strokes go (null: no strokes), what it was read from, and its area as it was drawn last.
  std::unique_ptr<StrokeReach> reach_;
  doc::Snapshot reachOf_;
  doc::DeviceId reachBound_;
  double reachRate_ = 0.0;
  bool reachRead_ = false;   // reachOf_ is to be read
  double reachNow_ = -1.0;  // the frame it had its step in
  std::vector<doc::ParamRef> reachOff_;
  static constexpr float kReachFill = 0.13f, kReachEdge = 0.175f, kReachOpen = 0.1f;  // (dB)
  uint64_t reachDrawn_ = 0;
  std::array<float, 6> reachKey_{};
  float reachFill_ = 0.0f;
  std::vector<Vec2> reachPts_;  // the upper edge, then the lower one
  std::vector<Rgba> reachCols_;
  std::vector<uint32_t> reachIdx_;
  std::vector<Vec2> reachEdge_;       // the edges as they are drawn, one stretch after the other
  std::vector<size_t> reachEdges_;    // where each ends
  std::vector<float> wraps_;  // the phase total's wrap markers' x (last paint; tests)
  std::vector<std::pair<float, float>> denseSpans_;  // BR.G: its dense spans' x0, x1 (last paint; tests)
  std::vector<uint8_t> dense_;                       // denseSteps' mask (reused)
  std::vector<Vec2> pts_, dev_, full_;
  std::vector<float> dbs_;   // … of linePoints()
  bool allPoints_ = false;  // (tests: nothing is thinned)
  bool allEvaluated_ = false;  // (tests: evaluated as if drawn large, and thinned)
  const Grid* grid_ = &gridOf(kPoints);  // PL.2: what its curves are evaluated at, for the px it was last drawn wide
  double wide_ = static_cast<double>(kPoints);
  std::vector<Rgba> cols_;
  double zoom_ = 24.0;
  int32_t hover_ = -1, hoverChip_ = -1;
  Drag drag_;
  bool wheel_ = false;
  doc::DeviceId wheelBand_;
  double wheelPos_ = 0.0;
  devices::SpectrumPlot out_, in_;
  FaceHost* host_ = nullptr;
  PaintProbe probe_;
  bool styled_ = false, busy_ = false;
  mutable Reader reader_;
};

// ---- band type -----------------------------------------------------------------------------------------------------

class BandType final : public ValueElement {
public:
  using ValueElement::ValueElement;
  static constexpr StyleSpec kStyle[] = {
      {"items", StyleSpec::Type::Text, 0, ""},
      {"band", StyleSpec::Type::Number, 0.0, {}, {}, 0.0, 63.0},
      {"label", StyleSpec::Type::Text, 0, "-"},
  };
  bool interactive() const noexcept override { return true; }
  uint32_t staticLayerCount() const noexcept override { return 2; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? th.device.display : ui::mulAlpha(th.device.responseGrid, 3.0f);
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rect r{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
    if (layer == 0) {
      p.roundedRect(r, 3.0f, ui::rgba(255, 255, 255));
      return;
    }
    outlineRect(p, r, 3.0f, 1.0f, ui::rgba(255, 255, 255));
    const float cx = r.x1 - 6.0f, cy = (r.y0 + r.y1) * 0.5f;  // the chevron
    p.line({cx - 2.0f, cy - 1.0f}, {cx, cy + 1.1f}, 1.0f, ui::rgba(255, 255, 255));
    p.line({cx, cy + 1.1f}, {cx + 2.0f, cy - 1.0f}, 1.0f, ui::rgba(255, 255, 255));
  }
  void paintLive(ui::FacePainter& p, const ElementEnv& env) override {
    const ui::Theme& th = *env.theme;
    PanelTarget& t = *env.target;
    const Rect r{0.5f, 0.5f, desc_.w - 0.5f, desc_.h - 0.5f};
    if (env.hovered) outlineRect(p, r, 3.0f, 1.2f, ui::mulAlpha(th.device.response, 0.6f));
    if (binding() == nullptr) return;
    const uint32_t type = static_cast<uint32_t>(positionIndex(pos(t), typeCount()));
    const Rgba col = editable(t) ? bandColour(static_cast<uint32_t>(std::max(0.0, num("band", 0.0)))) : th.face.ink;
    const float cy = (r.y0 + r.y1) * 0.5f, gh = std::min(7.0f, desc_.h - 8.0f);
    typeGlyph(p, {r.x0 + 5.0f, cy - gh * 0.5f, r.x0 + 5.0f + gh * 14.0f / 9.0f, cy + gh * 0.5f}, type, 1.1f, col);
    p.textAligned({r.x0 + 8.0f + gh * 14.0f / 9.0f, cy}, type < kCodes.size() ? kCodes[type] : "?", 7.0f, col, 0.0f);
  }
  bool onPointer(const FacePointer& e, PanelTarget& t) override {
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left || !editable(t)) return false;
    ui::Widget* host = t.menuHost();
    const doc::Binding* b = binding();
    const std::vector<std::string> it = items();
    if (host == nullptr || b == nullptr || it.empty()) return true;
    const size_t now = positionIndex(pos(t), it.size());
    std::vector<ui::MenuItem> menu;
    PanelTarget* target = &t;
    const doc::Binding bound = *b;
    for (size_t k = 0; k < it.size(); ++k) {
      ui::MenuItem m = ui::MenuItem::item(it[k], [target, bound, k, n = it.size()] { target->setOnce(bound, indexPosition(k, n), "Band Type"); });
      m.checked = k == now;
      menu.push_back(std::move(m));
    }
    (void)ui::openContextMenu(*host, e.device, std::move(menu));
    return true;
  }
  std::optional<double> selection(const PanelTarget& t) const override {
    if (binding() == nullptr) return std::nullopt;
    return static_cast<double>(positionIndex(pos(t), typeCount()));
  }

private:
  size_t typeCount() const noexcept {
    const size_t own = itemCount(txt("items", ""));
    return std::max<size_t>(own != 0 ? own : itemCount(doc::kBandTypeItems), 2);
  }
  std::vector<std::string> items() const {
    std::vector<std::string> v = splitItems(txt("items", ""));
    if (v.empty()) v = splitItems(doc::kBandTypeItems);
    return v;
  }
  static double indexPosition(size_t index, size_t count) noexcept {
    return count <= 1 ? 0.0 : static_cast<double>(index) / static_cast<double>(count - 1);
  }
  static size_t positionIndex(double p, size_t count) noexcept {
    if (count <= 1) return 0;
    return static_cast<size_t>(std::clamp(std::lround(p * static_cast<double>(count - 1)), 0l, static_cast<long>(count - 1)));
  }
  std::string hint() const override { return " Click to choose the band's type."; }
};

template <class T>
std::unique_ptr<Element> make(const doc::PanelElement& d) {
  return std::make_unique<T>(d);
}

}  // namespace

void registerResponseElements(void (*reg)(std::string_view, std::string_view, std::span<const StyleSpec>, std::span<const std::string_view>,
                                          float, float, ElementFactory)) {
  reg("response", "Response", {}, kResponseSlots, 400, 156, &make<ResponseDisplay>);
  reg("bandtype", "Band Type", BandType::kStyle, kValueSlot, 56, 18, &make<BandType>);
  registerBandElements(reg);  // VS.11 (band_gain.cpp)
}

// ---- tests (pq/views/panel/response_display.h) ------------------------------------------------------------------------

namespace test {

bool showSpectrum(Element& e, devices::SpectrumSnapshot s) {
  auto* r = dynamic_cast<ResponseDisplay*>(&e);
  if (r == nullptr) return false;
  r->showSpectrum(std::move(s));
  return true;
}
std::optional<float> drawnDb(const Element& e, float x) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  if (r == nullptr) return std::nullopt;
  return r->drawnDb(x);
}
bool showShare(Element& e, doc::DeviceId band, float share) {
  auto* r = dynamic_cast<ResponseDisplay*>(&e);
  if (r != nullptr) r->showShare(band, share);
  return r != nullptr;
}
std::optional<float> nowDb(const Element& e, float x) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  if (r == nullptr) return std::nullopt;
  return r->nowDb(x);
}
void drawAllPoints(Element& e, bool all) {
  if (auto* r = dynamic_cast<ResponseDisplay*>(&e); r != nullptr) r->drawAllPoints(all);
}
void evaluateAllPoints(Element& e, bool all) {
  if (auto* r = dynamic_cast<ResponseDisplay*>(&e); r != nullptr) r->evaluateAllPoints(all);
}
uint32_t responsePoints() noexcept { return kPoints; }
double responseHz(uint32_t k) noexcept { return gridOf(kPoints).hz[std::min(k, kPoints - 1)]; }
uint32_t responsePoints(const Element& e) noexcept {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? static_cast<uint32_t>(r->points()) : 0;
}
float responseX(const Element& e, uint32_t k) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->pointX(k) : 0.0f;
}
std::optional<Reach> reach(const Element& e, float x) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->reach(x) : std::nullopt;
}
uint64_t reachMoments(const Element& e) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr && r->reachWork() != nullptr ? r->reachWork()->moments() : 0;
}
bool reachBusy(const Element& e) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr && r->ticking();
}
std::optional<float> ghostDb(const Element& e, float x) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  if (r == nullptr) return std::nullopt;
  return r->ghostDb(x);
}

std::optional<ui::Vec2> nodeOf(const Element& e, doc::DeviceId band) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->nodeOf(band) : std::nullopt;
}
std::optional<float> yOfDb(const Element& e, double db) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  if (r == nullptr) return std::nullopt;
  return r->yOfDb(db);
}
bool drawsSeries(const Element& e) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr && r->series();
}
std::optional<ResponseArea> area(const Element& e, int32_t a) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  if (r == nullptr || a < 0 || a > 2) return std::nullopt;
  return r->areaOf(a);
}
ui::Vec2 chip(const Element& e, ResponseChip c) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->chipCentre(static_cast<int32_t>(c)) : ui::Vec2{0.0f, 0.0f};
}
bool phaseUnwrapped(const Element& e, const PanelTarget& t) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr && r->unwrapped(t);
}
float ghostPhaseAt(const Element& e, float x) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->ghostPhase(x) : std::numeric_limits<float>::quiet_NaN();
}
float phaseAt(const Element& e, float x) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->stripAt(1, x) : std::numeric_limits<float>::quiet_NaN();
}
std::pair<double, double> phaseScale(const Element& e) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->stripScale(1) : std::pair<double, double>{0.0, 0.0};
}
std::vector<float> phaseWraps(const Element& e) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->wraps() : std::vector<float>{};
}
std::vector<std::pair<float, float>> phaseDenseSpans(const Element& e) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->denseSpans() : std::vector<std::pair<float, float>>{};
}
float delayAt(const Element& e, float x) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->stripAt(2, x) : std::numeric_limits<float>::quiet_NaN();
}
std::pair<double, double> delayScale(const Element& e) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->stripScale(2) : std::pair<double, double>{0.0, 0.0};
}
float delayY(const Element& e, double ms) {
  const auto* r = dynamic_cast<const ResponseDisplay*>(&e);
  return r != nullptr ? r->delayY(ms) : 0.0f;
}
double axisHz(double t) noexcept { return hzOfT(t); }
double axisT(double hz) noexcept { return tOfHz(hz); }

}  // namespace test

}  // namespace pq::views::panel
