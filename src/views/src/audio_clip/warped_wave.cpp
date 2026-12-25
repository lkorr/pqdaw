// ZW.8: warped_wave.h.
#include "warped_wave.h"

#include <algorithm>
#include <cmath>

#include "pq/core/clip_time.h"
#include "pq/document/audio_clip.h"

namespace pq::views::audio_clip {

PlayedPasses playedPasses(const doc::AudioClip& c, Ticks offset) noexcept {
  PlayedPasses out;
  const Ticks len = c.length - offset;
  if (offset < 0 || len <= 0) return out;
  const ContentLoop l = doc::contentLoop(c);
  const auto add = [&](Ticks from, Ticks to, Ticks at) {  // content from … to, played `at` ticks into the window
    if (to <= from) return;
    const Ticks song = c.reverse ? c.start + c.length - at : c.start + at;  // (it plays the window backwards)
    out.pass[out.count++] = {static_cast<double>(from), static_cast<double>(to), static_cast<double>(song), c.reverse ? -1.0 : 1.0};
  };
  const Ticks first = clipContentAt(c.contentStart, l, offset);
  if (!contentLooped(l)) {
    add(first, first + len, offset);
    return out;
  }
  const Ticks n = std::min(len, l.end - first);
  add(l.start, std::min(first, l.start + len - n), offset + n);  // (the next pass: what lies before the first one's start)
  add(first, first + n, offset);
  return out;
}

namespace {

// The song tick's place in samples, between the ticks too.
double samplesAt(const TempoMap& tm, double rate, double tick) noexcept {
  const double t0 = std::floor(tick);
  const double a = tm.ticksToSamplesF(static_cast<Ticks>(t0), rate), b = tm.ticksToSamplesF(static_cast<Ticks>(t0) + 1, rate);
  return a + (b - a) * (tick - t0);
}

class Maker {
public:
  Maker(const doc::AudioClip& clip, double rate, const TempoMap& tempo, const WaveSources& src, double step, std::vector<WavePiece>& out)
      : clip_(clip), rate_(rate), tempo_(tempo), src_(src), step_(step), out_(out) {
    if (src_.last != nullptr && src_.last->clip != nullptr) {
      was_ = src_.last->clip.get();
      sameLaw_ = was_->sourceBpm == clip_.sourceBpm && was_->markers == clip_.markers;
    }
  }

  // The sample: a piece from marker to marker.
  void file(double a, double b) {
    const std::vector<doc::WarpMarker>& m = clip_.markers;
    auto it = std::partition_point(m.begin(), m.end(), [a](const doc::WarpMarker& x) { return static_cast<double>(x.content) <= a; });
    double fa = doc::warpFrameAt(clip_, rate_, a);
    const auto to = [&](double c) {
      const double fc = doc::warpFrameAt(clip_, rate_, c);
      out_.push_back({a, c, fa, fc, WaveFrom::File});
      a = c, fa = fc;
    };
    for (; it != m.end() && static_cast<double>(it->content) < b; ++it) to(static_cast<double>(it->content));
    to(b);
  }

  void played(const PlayedPass& p, double a, double b) {
    if (src_.now != nullptr) return render(*src_.now, clip_.start, a, b, p.songAt(a), p.songAt(b), WaveFrom::Now);
    if (src_.parts == nullptr) return before(p, a, b);
    const RenderedWave& w = src_.parts->wave;
    const TempoMap& tm = w.tempo(tempo_);
    const SampleTime s0 = tm.ticksToSamples(clip_.start, w.rate);
    const std::vector<std::pair<int64_t, int64_t>>& done = src_.parts->done;
    double at = a;
    for (size_t i = 0; i < done.size(); ++i) {
      const auto& [f0, f1] = done[p.dir > 0.0 ? i : done.size() - 1 - i];  // (in the order of the content)
      double lo = p.contentAt(tm.samplesToTicks(s0 + f0, w.rate)), hi = p.contentAt(tm.samplesToTicks(s0 + f1, w.rate));
      if (hi < lo) std::swap(lo, hi);
      lo = std::max(lo, at), hi = std::min(hi, b);
      if (!(hi > lo)) continue;
      if (lo > at) before(p, at, lo);
      render(w, clip_.start, lo, hi, p.songAt(lo), p.songAt(hi), WaveFrom::Now);
      at = hi;
    }
    if (at < b) before(p, at, b);
  }

private:
  // Content a … b, played from song tick ta to tb of the clip rendered, which starts at `start`.
  void render(const RenderedWave& w, Ticks start, double a, double b, double ta, double tb, WaveFrom from) {
    const TempoMap& tm = w.tempo(tempo_);
    const auto s0 = static_cast<double>(tm.ticksToSamples(start, w.rate));
    const int n = tm.segmentCount() == 1 || !(step_ > 0.0) ? 1 : static_cast<int>(std::clamp(std::ceil((b - a) / step_), 1.0, 4096.0));
    double c = a, f = samplesAt(tm, w.rate, ta) - s0;
    for (int i = 1; i <= n; ++i) {
      const double u = static_cast<double>(i) / n, c1 = i == n ? b : a + (b - a) * u;
      const double f1 = samplesAt(tm, w.rate, ta + (tb - ta) * u) - s0;
      out_.push_back({c, c1, f, f1, from});
      c = c1, f = f1;
    }
  }

  double wasAt(double content) const noexcept {  // where the older clip had what lies there now
    return sameLaw_ ? content : doc::warpContentAt(*was_, rate_, doc::warpFrameAt(clip_, rate_, content));
  }
  double nowAt(double content) const noexcept {
    return sameLaw_ ? content : doc::warpContentAt(clip_, rate_, doc::warpFrameAt(*was_, rate_, content));
  }

  // The render before, stretched; the sample where it holds nothing.
  void before(const PlayedPass& p, double a, double b) {
    if (was_ == nullptr) return file(a, b);
    // Of a loop, the pass it is now.
    const double into = p.dir > 0.0 ? p.song - static_cast<double>(clip_.start) : static_cast<double>(clip_.start + clip_.length) - p.song;
    PlayedPasses old = playedPasses(*was_, static_cast<Ticks>(std::llround(into)));
    if (old.count == 0) old = playedPasses(*was_);
    // Linear between the markers of both and the ends of what it holds.
    cuts_.clear();
    const auto cut = [&](double c) {
      if (c > a && c < b) cuts_.push_back(c);
    };
    if (!sameLaw_) {
      for (const doc::WarpMarker& m : clip_.markers) cut(static_cast<double>(m.content));
      for (const doc::WarpMarker& m : was_->markers) cut(doc::warpContentAt(clip_, rate_, m.sourceFrame));
    }
    for (const PlayedPass& q : old.view()) cut(nowAt(q.c0)), cut(nowAt(q.c1));
    std::sort(cuts_.begin(), cuts_.end());
    cuts_.push_back(b);
    for (double x = a; const double y : cuts_) {
      if (!(y > x)) continue;
      const double mid = wasAt(0.5 * (x + y));
      const auto q = std::find_if(old.view().begin(), old.view().end(), [mid](const PlayedPass& o) { return mid >= o.c0 && mid < o.c1; });
      if (q != old.view().end()) render(*src_.last, was_->start, x, y, q->songAt(wasAt(x)), q->songAt(wasAt(y)), WaveFrom::Last);
      else file(x, y);
      x = y;
    }
  }

  const doc::AudioClip& clip_;
  double rate_;
  const TempoMap& tempo_;
  const WaveSources& src_;
  double step_;
  std::vector<WavePiece>& out_;
  const doc::AudioClip* was_ = nullptr;
  bool sameLaw_ = false;
  std::vector<double> cuts_;
};

}  // namespace

void wavePieces(const doc::AudioClip& clip, double rate, const TempoMap& tempo, std::span<const PlayedPass> played,
                const WaveSources& src, double c0, double c1, double step, std::vector<WavePiece>& out) {
  out.clear();
  if (!(c1 > c0)) return;
  Maker make(clip, rate, tempo, src, step, out);
  if (src.now != nullptr || src.parts != nullptr || src.last != nullptr)
    for (const PlayedPass& p : played) {
      const double a = std::max(c0, p.c0), b = std::min(c1, p.c1);
      if (!(b > a)) continue;
      if (a > c0) make.file(c0, a);
      make.played(p, a, b);
      c0 = b;
    }
  if (c1 > c0) make.file(c0, c1);
}

}  // namespace pq::views::audio_clip
