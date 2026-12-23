// The audio sequence image (T5.4): pq/engine/audio_sequence.h.
#include "pq/engine/audio_sequence.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <string>

#include "pq/dsp/complex_stream.h"
#include "pq/dsp/resample.h"
#include "pq/dsp/warp.h"

namespace pq::engine {

namespace {

using dsp::toFixed;

Error audioError(std::string m) { return Error{ErrorCode::InvalidArgument, "audio sequence: " + std::move(m), {}}; }

// GR.13: a clip's warp Rc over the song ticks [y0, y1) it plays: whether any piece moves it, the slopes dx/dy of Rc⁻¹
// there (the rate factors the resampler tables must cover) and a key of the moving pieces (a swap keeps a voice on an
// equal key).
struct WarpScan {
  bool warped = false;
  uint64_t key = 0;
  double slopeLo = 1.0, slopeHi = 1.0;
};
WarpScan scanWarp(const TimeWarp& w, Ticks y0, Ticks y1) {
  WarpScan r;
  if (w.identity()) return r;
  WarpCursor cur;
  uint64_t h = 1469598103934665603ull;
  auto mix = [&](Ticks v) {
    h ^= static_cast<uint64_t>(v);
    h *= 1099511628211ull;
  };
  double lo = 1e300, hi = 0.0;
  for (Ticks y = y0; y < y1;) {
    const pq::WarpSegment g = w.segmentAtY(y, cur);
    const double sl = static_cast<double>(g.dx) / static_cast<double>(g.dy);
    lo = std::min(lo, sl);
    hi = std::max(hi, sl);
    if (!g.identity()) {
      r.warped = true;
      mix(g.x0);
      mix(g.y0);
      mix(g.dx);
      mix(g.dy);
    }
    if (g.yEnd == kNoWarpKnot || g.yEnd <= y) break;
    y = g.yEnd;
  }
  if (!r.warped) return r;
  r.key = h | 1u;
  r.slopeLo = lo;
  r.slopeHi = hi;
  return r;
}

// The resampler stretches a read at rates [lo, hi] can need (with margins), mip levels included (as RePitch's).
void insertRateRange(std::set<uint32_t>& qs, double lo, double hi) {
  for (uint32_t q = dsp::sincStretchQ(hi * 1.02); q <= dsp::sincStretchQ(lo * 0.98); ++q) qs.insert(q);
  // A read at rate r > 2^L may use level L (at r / 2^L in (1, 2] when the sample has the level it wants, above when
  // it has fewer levels).
  for (uint32_t L = 1; L <= dsp::mipLevelFor(hi * 1.02, dsp::kMaxMipLevels); ++L) {
    const double sc = std::ldexp(1.0, -static_cast<int>(L));
    for (uint32_t q = dsp::sincStretchQ(hi * 1.02 * sc); q <= dsp::sincStretchQ(std::max(lo * 0.98 * sc, 1.0 + 1e-9)); ++q)
      qs.insert(q);
  }
}

}  // namespace

// Whether Complex clip c, heard over the song ticks [from, to), plays its source straight through: its law stays within
// half a frame of a read at k frames per sample from its start. The law is linear between its markers and, at a
// constant tempo, in between: the ends and the markers decide; with tempo changes in the song every beat is looked at.
bool AudioSequenceImage::playsPlain(const Clip& c, const TempoMap& tempo, double sr, Ticks from, Ticks to, double k) {
  if (c.warped || c.formantFactor != 1.0) return false;
  if (c.looped && (c.reverse ? c.contentStart + c.length + (c.start - from) >= c.loop.end : c.contentStart + (to - c.start) > c.loop.end))
    return false;  // it wraps
  const auto content = [&](Ticks t) { return static_cast<double>(c.contentStart + (c.reverse ? c.length - (t - c.start) : t - c.start)); };
  const double s0 = tempo.ticksToSamplesF(c.start, sr), f0 = c.law.frameAt(content(c.start));
  const double step = c.reverse ? -k : k;
  const auto straight = [&](Ticks t) {
    return std::abs(c.law.frameAt(content(t)) - f0 - (tempo.ticksToSamplesF(t, sr) - s0) * step) <= 0.5;
  };
  if (!straight(from) || !straight(to)) return false;
  if (tempo.segmentCount() > 1)
    for (Ticks t = from; t < to; t += kPpq)
      if (!straight(t)) return false;
  for (uint32_t i = 1; i < c.law.count; ++i) {
    const auto x = static_cast<Ticks>(std::llround(c.law.segs()[i].x0)) - c.contentStart;
    const Ticks t = c.start + (c.reverse ? c.length - x : x);
    if (t > from && t < to && !straight(t)) return false;
  }
  return true;
}

// T6.3: a time-stretch clip's read rate, grains / slices (audio_sequence.h "Beats, Tones, Texture").
void AudioSequenceImage::stretchClip(AudioSequenceImage& img, Clip& c, const AudioClipDesc& d, double sr,
                                     std::set<uint32_t>& qs) {
  const uint32_t fileRate =
      d.sample < img.samples_.size() && img.samples_[d.sample].view().sampleRate != 0 ? img.samples_[d.sample].view().sampleRate
                                                                                      : static_cast<uint32_t>(sr);
  const double r = std::clamp(d.stretch.pitchRatio * static_cast<double>(fileRate) / sr, 1.0 / 64.0, 64.0);
  c.pitchRate = r;
  c.pitchStep = toFixed(r);
  c.maxRate = c.peakRate = r;
  qs.insert(dsp::sincStretchQ(r));
  for (uint32_t L = 1; L <= dsp::mipLevelFor(r, dsp::kMaxMipLevels); ++L) qs.insert(dsp::sincStretchQ(std::ldexp(r, -static_cast<int>(L))));
  if (dsp::warpComplex(d.warp)) {  // T6.5: the stretcher's settings (audio_sequence.h "Complex")
    c.seed = d.stretch.seed;
    const dsp::StretchParams fp =  // the formant rule (pq/dsp/complex_stream.h)
        dsp::complexFormants(d.warp, d.stretch.pitchRatio, d.stretch.formants, d.stretch.formantEnvelope);
    c.formantFactor = fp.formant;
    c.formantBase = fp.formantBase;
  }
  if (d.warp == dsp::AudioWarp::Tones || d.warp == dsp::AudioWarp::Texture || dsp::warpComplex(d.warp)) {
    const uint32_t n = dsp::warpGrainFrames(d.stretch.grainSeconds, sr);
    c.grain = n;
    c.hop = n / 2;
    // One window per grain size, shared.
    bool found = false;
    for (const auto& [size, at] : img.windowAt_)
      if (size == n) {
        c.winFirst = at;
        found = true;
      }
    if (!found) {
      c.winFirst = static_cast<uint32_t>(img.windows_.size());
      const std::vector<float> w = dsp::hannWindow(n);
      img.windows_.insert(img.windows_.end(), w.begin(), w.end());
      img.windowAt_.emplace_back(n, c.winFirst);
    }
    const double hr = static_cast<double>(c.hop) * r;
    if (d.warp == dsp::AudioWarp::Tones || dsp::warpComplex(d.warp))
      dsp::warpAlignFor(hr, static_cast<double>(fileRate), &c.alignLen, &c.alignLags);
    if (d.warp == dsp::AudioWarp::Texture) {
      c.jitter = dsp::warpJitterFrames(d.stretch.flux, hr);
      c.seed = d.stretch.seed;
    }
    return;
  }
  // Beats: the slice boundaries over the content the clip can play.
  c.sliceLoop = d.stretch.sliceLoop;
  c.envelope = std::clamp(d.stretch.envelope, 0.0f, 100.0f);
  double cLo = static_cast<double>(d.contentStart), cHi = static_cast<double>(d.contentStart + d.length);
  if (c.looped) {
    cLo = std::min(cLo, static_cast<double>(d.loop.start));
    cHi = static_cast<double>(d.loop.end);
  }
  std::vector<double> b;
  auto grid = [&](Ticks g) {
    g = std::max<Ticks>(g, kPpq / 32);
    for (double x = std::ceil(cLo / static_cast<double>(g)) * static_cast<double>(g); x < cHi && b.size() < kMaxSlices;
         x += static_cast<double>(g))
      b.push_back(x);
  };
  if (d.stretch.granulation > 0) {
    grid(d.stretch.granulation);
  } else if (!d.transients.empty()) {
    for (const double f : d.transients) {
      const double q = c.law.contentAt(f);
      if (q >= cLo && q < cHi && b.size() < kMaxSlices) b.push_back(q);
    }
  } else {
    grid(kPpq / 4);  // transients not analysed (yet): the 1/16 grid
  }
  if (!d.segments.empty())
    for (const WarpSegment& g : d.segments)
      if (static_cast<double>(g.content0) >= cLo && static_cast<double>(g.content0) < cHi) b.push_back(static_cast<double>(g.content0));
  if (c.looped) {
    b.push_back(static_cast<double>(d.loop.start));
    b.push_back(static_cast<double>(d.loop.end));
  }
  std::sort(b.begin(), b.end());
  std::vector<double> u;
  u.reserve(b.size());
  for (const double x : b)
    if (u.empty() || x - u.back() > 1e-6) u.push_back(x);
  c.sliceFirst = static_cast<uint32_t>(img.sliceContent_.size());
  c.sliceCount = static_cast<uint32_t>(u.size());
  for (const double x : u) {
    img.sliceContent_.push_back(x);
    img.sliceFrame_.push_back(c.law.frameAt(x));
  }
}

Result<std::unique_ptr<AudioSequenceImage>> AudioSequenceImage::build(std::span<const AudioTrackDesc> slots,
                                                                        std::vector<ClipSample> samples,
                                                                        const TempoMap& tempo,
                                                                        const AudioBuildOptions& options) {
  if (!(options.sampleRate >= 1000.0)) return audioError("bad sample rate");
  std::unique_ptr<AudioSequenceImage> img(new AudioSequenceImage());
  img->tempo_ = tempo;
  img->tempoSerial_ = options.tempoSerial;
  img->sr_ = options.sampleRate;
  const double sr = options.sampleRate;
  img->sliceFade_ = static_cast<uint32_t>(dsp::warpFadeFrames(sr));
  img->declick_ = options.edgeDeclick ? static_cast<uint32_t>(std::lround(std::max(options.declickSeconds, 0.0) * sr)) : 0u;
  const SampleTime declick = img->declick_;
  img->samples_ = std::move(samples);
  img->warps_ = options.warps;  // GR.13 (not changed after this: the clips' views point into it)
  img->slotFirst_.reserve(slots.size() + 1);
  std::set<uint32_t> qs;  // resampler stretches the clips can need
  // The clips' laws from `from` on point at their segments where these are now.
  const auto placeLaws = [&img](size_t from) {
    for (size_t i = from; i < img->clips_.size(); ++i)
      if (Clip& c = img->clips_[i]; c.segCount != 0) c.law.seg = img->segments_.data() + c.segFirst;
  };
  for (const AudioTrackDesc& tr : slots) {
    img->slotFirst_.push_back(static_cast<uint32_t>(img->clips_.size()));
    const size_t first = img->clips_.size();
    bool anyMoved = false;  // BR22.M: a clip so far has a warp
    for (size_t i = 0; i < tr.clips.size(); ++i) {
      const AudioClipDesc& d = tr.clips[i];
      const SampleTime D = d.declick ? declick : 0;  // FZ.2: a clip without edge declicks
      if (d.length <= 0) return audioError("clip " + std::to_string(d.id) + ": length must be positive");
      if (d.warp == dsp::AudioWarp::Off && !(d.speed > 0.0)) return audioError("clip " + std::to_string(d.id) + ": speed must be positive");
      if (d.warp != dsp::AudioWarp::Off) {
        if (d.segments.empty() && !(d.framesPerTick > 0.0))
          return audioError("clip " + std::to_string(d.id) + ": framesPerTick must be positive");
        for (size_t k = 0; k < d.segments.size(); ++k)
          if (!(d.segments[k].framesPerTick > 0.0) || !std::isfinite(d.segments[k].frame0) ||
              (k > 0 && d.segments[k].content0 <= d.segments[k - 1].content0))
            return audioError("clip " + std::to_string(d.id) + ": warp segments must increase with positive slopes");
        if (dsp::warpStretches(d.warp) && !(d.stretch.pitchRatio > 0.0 && std::isfinite(d.stretch.pitchRatio)))
          return audioError("clip " + std::to_string(d.id) + ": pitchRatio must be positive");
      }
      Clip c;
      c.id = d.id;
      c.sample = d.playable && d.sample < img->samples_.size() && d.gain > 0.0f ? d.sample : kNoSample;
      c.warp = d.warp;
      c.reverse = d.reverse;
      if (d.cutEnd != 0 && (d.cutEnd <= d.start || d.cutEnd > d.start + d.length))
        return audioError("clip " + std::to_string(d.id) + ": cut end outside the clip");
      // GR.13 ("Clip warp"): the clip's warp Rc; every placement below is P(t) = the sample of Rc(t). A Warp Off clip
      // keeps its seconds: Q(t) = its unwarped sample moved by the shift of its start.
      if (d.region.count != 0 && d.region.off + d.region.count > img->warps_.spanCount())
        return audioError("clip " + std::to_string(d.id) + ": warp range outside the warps");
      const TimeWarp rc = img->warps_.view(d.region);
      const bool off = d.warp == dsp::AudioWarp::Off;
      auto P = [&](Ticks t) { return tempo.ticksToSamples(rc.fwd(t), sr); };
      const SampleTime shift = off ? P(d.start) - tempo.ticksToSamples(d.start, sr) : 0;
      auto Q = [&](Ticks t) { return off ? tempo.ticksToSamples(t, sr) + shift : P(t); };
      const bool cut = d.cutEnd != 0 && d.cutEnd < d.start + d.length;
      const Ticks soundEnd = cut ? d.cutEnd : d.start + d.length;
      const bool xout = i + 1 < tr.clips.size() && tr.clips[i + 1].crossfadeIn > 0 && tr.clips[i + 1].start == soundEnd;
      c.bodyStart = P(d.start);
      // The whole clip's end: the content laws (anchors, the reverse mapping) use it, so a cut keeps every instant.
      const SampleTime fullEnd = std::max(Q(d.start + d.length), c.bodyStart + 1);
      if (off && !rc.identity()) {
        // Moved, not stretched: it ends where the groove puts its end (the next clip's start) when that comes first,
        // else after its own seconds; into a crossfade it plays on to the window.
        const SampleTime cap = std::max(P(soundEnd), c.bodyStart + 1);
        c.bodyEnd = xout ? cap : std::min(cap, fullEnd);
      } else {
        c.bodyEnd = cut ? std::min(std::max(P(d.cutEnd), c.bodyStart + 1), fullEnd) : fullEnd;
      }
      const bool cutShort = cut || c.bodyEnd < fullEnd;
      c.playStart = c.bodyStart;
      c.playEnd = c.bodyEnd;
      c.gain = d.gain;
      // Crossfade with the previous clip (the document keeps one only while the two are adjacent).
      const AudioClipDesc& pd = tr.clips[i > 0 ? i - 1 : 0];
      const Ticks prevEnd = pd.cutEnd != 0 ? pd.cutEnd : pd.start + pd.length;
      const bool xin = d.crossfadeIn > 0 && i > 0 && prevEnd == d.start && img->clips_.size() > first;
      // Rc over every song tick the clip can play (its crossfade windows with both neighbours: anchors, so the scan
      // stays on the clip's own pieces). Off reads no warp.
      const Ticks xNext = xout ? tr.clips[i + 1].crossfadeIn : 0;
      const WarpScan ws =
          off ? WarpScan{}
              : scanWarp(rc, rc.fwd(d.start - (xin ? d.crossfadeIn / 2 : 0)) - 1,
                         rc.fwd(std::max(d.start + d.length, soundEnd + xNext - xNext / 2)) + 2);
      if (ws.warped) {
        c.region = rc;
        c.warped = true;
        c.warpKey = ws.key;
      }
      if (xin) {
        // (Both window ticks are anchors of both clips' warps: the two clips compute the same samples.)
        const Ticks half = d.crossfadeIn / 2;
        c.xinStart = P(d.start - half);
        c.xinEnd = std::max(P(d.start + d.crossfadeIn - half), c.xinStart + 1);
        c.playStart = std::min(c.playStart, c.xinStart);
        Clip& prev = img->clips_.back();
        prev.xoutStart = c.xinStart;
        prev.xoutEnd = c.xinEnd;
        prev.playEnd = std::max(prev.playEnd, c.xinEnd);
        prev.outStart = prev.bodyEnd;  // the crossfade replaces its fade-out and declick
        prev.outCurve = 0.0f;
      }
      // BR22.M: a clip the groove moves beside one it does not (a take, a render: doc::AudioClip::playedTime): the player
      // expects clips in order, sounding together only in a crossfade. The later one wins, as in the document.
      anyMoved = anyMoved || !rc.identity();
      if (anyMoved && img->clips_.size() > first) {
        if (xin) {
          Clip& prev = img->clips_.back();
          prev.bodyEnd = prev.outStart = std::min(prev.bodyEnd, c.xinEnd);
          prev.playEnd = c.xinEnd;
        }
        for (size_t k = img->clips_.size() - (xin ? 1 : 0); k > first; --k) {
          Clip& q = img->clips_[k - 1];
          if (q.playEnd <= c.playStart) break;
          if (q.playStart >= c.playStart) {  // covered from its start
            q.sample = kNoSample;
            q.playStart = q.playEnd = q.bodyStart = q.bodyEnd = q.inEnd = q.outStart = c.playStart;
            q.xinStart = q.xinEnd = q.xoutStart = q.xoutEnd = 0;
            continue;
          }
          q.bodyEnd = q.playEnd = c.playStart;
          q.xoutStart = q.xoutEnd = 0;
          q.outCurve = 0.0f;
          q.inEnd = std::min(q.inEnd, q.bodyEnd);
          q.outStart = q.bodyEnd - std::clamp<SampleTime>(tr.clips[k - 1 - first].declick ? declick : 0, 0, q.bodyEnd - q.bodyStart);
          break;
        }
      }
      const SampleTime body = c.bodyEnd - c.bodyStart;
      if (xin) {
        c.inEnd = c.bodyStart;
      } else {
        SampleTime f = Q(d.start + d.fadeIn) - c.bodyStart;
        c.inCurve = d.fadeInCurve;
        if (f < D) {
          f = D;
          c.inCurve = 0.0f;
        }
        c.inEnd = c.bodyStart + std::clamp<SampleTime>(f, 0, body);
      }
      {
        // A cut clip ends with the edge declick (its fade-out belongs to the end it no longer reaches).
        SampleTime f = cutShort ? 0 : fullEnd - Q(d.start + d.length - d.fadeOut);
        c.outCurve = d.fadeOutCurve;
        if (f < D) {
          f = D;
          c.outCurve = 0.0f;
        }
        c.outStart = c.bodyEnd - std::clamp<SampleTime>(f, 0, body);  // a later crossfade out resets it
      }
      // The straight read ("Off" in the header) from source frame `startFrame` at the clip's start, `speed` frames per second.
      const auto readStraight = [&](double startFrame, double speed) {
        const double k = speed / sr;
        c.step = toFixed(k);
        int64_t a = toFixed(startFrame);
        if (c.sample != kNoSample) {
          const ClipSample& cs = img->samples_[c.sample];
          c.natural = static_cast<double>(cs.pooled ? cs.pooled->info().sampleRate : cs.fixed.sampleRate) == speed;
        }
        if (c.natural) {
          // AQ.19: the instant (unwarped, in samples) the file's first frame plays at, going on from the clip's start (its
          // end when reversed), and the sample it rounds to: by its tick where it has one (a clip's start mostly, also
          // the start its left part had before a cut), so that every part of a clip finds the same one at a tie too.
          const Ticks edge = d.reverse ? d.start + d.length : d.start;
          const double zero = tempo.ticksToSamplesF(edge, sr) + (d.reverse ? 1.0 : -1.0) * (startFrame / k);
          const auto t = static_cast<Ticks>(std::llround(tempo.secondsToTicks(zero / sr)));
          const SampleTime at = std::abs(tempo.ticksToSamplesF(t, sr) - zero) < 1e-4 ? tempo.ticksToSamples(t, sr)
                                                                                    : static_cast<SampleTime>(std::floor(zero + 0.5));
          // The frame at bodyStart (reversed: at fullEnd − 1).
          const SampleTime w = d.reverse ? at - tempo.ticksToSamples(edge, sr) : tempo.ticksToSamples(edge, sr) - at;
          a = toFixed(static_cast<double>(w) * k);
          c.whole = d.reverse ? w + (fullEnd - c.bodyStart - 1) : w;
        }
        if (d.reverse) {
          c.anchor = a + (fullEnd - c.bodyStart - 1) * c.step;  // f(S1 − 1) = startFrame exactly (S1: whole clip)
          c.step = -c.step;
        } else {
          c.anchor = a;
        }
        c.maxRate = c.peakRate = k;
        qs.insert(dsp::sincStretchQ(k));
        for (uint32_t L = 1; L <= dsp::mipLevelFor(k, dsp::kMaxMipLevels); ++L) qs.insert(dsp::sincStretchQ(std::ldexp(k, -static_cast<int>(L))));
      };
      if (d.warp == dsp::AudioWarp::Off) {
        readStraight(d.contentStartFrame, d.speed);
      } else {
        c.start = d.start;
        c.length = d.length;
        c.contentStart = d.contentStart;
        c.loop = d.loop;
        c.looped = contentLooped(d.loop);
        c.segFirst = static_cast<uint32_t>(img->segments_.size());
        if (d.segments.empty()) img->segments_.push_back(dsp::WarpSeg{0.0, 0.0, d.framesPerTick});
        for (const WarpSegment& g : d.segments)
          img->segments_.push_back(dsp::WarpSeg{static_cast<double>(g.content0), g.frame0, g.framesPerTick});
        c.segCount = static_cast<uint32_t>(img->segments_.size()) - c.segFirst;
        c.framesPerTick = img->segments_[c.segFirst].slope;
        // The law (placeLaws sets its segments' address again: the vector may still grow).
        c.law.seg = img->segments_.data() + c.segFirst;
        c.law.count = c.segCount;
        if (c.looped) c.law.setLoop(static_cast<double>(d.loop.start), static_cast<double>(d.loop.end));
        double fptLo = 1e300, fptHi = 0.0;
        for (uint32_t k = c.segFirst; k < c.segFirst + c.segCount; ++k) {
          fptLo = std::min(fptLo, img->segments_[k].slope);
          fptHi = std::max(fptHi, img->segments_[k].slope);
        }
        if (d.warp == dsp::AudioWarp::RePitch) {
          // The rate range over the clip (tempo ramps, the segments' slopes): sampled, plus the ends, with a margin.
          double lo = 1e300, hi = 0.0;
          for (int k = 0; k <= 64; ++k) {
            const double bpm = tempo.bpmAt(rc.fwd(d.start + d.length * k / 64));
            const double tps = bpm * static_cast<double>(kPpq) / (60.0 * sr);
            lo = std::min(lo, fptLo * tps);
            hi = std::max(hi, fptHi * tps);
          }
          lo *= ws.slopeLo;  // GR.13: Rc⁻¹'s slopes over the clip (1 unwarped)
          hi *= ws.slopeHi;
          c.maxRate = hi * 1.02;
          c.peakRate = hi;
          insertRateRange(qs, lo, hi);
        } else {
          stretchClip(*img, c, d, sr, qs);
          if (dsp::warpComplex(d.warp) && c.sample != kNoSample) {
            const double speed = d.stretch.pitchRatio * static_cast<double>(img->samples_[c.sample].view().sampleRate);
            c.plain = speed > 0.0 && playsPlain(c, tempo, sr, d.start - (xin ? d.crossfadeIn / 2 : 0), soundEnd + xNext - xNext / 2, speed / sr);
            if (c.plain) readStraight(c.law.frameAt(static_cast<double>(d.contentStart)), speed);
          }
        }
      }
      img->clips_.push_back(c);
    }
    placeLaws(first);  // AQ.22: sourceFrame below reads them (at the address of before the last clip came in, until now)
    // M5 review M7: a crossfade between two clips that read the same sample with one continuous source law (a split
    // crossfaded back together) is equal gain; equal power would add +3 dB to identical material.
    for (size_t i = first + 1; i < img->clips_.size(); ++i) {
      Clip& c = img->clips_[i];
      Clip& p = img->clips_[i - 1];
      if (c.xinEnd <= c.xinStart || p.xoutStart != c.xinStart || c.sample != p.sample || c.sample == kNoSample ||
          c.warp != p.warp || c.reverse != p.reverse)
        continue;
      bool same = true;
      for (const SampleTime s : {c.xinStart, (c.xinStart + c.xinEnd) / 2, c.xinEnd - 1}) {
        const std::optional<double> a = img->sourceFrame(p, s), b = img->sourceFrame(c, s);
        same = same && a && b && std::abs(*a - *b) <= 1e-3;
      }
      c.xinLinear = p.xoutLinear = same;
    }
    for (size_t i = first; i < img->clips_.size(); ++i) {  // where the static envelope is exactly `gain`
      Clip& c = img->clips_[i];
      c.flatStart = std::max(c.inEnd, c.xinEnd > c.xinStart ? c.xinEnd : c.bodyStart);
      c.flatEnd = std::min(c.outStart, c.xoutEnd > c.xoutStart ? c.xoutStart : c.bodyEnd);
      if (c.flatEnd < c.flatStart) c.flatEnd = c.flatStart;
    }
  }
  img->slotFirst_.push_back(static_cast<uint32_t>(img->clips_.size()));
  placeLaws(0);
  (void)dsp::prepareSincTable(dsp::ResampleQuality::High, 256);
  for (uint32_t q : qs) (void)dsp::prepareSincTable(dsp::ResampleQuality::High, q);
  return img;
}

void setClipWarps(AudioTrackDesc& slot, const TimeWarp& r, WarpPool& pool) {
  std::vector<std::vector<Ticks>> markers(slot.clips.size());
  std::vector<ClipWarpClip> in(slot.clips.size());
  for (size_t i = 0; i < slot.clips.size(); ++i) {
    const AudioClipDesc& d = slot.clips[i];
    if (d.warp != dsp::AudioWarp::Off)
      for (const WarpSegment& g : d.segments) markers[i].push_back(g.content0);
    in[i] = {d.start, d.length, d.contentStart, d.loop, d.reverse, markers[i], d.crossfadeIn, d.cutEnd, d.warp != dsp::AudioWarp::Off};
  }
  std::vector<WarpRange> out;
  addClipWarps(pool, r, in, out);
  for (size_t i = 0; i < slot.clips.size(); ++i) slot.clips[i].region = out[i];
}

double AudioSequenceImage::repitchOffset(const Clip& c, SampleTime s) const noexcept {  // RT-safe
  const double y = tempo_.samplesToTicks(s, sr_);
  return (c.warped ? writtenTick(c, y) : y) - static_cast<double>(c.start);
}

double AudioSequenceImage::writtenTick(const Clip& c, double y) const noexcept {  // RT-safe
  if (!c.warped) return y;
  WarpCursor cur;
  const pq::WarpSegment g = c.region.segmentAtY(static_cast<Ticks>(std::floor(y)), cur);
  return static_cast<double>(g.x0) + (y - static_cast<double>(g.y0)) * (static_cast<double>(g.dx) / static_cast<double>(g.dy));
}

double AudioSequenceImage::playedTick(const Clip& c, double x) const noexcept {  // RT-safe
  if (!c.warped) return x;
  WarpCursor cur;
  // The piece holding floor(x) is the one holding fwd(floor(x)) (fwd is strictly increasing across pieces).
  const pq::WarpSegment g = c.region.segmentAtY(c.region.fwd(static_cast<Ticks>(std::floor(x)), cur), cur);
  return static_cast<double>(g.y0) + (x - static_cast<double>(g.x0)) * (static_cast<double>(g.dy) / static_cast<double>(g.dx));
}

void AudioSequenceImage::warpPieceSamples(const Clip& c, SampleTime t, SampleTime* lo, SampleTime* hi) const noexcept {  // RT-safe
  constexpr SampleTime kFar = INT64_MAX / 4;
  *lo = -kFar;
  *hi = kFar;
  if (!c.warped) return;
  const auto yi = static_cast<Ticks>(std::floor(tempo_.samplesToTicks(t, sr_)));
  WarpCursor cur;
  const pq::WarpSegment g = c.region.segmentAtY(yi, cur);
  // The piece's lower end: its y0 inside a span; in a gap between spans, the end of the span before (none: open).
  const std::span<const WarpSpan> sp = c.region.spans();
  const auto after = std::upper_bound(sp.begin(), sp.end(), yi, [](Ticks v, const WarpSpan& w) noexcept { return v < w.begin; });
  bool hasLo = true;
  Ticks yLo = g.y0;
  if (after == sp.begin()) hasLo = false;
  else if (std::prev(after)->end <= yi) yLo = std::prev(after)->end;
  auto firstSample = [&](Ticks y) { return static_cast<SampleTime>(std::ceil(tempo_.ticksToSamplesF(y, sr_) - 1e-7)); };
  if (hasLo) *lo = std::min(firstSample(yLo), t);
  if (g.yEnd != kNoWarpKnot) *hi = std::max(firstSample(g.yEnd), t + 1);
}

double AudioSequenceImage::contentAt(const Clip& c, SampleTime s) const noexcept {  // RT-safe
  const double o = repitchOffset(c, s);
  return static_cast<double>(c.contentStart) + (c.reverse ? static_cast<double>(c.length) - o : o);
}

double AudioSequenceImage::warpFrame(const Clip& c, SampleTime s) const noexcept {  // RT-safe
  return c.law.frameAt(c.law.fold(contentAt(c, s)));
}

SampleTime AudioSequenceImage::sampleAtOffset(const Clip& c, double o) const noexcept {  // RT-safe
  const double x = playedTick(c, static_cast<double>(c.start) + o);
  const double t0 = std::floor(x);
  const auto ti = static_cast<Ticks>(t0);
  const double f0 = tempo_.ticksToSamplesF(ti, sr_), f1 = tempo_.ticksToSamplesF(ti + 1, sr_);
  return static_cast<SampleTime>(std::ceil(f0 + (x - t0) * (f1 - f0) - 1e-7));
}

std::optional<double> AudioSequenceImage::sourceFrame(const Clip& c, SampleTime s) const {
  if (s < c.playStart || s >= c.playEnd) return std::nullopt;
  if (c.warp == dsp::AudioWarp::Off) {
    const auto p = static_cast<int64_t>(static_cast<uint64_t>(c.anchor) +
                                        static_cast<uint64_t>(s - c.bodyStart) * static_cast<uint64_t>(c.step));
    return static_cast<double>(p) * dsp::k2m32;
  }
  return warpFrame(c, s);
}

}  // namespace pq::engine
