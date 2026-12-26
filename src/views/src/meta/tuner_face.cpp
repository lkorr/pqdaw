// The Tuner face (FX.3; docs/plans/LX.md "FX.3", decision D4; pq/meta/tuner.h): the module IS its display.
//
//   analysis   the scope history of its tap (devices::kWantScope, the Oscilloscope's layout: beat, note, L, R), read
//              while painted; the mid (L + R) / 2 through the Oscilloscope's pitch tracker (dsp::ScopeTracker: McLeod
//              NSDF over the newest samples, the clarity floor, the one-pole smoothing and the new-note / lost-pitch
//              rules) with PitchSource::Detect — a tuner measures the sound, not the note that asked for it. UI thread,
//              at most once per displayed frame; nothing runs while the face is not painted.
//   naming     the nearest degree of the TRACK'S tuning (MetaTarget::pitchGuides over 8 Hz … 20 kHz, fetched again when
//              guidesKey moves; its name as the piano roll's keys print it, MetaTarget::pitchName); no tuning known:
//              12-EDO at A 440 ("A3", Live's octaves). The cents are off that degree; the needle spans half the larger
//              gap to a neighbouring degree each side (a 31-EDO step is 38.7 cents: ±19.4; 12-EDO: ±50), so the needle
//              reaches the end where the next degree would be nearer.
//   layout     240 × 150: the Hz and the tuning's reference (degree 0) top-left; SET / FREEZE top-right; the degree's
//              name large in the middle (green within ±kInTuneCents), the cents under it; the needle's scale; the
//              history strip (the last `hist` seconds of the cents, newest on the right, gaps where unpitched).
//   options    the detector's range (min / max Hz), its clarity floor, the history's length: display state in the
//              instance's data (the analyser frame's sheet: analyser_face.h).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "analyser_face.h"
#include "scope_mirror.h"
#include "pq/dsp/scope.h"

namespace pq::views {

namespace {

using namespace analyser;

enum TunerOpt : uint32_t { tMin, tMax, tClarity, tHistory, tCount };
const Opt kTunerOpts[tCount] = {
    {"min", "Lowest pitch", 30, 20, 500, Opt::LogNumber, nullptr, "%.0f Hz"},
    {"max", "Highest pitch", 4000, 200, 8000, Opt::LogNumber, nullptr, "%.0f Hz"},
    {"clar", "Clarity floor", 0.8, 0.1, 0.95, Opt::Number, nullptr, "%.2f", 0.01},
    {"hist", "History", 4, 1, 10, Opt::Number, nullptr, "%.0f s", 1.0},
};

constexpr float kW = 240.0f, kH = 150.0f;
constexpr float kCx = 0.5f * kW;
constexpr float kNameY = 54.0f, kNamePx = 26.0f, kCentsY = 76.0f, kCentsPx = 9.0f;
constexpr float kNeedleY = 94.0f, kNeedleX0 = 22.0f, kNeedleX1 = kW - 22.0f;
constexpr Rect kStrip{14.0f, 110.0f, kW - 14.0f, kH - 12.0f};
constexpr double kInTuneCents = 3.0;
constexpr size_t kMaxHistory = 2048;
const Rgba kInTune = ui::rgba(120, 222, 150);
const Rgba kOff = ui::rgba(244, 184, 96);

// One degree of the tuning (a guide) as the face keeps it: its Hz, where it is, its name once asked.
struct Degree {
  double hz = 0.0;
  int32_t degree = 0, equave = 0;
};

class TunerFace final : public AnalyserFace {
public:
  explicit TunerFace(const meta::Type& t) : AnalyserFace(t, kW, kH, kTunerOpts) {}

  // ---- tests ----
  void shown(TunerShown& out) const {
    out.acquired = acquired_;
    out.pitched = hz_ > 0.0f;
    out.tuning = tuningKnown_;
    out.hz = hz_;
    out.clarity = clarity_;
    out.cents = cents_;
    out.halfStep = halfStep_;
    out.referenceHz = referenceHz_;
    out.degree = nearest_ >= 0 ? degrees_[static_cast<size_t>(nearest_)].degree : 0;
    out.equave = nearest_ >= 0 ? degrees_[static_cast<size_t>(nearest_)].equave : 0;
    out.name = name_;
    out.history = 0;
    for (const Point& p : history_) out.history += std::isfinite(p.cents) ? 1u : 0u;
  }
  void testReading(float hz, float clarity, std::span<const float> trail) {
    const double now = clockNow();
    setReading(hz, clarity, now, false);
    history_.clear();
    const double span = opts_[tHistory];
    for (size_t i = 0; i < trail.size(); ++i)  // (stored as shares of the needle's span, as setReading records)
      history_.push_back({now - span * static_cast<double>(trail.size() - i) / static_cast<double>(trail.size() + 1),
                          static_cast<float>(trail[i] / std::max(halfStep_, 1e-6))});
  }

protected:
  uint32_t wantFlags() const noexcept override { return devices::kWantScope; }
  uint32_t wantFrames(double) const noexcept override { return uint32_t{dsp::ScopeTracker::kMaxWindow / 2}; }  // (needPitch at most)
  void sendRequest(devices::SpectrumFeed&) const override {}
  bool hasClear() const noexcept override { return false; }
  void feedChanged() override {
    lastEnd_ = 0;
    mirror_.reset();
    settledRead_ = false;
    tracker_.reset();
    history_.clear();
    hz_ = 0.0f;
  }
  void optionSet(uint32_t) override { trackerSettings(); }
  void rows(int tab, std::vector<uint32_t>& out) const override {
    out.clear();
    if (tab == sheet::kAnalysis)
      for (uint32_t i = tMin; i <= tClarity; ++i) out.push_back(i);
    else
      out.push_back(tHistory);
  }

  bool readFeed(devices::SpectrumFeed& f, bool& settled) override {
    const bool wasSettled = settledRead_;
    const uint64_t end = f.scopeEnd(settled);
    settledRead_ = settled;
    if (end == lastEnd_) return false;
    lastEnd_ = end;
    // SW.P8: settled and read settled already: silence still arriving (a stopped transport) — the reading is "no
    // pitch" already; nothing to analyse until sound comes back.
    if (settled && wasSettled && analysed_ > 0) return false;
    trackerSettings();
    const double sr = f.config().sampleRate;
    // SW.P8: the detector's window only (a tuner places no trace: no span, shape search or trigger window to read),
    // and of it only the frames new since the last poll (ScopeMirror).
    const size_t need = std::min<size_t>(tracker_.needPitch(sr), devices::SpectrumFeed::kScopeFrames);
    const uint32_t nch = f.scopeChannels();
    const bool four = nch >= 4;
    const uint32_t cL = four ? 2u : 0u, cR = four ? 3u : (nch > 1 ? 1u : 0u);
    (void)mirror_.sync(end, need, nch,
                       [&](uint64_t from, uint32_t k, float* l, float* r) {
                         float* outs[4] = {nullptr, nullptr, nullptr, nullptr};
                         outs[cL] = l;
                         if (cR != cL) outs[cR] = r;
                         (void)f.scopeRead(from, k, outs);
                         if (cR == cL) std::memcpy(r, l, sizeof(float) * k);
                       },
                       [](const float* l, const float* r, float* a, size_t k) {
                         for (size_t i = 0; i < k; ++i) {
                           const float v = 0.5f * (l[i] + r[i]);
                           a[i] = std::isfinite(v) ? v : 0.0f;
                         }
                       });
    const dsp::ScopeFrame fr = tracker_.frame(mirror_.a(std::min(need, mirror_.held())), sr, 0.0f, false, /*place=*/false);
    ++analysed_;
    setReading(fr.pitchHz, fr.clarity, clockNow(), true);
    return true;
  }

  void paintBody(ui::FacePainter& p, const ui::Theme& th, bool labels) override {
    syncGuides();
    if (hz_ > 0.0f && nearest_ < 0) setReading(hz_, clarity_, clockNow(), false);  // (the guides just came)
    const bool pitched = hz_ > 0.0f && nearest_ >= 0;
    const bool inTune = pitched && std::fabs(cents_) <= kInTuneCents;
    const Rgba accent = inTune ? kInTune : kOff;
    const Rgba dim = ui::mulAlpha(th.face.ink, 0.55f);
    // The needle's scale: its centre tick, its ends (the half-gap each side), halfway marks.
    const float half = 0.5f * (kNeedleX1 - kNeedleX0);
    p.line({kNeedleX0, kNeedleY}, {kNeedleX1, kNeedleY}, 1.0f, th.device.displayGrid);
    p.line({kCx, kNeedleY - 7.0f}, {kCx, kNeedleY + 7.0f}, 1.2f, th.device.displayGridMajor);
    for (const float k : {-1.0f, -0.5f, 0.5f, 1.0f}) {
      const float x = kCx + k * half;
      p.line({x, kNeedleY - (std::fabs(k) == 1.0f ? 5.0f : 3.0f)}, {x, kNeedleY + 3.0f}, 1.0f, th.device.displayGrid);
    }
    // The history strip: its centre line (in tune), the cents of the last `hist` seconds.
    p.line({kStrip.x0, 0.5f * (kStrip.y0 + kStrip.y1)}, {kStrip.x1, 0.5f * (kStrip.y0 + kStrip.y1)}, 0.8f, th.device.displayGrid);
    paintHistory(p, th);
    if (pitched) {
      const float x = kCx + static_cast<float>(std::clamp(cents_ / std::max(halfStep_, 1e-6), -1.0, 1.0)) * half;
      p.triangle({x, kNeedleY + 1.0f}, {x - 4.5f, kNeedleY - 9.0f}, {x + 4.5f, kNeedleY - 9.0f}, accent);
      p.line({x, kNeedleY - 9.0f}, {x, kNeedleY + 7.0f}, 1.6f, accent);
    }
    if (!labels) return;
    char buf[64];
    if (pitched) {
      p.textAligned({kCx, kNameY}, name_, kNamePx, inTune ? kInTune : th.face.ink, 0.5f);
      std::snprintf(buf, sizeof buf, "%+.1f \xC2\xA2", cents_);
      p.textAligned({kCx, kCentsY}, buf, kCentsPx, accent, 0.5f);
      std::snprintf(buf, sizeof buf, "%.2f Hz", static_cast<double>(hz_));
      p.textAligned({12.0f, 15.0f}, buf, kLabelPx + 1.0f, th.face.ink, 0.0f);
      std::snprintf(buf, sizeof buf, "\xC2\xB1%.1f", halfStep_);
      p.textAligned({kNeedleX1, kNeedleY + 9.0f}, buf, kLabelPx, dim, 1.0f);
    } else {
      p.textAligned({kCx, kNameY}, "\xE2\x80\x93", kNamePx, dim, 0.5f);
      p.textAligned({kCx, kCentsY}, "no pitch", kCentsPx, dim, 0.5f);
    }
    if (referenceHz_ > 0.0)
      std::snprintf(buf, sizeof buf, "%s %.2f Hz", tuningKnown_ ? "ref" : "12-EDO, A", tuningKnown_ ? referenceHz_ : 440.0);
    else
      std::snprintf(buf, sizeof buf, "no tuning");
    p.textAligned({12.0f, 26.0f}, buf, kLabelPx, dim, 0.0f);
  }

  bool ownDescribe(int32_t, std::string& title, std::string& body) const override {
    title = "Tuner";
    body = "The pitch passing through, as the nearest note of the track's tuning and the cents off it (green: within "
           "3 cents); the needle reaches its end where the next note would be nearer. Below: the last seconds of it. "
           "SET: the detector's range and clarity floor, the history's length.";
    return true;
  }

private:
  struct Point {
    double t = 0.0;
    float cents = 0.0f;  // NaN: unpitched
  };

  void trackerSettings() {
    dsp::ScopeSettings s;
    s.timebase = dsp::ScopeSettings::Timebase::Pitch;
    s.lock = dsp::ScopeSettings::Lock::Constant;
    s.source = dsp::ScopeSettings::PitchSource::Detect;
    s.minHz = static_cast<float>(opts_[tMin]);
    s.maxHz = static_cast<float>(std::max(opts_[tMax], opts_[tMin] * 2.0));
    s.clarity = static_cast<float>(opts_[tClarity]);
    const dsp::ScopeSettings& was = tracker_.settings();
    if (was.minHz != s.minHz || was.maxHz != s.maxHz || was.clarity != s.clarity || was.source != s.source ||
        was.timebase != s.timebase || was.lock != s.lock)
      tracker_.setSettings(s);
  }

  // The tuning's degrees over the audible range: the track's (fetched again when the target says they may have moved),
  // else 12-EDO at A 440.
  void syncGuides() {
    const uint64_t key = hasTarget() ? target().guidesKey() : 0;
    if (guidesValid_ && key == guidesKey_) return;
    guidesValid_ = true;
    guidesKey_ = key;
    names_.clear();
    degrees_.clear();
    nearest_ = -1;
    if (hasTarget()) {
      target().pitchGuides(8.0f, 20000.0f, guides_);
      for (const PitchGuide& g : guides_) degrees_.push_back({static_cast<double>(g.hz), g.degree, g.equave});
    }
    tuningKnown_ = !degrees_.empty();
    referenceHz_ = 0.0;
    if (!tuningKnown_) {
      for (int m = 0; m < 136; ++m) degrees_.push_back({440.0 * std::exp2((m - 69) / 12.0), m % 12, m / 12});
      referenceHz_ = 440.0;
    }
    for (const Degree& d : degrees_)
      if (tuningKnown_ && d.degree == 0 && d.equave == 0) referenceHz_ = d.hz;
  }

  std::string degreeName(size_t i) {
    const Degree& d = degrees_[i];
    if (!tuningKnown_) {  // 12-EDO, Live's octaves (C3 = middle C), as the Oscilloscope names
      static constexpr const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
      char buf[16];
      std::snprintf(buf, sizeof buf, "%s%d", kNames[d.degree], d.equave - 2);
      return buf;
    }
    const auto key = static_cast<int64_t>(d.equave) * 65536 + d.degree;
    if (const auto it = names_.find(key); it != names_.end()) return it->second;
    std::string n = hasTarget() ? target().pitchName({static_cast<float>(d.hz), d.degree, d.equave}) : std::string();
    if (n.empty()) n = std::to_string(d.degree);
    names_.emplace(key, n);
    return n;
  }

  // A reading (hz <= 0: none): the nearest degree, the cents off it, the needle's span; into the history when `record`.
  void setReading(float hz, float clarity, double now, bool record) {
    hz_ = hz > 0.0f && std::isfinite(hz) ? hz : 0.0f;
    clarity_ = clarity;
    syncGuides();
    nearest_ = -1;
    if (hz_ > 0.0f && !degrees_.empty()) {
      const double f = hz_;
      const auto it = std::lower_bound(degrees_.begin(), degrees_.end(), f, [](const Degree& d, double x) { return d.hz < x; });
      size_t i = static_cast<size_t>(it - degrees_.begin());
      if (i == degrees_.size() || (i > 0 && std::log2(f / degrees_[i - 1].hz) < std::log2(degrees_[i].hz / f))) i = i == 0 ? 0 : i - 1;
      nearest_ = static_cast<int32_t>(i);
      cents_ = 1200.0 * std::log2(f / degrees_[i].hz);
      const double below = i > 0 ? 1200.0 * std::log2(degrees_[i].hz / degrees_[i - 1].hz) : 0.0;
      const double above = i + 1 < degrees_.size() ? 1200.0 * std::log2(degrees_[i + 1].hz / degrees_[i].hz) : 0.0;
      halfStep_ = 0.5 * std::max({below, above, 1.0});
      if (i != nameOf_ || name_.empty()) {
        name_ = degreeName(i);
        nameOf_ = i;
      }
    }
    if (!record) return;
    history_.push_back({now, nearest_ >= 0 ? static_cast<float>(cents_ / std::max(halfStep_, 1e-6)) : std::nanf("")});
    const double keep = opts_[tHistory];
    size_t drop = 0;
    while (drop < history_.size() && now - history_[drop].t > keep) ++drop;
    if (history_.size() - drop > kMaxHistory) drop = history_.size() - kMaxHistory;
    if (drop > 0) history_.erase(history_.begin(), history_.begin() + static_cast<std::ptrdiff_t>(drop));
  }

  // The history: each point's offset as a share of its own needle span (−1 … 1), newest on the right; a gap where
  // nothing was pitched.
  void paintHistory(ui::FacePainter& p, const ui::Theme& th) {
    if (history_.empty()) return;
    const double now = history_.back().t, span = std::max(1.0, opts_[tHistory]);
    const float mid = 0.5f * (kStrip.y0 + kStrip.y1), h = 0.5f * (kStrip.y1 - kStrip.y0) - 1.0f;
    pts_.clear();
    auto flush = [&] {
      if (pts_.size() >= 2) p.polyline(pts_, 1.3f, th.device.curve);
      else if (pts_.size() == 1) p.disc(pts_[0], 1.2f, th.device.curve);
      pts_.clear();
    };
    for (const Point& q : history_) {
      if (!std::isfinite(q.cents)) {
        flush();
        continue;
      }
      const float x = kStrip.x1 - static_cast<float>((now - q.t) / span) * (kStrip.x1 - kStrip.x0);
      if (x < kStrip.x0) continue;
      pts_.push_back({x, mid - std::clamp(q.cents, -1.0f, 1.0f) * h});
    }
    flush();
  }

  dsp::ScopeTracker tracker_;
  ScopeMirror mirror_;  // SW.P8: the detector's window, read incrementally
  bool settledRead_ = false;
  uint64_t analysed_ = 0;  // SW.P8: tracker frames run
  uint64_t lastEnd_ = 0;
  // The tuning.
  bool guidesValid_ = false, tuningKnown_ = false;
  uint64_t guidesKey_ = 0;
  std::vector<PitchGuide> guides_;
  std::vector<Degree> degrees_;  // ascending Hz
  std::unordered_map<int64_t, std::string> names_;
  double referenceHz_ = 0.0;
  // The reading.
  float hz_ = 0.0f, clarity_ = 0.0f;
  int32_t nearest_ = -1;
  size_t nameOf_ = static_cast<size_t>(-1);
  double cents_ = 0.0, halfStep_ = 50.0;
  std::string name_;
  std::vector<Point> history_;
  std::vector<Vec2> pts_;
};

}  // namespace

std::unique_ptr<MetaFace> makeTunerFace(const meta::Type& t) { return std::make_unique<TunerFace>(t); }

bool tunerShown(const MetaFace& f, TunerShown& out) {
  const auto* t = dynamic_cast<const TunerFace*>(&f);
  if (t == nullptr) return false;
  t->shown(out);
  return true;
}

bool tunerTestReading(MetaFace& f, float hz, float clarity, std::span<const float> trail) {
  auto* t = dynamic_cast<TunerFace*>(&f);
  if (t == nullptr) return false;
  t->testReading(hz, clarity, trail);
  return true;
}

}  // namespace pq::views
