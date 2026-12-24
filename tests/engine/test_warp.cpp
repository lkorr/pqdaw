// T6.3: the warp engine I (docs/plans/M6.md T6.3; pq/engine/audio_sequence.h "Beats, Tones, Texture", clip_player.h):
//   - Re-Pitch with warp markers: every segment's source position is exact (rubato: four segments of different speeds)
//   - Beats: a 120 BPM drum loop played at 90 / 150 BPM keeps every hit within ±1 ms of the warped grid (grid slices and
//     transient slices), its spectral centroid within 2 %; every loop mode renders
//   - Tones: a 220 Hz sine played at 0.5× / 2× the tempo stays at 220 Hz ±0.5 ¢; transposed +3 steps of 31-EDO it is
//     exactly 3·1200/31 ¢ higher (±0.5 ¢); Texture keeps the level of a stationary source
//   - renders bit-identical across engine blocks 64 / 1000 (every mode; loops, reverse, a tempo ramp)
//   - a gain-only edit while playing keeps the voice (seamless: after the 2 ms ramp, bit-identical to a render at the
//     new gain); streamed (offline blocking fills) == resident bit for bit, every mode
//   - RtScope over every mode (streamed and resident, swaps, slice claims)
// T6.5, Complex / Complex Pro (the stretch pool, pq/dsp/stretch_pool.h): every test above covers them too (they are
// in everyMode()), and
//   - a 220 Hz sine at 0.5× / 2× stays within ±1 ¢ over two consecutive 1.4 s windows; +3 steps of 31-EDO likewise
//   - sample-aligned (no latency: at the source tempo the output lines up with the source to the frame; silent before
//     the clip; the first 20 ms within -80 dB of the source); a drum loop's onsets stay within ±2.5 ms of the warped
//     grid at 90 / 150 BPM (the vocoder smears attacks; Beats keeps them within ±1 ms)
//   - Complex Pro keeps a vowel's formants at +7 st (shift < 5 %), Complex moves them with the pitch (> 30 %)
//   - an exhausted pool plays Complex as Tones (counted, identical to a Tones clip, no click); deterministic renders
#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <functional>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/epoch_reclaimer.h"
#include "pq/dsp/fft.h"
#include "pq/dsp/sample_slot.h"
#include "pq/dsp/sampler_stretch.h"
#include "pq/engine/audio_sequence.h"
#include "pq/engine/clip_player.h"
#include "pq/engine/timeline.h"
#include "pq/media/sample_pool.h"
#include "pq/media/transients.h"
#include "pq/media/wav_file.h"

namespace {

namespace e = pq::engine;
namespace fs = std::filesystem;
using pq::kPpq;
using pq::SampleTime;
using pq::Ticks;

constexpr double kSr = 48000.0;
constexpr int64_t kG = pq::media::kSampleGuardFrames;

struct Frames {
  pq::AlignedBuffer<float> buf;
};

e::ClipSample makeSample(int64_t frames, uint32_t channels, const std::function<float(uint32_t, int64_t)>& fn) {
  auto o = std::make_shared<Frames>();
  const int64_t stride = frames + 2 * kG;
  o->buf = pq::AlignedBuffer<float>(static_cast<size_t>(stride) * channels);
  std::fill(o->buf.data(), o->buf.data() + o->buf.size(), 0.0f);
  e::ClipSample s;
  for (uint32_t c = 0; c < channels; ++c) {
    float* d = o->buf.data() + static_cast<size_t>(c) * stride + kG;
    for (int64_t i = 0; i < frames; ++i) d[i] = fn(c, i);
    s.fixed.data[c] = d;
  }
  s.fixed.frames = s.fixed.residentFrames = frames;
  s.fixed.channels = channels;
  s.fixed.sampleRate = 48000;
  s.owner = o;
  return s;
}

pq::TempoMap tempoMap(std::vector<pq::TempoPoint> pts) {
  auto r = pq::TempoMap::create(pts);
  REQUIRE(r.ok());
  return std::move(r.value());
}

struct Rig {
  e::TimelineConfig cfg;
  std::unique_ptr<e::Timeline> tl;
  pq::TempoMap map;
  int64_t time = 0;

  explicit Rig(uint32_t block = 64, pq::media::StreamPool* streams = nullptr, double sampleRate = kSr, uint32_t tracks = 8) {
    cfg.sampleRate = sampleRate;
    cfg.maxBlockFrames = block;
    cfg.maxTracks = tracks;
    cfg.clipDeclickSeconds = 0.002;
    cfg.streams = streams;
    tl = std::make_unique<e::Timeline>(cfg);
  }
  void tempo(std::vector<pq::TempoPoint> pts) {
    map = tempoMap(pts);
    auto img = e::TempoImage::create(pts, {});
    REQUIRE(img.ok());
    REQUIRE(tl->publishTempo(std::move(img.value())).ok());
  }
  std::unique_ptr<e::AudioSequenceImage> build(std::vector<e::AudioTrackDesc> slots, std::vector<e::ClipSample> samples) const {
    e::AudioBuildOptions o;
    o.sampleRate = cfg.sampleRate;
    auto r = e::AudioSequenceImage::build(slots, std::move(samples), map, o);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
    return std::move(r.value());
  }
  void audio(std::vector<e::AudioTrackDesc> slots, std::vector<e::ClipSample> samples) {
    REQUIRE(tl->publishAudio(build(std::move(slots), std::move(samples))).ok());
  }
  void play(Ticks t = 0) {
    e::TransportCommand c;
    c.kind = e::TransportCommandKind::Play;
    c.tick = t;
    tl->apply(c);
  }
  std::vector<float> render(uint64_t frames, uint32_t slot = 0, uint32_t ch = 0, std::vector<float>* right = nullptr) {
    std::vector<float> out;
    out.reserve(frames);
    for (uint64_t done = 0; done < frames;) {
      const auto n = static_cast<uint32_t>(std::min<uint64_t>(cfg.maxBlockFrames, frames - done));
      tl->process(time, n);
      time += n;
      const float* const* chans = tl->clipPlayer().channels();
      out.insert(out.end(), chans[slot * e::kClipChannels + ch], chans[slot * e::kClipChannels + ch] + n);
      if (right != nullptr) right->insert(right->end(), chans[slot * e::kClipChannels + 1], chans[slot * e::kClipChannels + 1] + n);
      done += n;
    }
    return out;
  }
};

double fptAt(double bpm) { return kSr * 60.0 / (bpm * static_cast<double>(kPpq)); }

e::AudioClipDesc warped(pq::dsp::AudioWarp w, uint32_t id, Ticks start, Ticks length, double sourceBpm) {
  e::AudioClipDesc c;
  c.id = id;
  c.warp = w;
  c.start = start;
  c.length = length;
  c.framesPerTick = fptAt(sourceBpm);
  c.stretch.seed = id;
  return c;
}

// |DTFT| of a Hann-windowed stretch at f Hz.
double dtftMag(const std::vector<float>& x, size_t from, size_t n, double f) {
  const double w = 2.0 * std::numbers::pi * f / kSr;
  double re = 0.0, im = 0.0;
  // Rotating phasor in double, renormalised (a direct sum: no bin bias).
  double c = 1.0, s = 0.0;
  const double cw = std::cos(w), sw = std::sin(w);
  for (size_t i = 0; i < n; ++i) {
    const double h = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(n));
    const double y = h * x[from + i];
    re += y * c;
    im -= y * s;
    const double c2 = c * cw - s * sw;
    s = s * cw + c * sw;
    c = c2;
    if ((i & 4095) == 4095) {
      const double m = std::sqrt(c * c + s * s);
      c /= m;
      s /= m;
    }
  }
  return std::sqrt(re * re + im * im);
}

// The frequency of the strongest component near `guess` (±3 Hz, golden-section on the windowed DTFT).
double peakHz(const std::vector<float>& x, size_t from, size_t n, double guess) {
  double lo = guess - 3.0, hi = guess + 3.0;
  double best = lo, bestM = -1.0;
  for (double f = lo; f <= hi; f += 0.05) {  // coarse: avoid a side lobe
    const double m = dtftMag(x, from, n, f);
    if (m > bestM) {
      bestM = m;
      best = f;
    }
  }
  lo = best - 0.05;
  hi = best + 0.05;
  const double g = (std::sqrt(5.0) - 1.0) / 2.0;
  double a = hi - g * (hi - lo), b = lo + g * (hi - lo);
  double fa = dtftMag(x, from, n, a), fb = dtftMag(x, from, n, b);
  for (int i = 0; i < 40; ++i) {
    if (fa > fb) {
      hi = b;
      b = a;
      fb = fa;
      a = hi - g * (hi - lo);
      fa = dtftMag(x, from, n, a);
    } else {
      lo = a;
      a = b;
      fa = fb;
      b = lo + g * (hi - lo);
      fb = dtftMag(x, from, n, b);
    }
  }
  return 0.5 * (lo + hi);
}

double cents(double f, double ref) { return 1200.0 * std::log2(f / ref); }

// ---- The drum loop: 120 BPM, 2 bars, a hit on every eighth (kick / hat / snare / hat) --------------------------

constexpr int64_t kHitFrames = 12000;  // an eighth at 120 BPM
constexpr int kHits = 16;

float drum(int64_t i) {
  const int64_t h = i / kHitFrames;
  const double t = static_cast<double>(i - h * kHitFrames) / kSr;
  uint32_t z = static_cast<uint32_t>(i) * 747796405u + 2891336453u;
  z = ((z >> ((z >> 28u) + 4u)) ^ z) * 277803737u;
  const double noise = static_cast<double>((z >> 22u) ^ z) / 4294967296.0 * 2.0 - 1.0;
  switch (h % 4) {
    case 0: {  // kick: a falling sine and a click
      const double ph = 2.0 * std::numbers::pi * (50.0 * t + 70.0 * 0.04 * (1.0 - std::exp(-t / 0.04)));
      return static_cast<float>(0.8 * std::sin(ph + 0.6) * std::exp(-t / 0.08) + 0.3 * noise * std::exp(-t / 0.002));
    }
    case 2:  // snare: noise and a tone
      return static_cast<float>(0.5 * noise * std::exp(-t / 0.05) + 0.3 * std::sin(2.0 * std::numbers::pi * 190.0 * t + 0.4) *
                                                                       std::exp(-t / 0.03));
    default:  // hat
      return static_cast<float>(0.35 * noise * std::exp(-t / 0.012));
  }
}

// Where the hit that starts at source frame `srcStart` sits in the output near `e`: the lag in [−10, 10] ms that best
// correlates its first 40 ms (normalised), so tails of the hit before do not matter.
int64_t hitNear(const std::vector<float>& y, int64_t e, const std::vector<float>& src, int64_t srcStart) {
  constexpr int64_t kLen = 1920, kReach = 480;
  double best = -1e300;
  int64_t at = 0;
  for (int64_t lag = -kReach; lag <= kReach; ++lag) {
    const int64_t o = e + lag;
    if (o < 0 || o + kLen > static_cast<int64_t>(y.size())) continue;
    double num = 0.0, en = 0.0;
    for (int64_t i = 0; i < kLen; ++i) {
      const double a = y[static_cast<size_t>(o + i)], b = src[static_cast<size_t>(srcStart + i)];
      num += a * b;
      en += a * a;
    }
    const double sc = en > 0.0 ? num / std::sqrt(en) : 0.0;
    if (sc > best) {
      best = sc;
      at = lag;
    }
  }
  return at;
}

double centroid(const std::vector<float>& y, size_t from, size_t to) {
  constexpr uint32_t N = 4096;
  pq::dsp::RealFft fft(N);
  std::vector<float> x(N), re(N / 2 + 1), im(N / 2 + 1);
  std::vector<double> mag(N / 2 + 1, 0.0);
  for (size_t at = from; at + N <= to; at += N / 2) {
    for (uint32_t i = 0; i < N; ++i)
      x[i] = y[at + i] * static_cast<float>(0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * i / N));
    fft.forward(x.data(), re.data(), im.data());
    for (uint32_t k = 0; k <= N / 2; ++k) mag[k] += std::sqrt(static_cast<double>(re[k]) * re[k] + static_cast<double>(im[k]) * im[k]);
  }
  double num = 0.0, den = 0.0;
  for (uint32_t k = 2; k <= N / 2; ++k) {
    const double f = k * kSr / N;
    num += f * mag[k];
    den += mag[k];
  }
  return num / den;
}

double rmsOf(const std::vector<float>& x, size_t from, size_t to) {
  double e = 0.0;
  for (size_t i = from; i < to; ++i) e += static_cast<double>(x[i]) * x[i];
  return std::sqrt(e / static_cast<double>(to - from));
}

fs::path writeWav(const char* name, int64_t frames, uint32_t channels, const std::function<float(uint32_t, int64_t)>& fn) {
  const fs::path dir = fs::temp_directory_path() / "pq_warp_tests";
  fs::create_directories(dir);
  const fs::path p = dir / name;
  pq::media::WavWriter w;
  REQUIRE(w.open(p, channels, 48000).ok());
  std::vector<std::vector<float>> buf(channels, std::vector<float>(4096));
  for (int64_t at = 0; at < frames; at += 4096) {
    const auto n = static_cast<uint32_t>(std::min<int64_t>(4096, frames - at));
    std::vector<const float*> ptrs;
    for (uint32_t c = 0; c < channels; ++c) {
      for (uint32_t i = 0; i < n; ++i) buf[c][i] = fn(c, at + i);
      ptrs.push_back(buf[c].data());
    }
    REQUIRE(w.write(ptrs.data(), n).ok());
  }
  REQUIRE(w.close().ok());
  return p;
}

void fillWait(void* user, pq::media::StreamId id, int64_t frames) {
  (void)static_cast<pq::media::SamplePool*>(user)->waitFilled(id, frames);
}

// One clip of every mode (loops, reverse, markers) over one sample: what the identity tests render.
std::vector<e::AudioClipDesc> everyMode() {
  std::vector<e::AudioClipDesc> v;
  e::AudioClipDesc rp = warped(pq::dsp::AudioWarp::RePitch, 1, 0, kPpq * 3, 100.0);
  rp.segments = {{0, 0.0, fptAt(100.0)}, {kPpq, fptAt(100.0) * kPpq, fptAt(140.0)}, {kPpq * 2, fptAt(100.0) * kPpq + fptAt(140.0) * kPpq, fptAt(80.0)}};
  v.push_back(rp);
  e::AudioClipDesc b = warped(pq::dsp::AudioWarp::Beats, 2, kPpq * 3, kPpq * 4, 120.0);
  b.contentStart = kPpq / 8;
  b.loop = {true, kPpq / 2, kPpq * 5 / 2};
  b.stretch.sliceLoop = pq::dsp::WarpSliceLoop::Forward;
  b.stretch.pitchRatio = 1.12;
  b.crossfadeIn = kPpq / 8;
  v.push_back(b);
  e::AudioClipDesc b2 = warped(pq::dsp::AudioWarp::Beats, 3, kPpq * 7, kPpq * 3, 120.0);
  b2.stretch.sliceLoop = pq::dsp::WarpSliceLoop::BackForward;
  b2.stretch.envelope = 60.0f;
  b2.reverse = true;
  v.push_back(b2);
  e::AudioClipDesc t = warped(pq::dsp::AudioWarp::Tones, 4, kPpq * 10, kPpq * 3, 110.0);
  t.loop = {true, kPpq / 4, kPpq * 2};
  t.stretch.pitchRatio = 0.94;
  v.push_back(t);
  e::AudioClipDesc x = warped(pq::dsp::AudioWarp::Texture, 5, kPpq * 13, kPpq * 3, 130.0);
  x.stretch.flux = 40.0f;
  x.reverse = true;
  x.stretch.grainSeconds = 0.05;
  v.push_back(x);
  e::AudioClipDesc t2 = warped(pq::dsp::AudioWarp::Tones, 6, kPpq * 16, kPpq * 2, 120.0);  // pitch rate 1: straight copies
  v.push_back(t2);
  // T6.5: Complex looped and transposed (the stream unfolds through the wraps), Complex Pro reversed with formants.
  e::AudioClipDesc cx = warped(pq::dsp::AudioWarp::Complex, 7, kPpq * 18, kPpq * 3, 105.0);
  cx.contentStart = kPpq / 3;
  cx.loop = {true, kPpq / 2, kPpq * 3 / 2};
  cx.stretch.pitchRatio = 1.09;
  v.push_back(cx);
  e::AudioClipDesc cp = warped(pq::dsp::AudioWarp::ComplexPro, 8, kPpq * 21, kPpq * 2, 135.0);
  cp.reverse = true;
  cp.stretch.pitchRatio = 0.85;
  cp.stretch.formants = 80.0f;
  cp.crossfadeIn = kPpq / 8;
  v.push_back(cp);
  return v;
}

// A Complex clip at its source's tempo and pitch is read plainly, without a stretcher; a content loop that wraps after
// the part a test plays (at `end`, which the clip now outlasts) makes it stretch all the same.
e::AudioClipDesc stretchedAnyway(e::AudioClipDesc c, Ticks end) {
  c.loop = {true, 0, end};
  c.length = std::max(c.length, end + kPpq);
  return c;
}

constexpr Ticks kEveryModeEnd = kPpq * 23;  // the end of everyMode()

float busy(uint32_t c, int64_t i) {
  const double t = static_cast<double>(i) / kSr;
  return static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * 233.0 * t + c) + 0.3 * drum(i % (kHitFrames * kHits)));
}

}  // namespace

TEST_CASE("warp: Re-Pitch with markers reads every segment at its own speed, sample-exactly (rubato)") {
  // A sine of period 64 frames: the output's phase tells the source position.
  const double P = 64.0;
  Rig rig(64);
  rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
  e::AudioClipDesc c = warped(pq::dsp::AudioWarp::RePitch, 1, kPpq / 2, kPpq * 8, 120.0);
  // Markers at beats 0, 2, 3, 5 of content with source frames 0, 40000, 52000, 100000: segments of rate 0.833, 0.5, 1,
  // and beyond the last at 1.
  const double f1 = 40000.0, f2 = 52000.0, f3 = 100000.0;
  c.segments = {{0, 0.0, f1 / (2.0 * kPpq)}, {kPpq * 2, f1, (f2 - f1) / kPpq}, {kPpq * 3, f2, (f3 - f2) / (2.0 * kPpq)}};
  auto img = rig.build({{1, {c}}}, {makeSample(200000, 1, [&](uint32_t, int64_t i) {
                          return static_cast<float>(std::sin(2.0 * std::numbers::pi * static_cast<double>(i) / P));
                        })});
  const e::AudioSequenceImage::Clip& ic = img->clips(0)[0];
  // The law itself: the marker frames at the marker times.
  CHECK(*img->sourceFrame(ic, rig.map.ticksToSamples(c.start + kPpq * 2, kSr)) == doctest::Approx(f1).epsilon(1e-9));
  CHECK(*img->sourceFrame(ic, rig.map.ticksToSamples(c.start + kPpq * 3, kSr)) == doctest::Approx(f2).epsilon(1e-9));
  std::vector<double> law;
  const SampleTime s0 = ic.bodyStart;
  for (SampleTime s = s0; s < ic.bodyEnd; ++s) law.push_back(*img->sourceFrame(ic, s));
  REQUIRE(rig.tl->publishAudio(std::move(img)).ok());
  rig.play(0);
  const std::vector<float> out = rig.render(static_cast<uint64_t>(s0 + static_cast<SampleTime>(law.size())));
  // Fit 256-sample windows across every segment (past the fade in): the phase error in frames.
  double worst = 0.0;
  int windows = 0;
  for (SampleTime w = s0 + 512; w + 256 < s0 + static_cast<SampleTime>(law.size()) - 512; w += 2000) {
    const double fA = law[static_cast<size_t>(w - s0)], fB = law[static_cast<size_t>(w - s0 + 255)];
    const double rate = (fB - fA) / 255.0;
    if (std::abs(rate - (law[static_cast<size_t>(w - s0 + 1)] - fA)) > 1e-6) continue;  // a segment boundary inside
    const double omega = 2.0 * std::numbers::pi * rate / P;
    double sc = 0, ss = 0, cc = 0, cs = 0, s2 = 0;
    for (int i = 0; i < 256; ++i) {
      const double y = out[static_cast<size_t>(w + i)], co = std::cos(omega * i), si = std::sin(omega * i);
      sc += y * co, ss += y * si, cc += co * co, s2 += si * si, cs += co * si;
    }
    const double det = cc * s2 - cs * cs;
    const double a = (sc * s2 - ss * cs) / det, b = (ss * cc - sc * cs) / det;
    double err = std::fmod(std::atan2(a, b) / (2.0 * std::numbers::pi) * P - std::fmod(fA, P) + 10.0 * P, P);
    if (err > P / 2) err -= P;
    worst = std::max(worst, std::abs(err));
    ++windows;
  }
  MESSAGE("Re-Pitch with markers: worst source position error ", worst, " frames over ", windows, " windows");
  CHECK(windows > 50);
  CHECK(worst < 0.01);
}

TEST_CASE("warp: Beats keeps a 120 BPM drum loop's hits within ±1 ms of the warped grid at 90 / 150 BPM") {
  const e::ClipSample loop = makeSample(kHitFrames * kHits, 1, [](uint32_t, int64_t i) { return drum(i); });
  const std::vector<float> src = [&] {
    std::vector<float> v(static_cast<size_t>(kHitFrames * kHits));
    for (size_t i = 0; i < v.size(); ++i) v[i] = drum(static_cast<int64_t>(i));
    return v;
  }();
  const double srcCentroid = centroid(src, 0, src.size());
  // The detector on the loop: every hit, within 0.5 ms (they start on exact frames).
  const float* ch = src.data();
  const std::vector<double> onsets = pq::media::detectTransients(&ch, 1, static_cast<int64_t>(src.size()), 48000);
  REQUIRE(onsets.size() == static_cast<size_t>(kHits));
  for (int h = 0; h < kHits; ++h) CHECK(std::abs(onsets[static_cast<size_t>(h)] - static_cast<double>(h * kHitFrames)) <= 24.0);
  struct Case {
    double bpm;
    Ticks granulation;
    pq::dsp::WarpSliceLoop loopMode;
  };
  for (const Case k : {Case{90.0, kPpq / 4, pq::dsp::WarpSliceLoop::Forward}, Case{150.0, kPpq / 4, pq::dsp::WarpSliceLoop::Forward},
                       Case{90.0, 0, pq::dsp::WarpSliceLoop::BackForward}, Case{150.0, 0, pq::dsp::WarpSliceLoop::Off},
                       Case{90.0, kPpq / 2, pq::dsp::WarpSliceLoop::Off}}) {
    CAPTURE(k.bpm);
    CAPTURE(k.granulation);
    CAPTURE(static_cast<int>(k.loopMode));
    Rig rig(256);
    rig.tempo({{0, k.bpm, pq::TempoCurve::Step}});
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Beats, 1, 0, kPpq * 8, 120.0);
    c.stretch.granulation = k.granulation;
    c.stretch.sliceLoop = k.loopMode;
    c.transients = onsets;
    rig.audio({{1, {c}}}, {loop});
    rig.play(0);
    const SampleTime end = rig.map.ticksToSamples(kPpq * 8, kSr);
    const std::vector<float> out = rig.render(static_cast<uint64_t>(end));
    double worst = 0.0;
    for (int h = 0; h < kHits; ++h) {
      const SampleTime expected = rig.map.ticksToSamples(static_cast<Ticks>(h) * kPpq / 2, kSr);
      const double off = std::abs(static_cast<double>(hitNear(out, expected, src, static_cast<int64_t>(h) * kHitFrames)));
      if (off > 48.0) MESSAGE("hit ", h, ": ", off, " samples from ", expected);
      worst = std::max(worst, off);
    }
    MESSAGE("Beats at ", k.bpm, " BPM: worst hit offset ", worst / 48.0, " ms");
    CHECK(worst <= 48.0);
    const double cen = centroid(out, 0, out.size());
    MESSAGE("centroid ", cen, " Hz (source ", srcCentroid, " Hz)");
    CHECK(std::abs(cen / srcCentroid - 1.0) <= 0.02);
    CHECK(rig.tl->clipPlayer().stats().slicePasses > 0);
  }
}

TEST_CASE("warp: Beats' Envelope gates each slice — at 0 only ~10 ms of the transient sounds, the rest of the gap is silent") {
  const e::ClipSample loop = makeSample(kHitFrames * kHits, 1, [](uint32_t, int64_t i) { return drum(i); });
  std::vector<double> onsets;
  for (int h = 0; h < kHits; ++h) onsets.push_back(static_cast<double>(h * kHitFrames));
  const int64_t X = pq::dsp::warpFadeFrames(kSr);
  // The mapping: 0 → 5X (10 ms), all decay; 100 → the whole gap; in between quadratic in the setting.
  CHECK(pq::dsp::warpEnvelopeFrames(0.0f, kHitFrames, X).audible == 5 * X);
  CHECK(pq::dsp::warpEnvelopeFrames(0.0f, kHitFrames, X).decay == doctest::Approx(5.0 * X));
  CHECK(pq::dsp::warpEnvelopeFrames(50.0f, kHitFrames, X).audible == 5 * X + (kHitFrames - 5 * X) / 4);
  CHECK(pq::dsp::warpEnvelopeFrames(0.0f, 100, X).audible == 100);  // a gap shorter than 10 ms: the whole gap
  for (const float env : {0.0f, 50.0f, 100.0f}) {
    CAPTURE(env);
    Rig rig(256);
    rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Beats, 1, 0, kPpq * 8, 120.0);
    c.stretch.granulation = 0;
    c.stretch.sliceLoop = pq::dsp::WarpSliceLoop::Off;
    c.stretch.envelope = env;
    c.transients = onsets;
    rig.audio({{1, {c}}}, {loop});
    rig.play(0);
    const std::vector<float> out = rig.render(static_cast<uint64_t>(kHitFrames * kHits));
    const int64_t A = env < 100.0f ? pq::dsp::warpEnvelopeFrames(env, kHitFrames, X).audible : kHitFrames;
    double head = 0.0, body = 0.0, tail = 0.0;
    for (int h = 0; h + 1 < kHits; ++h) {
      const int64_t T = static_cast<int64_t>(h) * kHitFrames;
      for (int64_t t = T; t < T + 5 * X; ++t) head += std::abs(out[static_cast<size_t>(t)]);
      for (int64_t t = T + 5 * X; t < T + A; ++t) body += std::abs(out[static_cast<size_t>(t)]);
      for (int64_t t = T + A; t < T + kHitFrames; ++t) tail += std::abs(out[static_cast<size_t>(t)]);
    }
    MESSAGE("Envelope ", env, ": audible ", A, " frames per slice, |head| ", head, ", |body| ", body, ", |tail| ", tail);
    CHECK(head > 1.0);  // the transient itself always sounds
    CHECK(tail == 0.0);  // gated: exactly silent from A to the next slice (100: A is the whole gap)
    if (env == 0.0f) CHECK(body == 0.0);
    else CHECK(body > 1.0);
  }
}

TEST_CASE("warp: Tones keeps a 220 Hz sine at 220 Hz ±0.5 ¢ at 0.5× / 2× tempo; +3 steps of 31-EDO is 3·1200/31 ¢") {
  const e::ClipSample sine = makeSample(static_cast<int64_t>(kSr * 20.0), 1, [](uint32_t, int64_t i) {
    return static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / kSr));
  });
  struct Case {
    double bpm;
    double ratio;
    double expectCents;
  };
  const double steps = 3.0 * 1200.0 / 31.0;
  for (const Case k : {Case{60.0, 1.0, 0.0}, Case{240.0, 1.0, 0.0}, Case{60.0, std::exp2(3.0 / 31.0), steps},
                       Case{240.0, std::exp2(3.0 / 31.0), steps}, Case{120.0, std::exp2(3.0 / 31.0), steps}}) {
    CAPTURE(k.bpm);
    CAPTURE(k.ratio);
    Rig rig(128);
    rig.tempo({{0, k.bpm, pq::TempoCurve::Step}});
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Tones, 1, 0, kPpq * 16, 120.0);
    c.stretch.pitchRatio = k.ratio;
    rig.audio({{1, {c}}}, {sine});
    rig.play(0);
    const std::vector<float> out = rig.render(static_cast<uint64_t>(kSr * 3.2));
    const double f = peakHz(out, 4800, 131072, 220.0 * k.ratio);
    const double err = cents(f, 220.0) - k.expectCents;
    MESSAGE("Tones at ", k.bpm, " BPM, ratio ", k.ratio, ": ", f, " Hz, error ", err, " cents");
    CHECK(std::abs(err) <= 0.5);
    double peak = 0.0;
    for (size_t i = 4800; i < out.size(); ++i) peak = std::max(peak, static_cast<double>(std::abs(out[i])));
    CHECK(peak > 0.35);
    CHECK(peak < 0.65);
    CHECK(rig.tl->clipPlayer().stats().grains > 100);
  }
}

TEST_CASE("warp: Texture keeps a stationary source's level; Flux is deterministic per clip") {
  const e::ClipSample sine = makeSample(static_cast<int64_t>(kSr * 10.0), 1, [](uint32_t, int64_t i) {
    return static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 440.0 * static_cast<double>(i) / kSr));
  });
  std::vector<std::vector<float>> runs;
  for (int run = 0; run < 2; ++run) {
    Rig rig(run == 0 ? 64 : 1000);
    rig.tempo({{0, 70.0, pq::TempoCurve::Step}});
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Texture, 9, 0, kPpq * 8, 120.0);
    c.stretch.flux = 60.0f;
    rig.audio({{1, {c}}}, {sine});
    rig.play(0);
    runs.push_back(rig.render(static_cast<uint64_t>(kSr * 2.0)));
  }
  CHECK(runs[0] == runs[1]);
  double rms = 0.0;
  for (size_t i = 4800; i < runs[0].size(); ++i) rms += static_cast<double>(runs[0][i]) * runs[0][i];
  rms = std::sqrt(rms / static_cast<double>(runs[0].size() - 4800));
  MESSAGE("Texture RMS ", rms, " (source 0.354)");
  CHECK(rms > 0.2);
  CHECK(rms < 0.45);
}

TEST_CASE("warp: every mode renders bit-identically across engine blocks 64 / 1000 (loops, reverse, a ramp)") {
  const e::ClipSample s = makeSample(400000, 2, busy);
  const std::vector<e::AudioClipDesc> all = everyMode();
  for (size_t only = 0; only <= all.size(); ++only)
  for (const bool ramp : {false, true}) {
    CAPTURE(ramp);
    CAPTURE(only);  // all.size(): every clip at once (crossfaded)
    std::vector<std::vector<float>> results;
    for (uint32_t block : {64u, 1000u}) {
      Rig rig(block);
      if (ramp) rig.tempo({{0, 100.0, pq::TempoCurve::Linear}, {kEveryModeEnd, 150.0, pq::TempoCurve::Step}});
      else rig.tempo({{0, 128.0, pq::TempoCurve::Step}});
      std::vector<e::AudioClipDesc> clips = all;
      if (only < all.size()) {
        clips = {all[only]};
        clips[0].crossfadeIn = 0;
      }
      rig.audio({{1, clips}}, {s});
      rig.play(0);
      std::vector<float> r;
      std::vector<float> l = rig.render(static_cast<uint64_t>(rig.map.ticksToSamples(kEveryModeEnd, kSr)), 0, 0, &r);
      l.insert(l.end(), r.begin(), r.end());
      results.push_back(std::move(l));
    }
    size_t diff = 0;
    for (size_t k = 0; k < results[0].size(); ++k) diff += results[1][k] != results[0][k] ? 1u : 0u;
    CHECK(diff == 0);
    double peak = 0.0;
    for (float v : results[0]) peak = std::max(peak, static_cast<double>(std::abs(v)));
    CHECK(peak > 0.2);
  }
}

TEST_CASE("warp: a gain-only edit while playing keeps every stretch voice (seamless)") {
  const e::ClipSample s = makeSample(400000, 2, busy);
  for (const pq::dsp::AudioWarp w : {pq::dsp::AudioWarp::Beats, pq::dsp::AudioWarp::Tones, pq::dsp::AudioWarp::Texture, pq::dsp::AudioWarp::Complex,
                             pq::dsp::AudioWarp::ComplexPro}) {
    CAPTURE(static_cast<int>(w));
    auto clipWith = [&](float gain) {
      e::AudioClipDesc c = warped(w, 1, 0, kPpq * 8, 120.0);
      c.stretch.flux = 30.0f;
      c.stretch.pitchRatio = 1.07;
      c.gain = gain;
      return c;
    };
    // Reference: gain 0.5 from the start.
    Rig ref(64);
    ref.tempo({{0, 97.0, pq::TempoCurve::Step}});
    ref.audio({{1, {clipWith(0.5f)}}}, {s});
    ref.play(0);
    const std::vector<float> want = ref.render(48000);
    // Edited: gain 0.9, then 0.5 at 0.5 s.
    Rig rig(64);
    rig.tempo({{0, 97.0, pq::TempoCurve::Step}});
    rig.audio({{1, {clipWith(0.9f)}}}, {s});
    rig.play(0);
    std::vector<float> got = rig.render(24000);
    rig.audio({{1, {clipWith(0.5f)}}}, {s});
    const std::vector<float> rest = rig.render(24000);
    got.insert(got.end(), rest.begin(), rest.end());
    CHECK(rig.tl->clipPlayer().stats().kept == 1);
    CHECK(rig.tl->clipPlayer().stats().faded == 0);
    // After the 2 ms gain ramp: the same frames as a render at the new gain.
    size_t diff = 0;
    for (size_t i = 24000 + 200; i < 48000; ++i) diff += got[i] != want[i] ? 1u : 0u;
    CHECK(diff == 0);
  }
}

TEST_CASE("AC.fix: a formant edit while playing keeps the Complex Pro voice (no gap) and takes effect at once") {
  const e::ClipSample s = makeSample(400000, 2, busy);
  auto clipWith = [&](float formants, float envelope) {
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::ComplexPro, 1, 0, kPpq * 8, 120.0);
    c.stretch.pitchRatio = 1.26;
    c.stretch.formants = formants;
    c.stretch.formantEnvelope = envelope;
    return c;
  };
  Rig ref(64);
  ref.tempo({{0, 97.0, pq::TempoCurve::Step}});
  ref.audio({{1, {clipWith(100.0f, 128.0f)}}}, {s});
  ref.play(0);
  const std::vector<float> unedited = ref.render(48000);
  Rig rig(64);
  rig.tempo({{0, 97.0, pq::TempoCurve::Step}});
  rig.audio({{1, {clipWith(100.0f, 128.0f)}}}, {s});
  rig.play(0);
  std::vector<float> got = rig.render(24000);
  // A knob drag: a new image every 10 ms for 0.1 s (formants 100 → 0, envelope 128 → 32).
  for (int k = 1; k <= 10; ++k) {
    rig.audio({{1, {clipWith(100.0f - 10.0f * static_cast<float>(k), 128.0f - 9.6f * static_cast<float>(k))}}}, {s});
    const std::vector<float> part = rig.render(480);
    got.insert(got.end(), part.begin(), part.end());
  }
  const std::vector<float> rest = rig.render(48000 - got.size());
  got.insert(got.end(), rest.begin(), rest.end());
  CHECK(rig.tl->clipPlayer().stats().kept == 10);
  CHECK(rig.tl->clipPlayer().stats().faded == 0);
  auto rms = [&](size_t from, size_t n) {
    double e2 = 0.0;
    for (size_t i = from; i < from + n; ++i) e2 += static_cast<double>(got[i]) * got[i];
    return std::sqrt(e2 / static_cast<double>(n));
  };
  const double before = rms(12000, 12000);
  REQUIRE(before > 0.05);
  double quietest = 1e9;
  for (size_t w = 24000; w + 480 <= 48000; w += 480) quietest = std::min(quietest, rms(w, 480));
  CHECK(quietest > 0.3 * before);  // before AC.fix: silent while the voice re-primed
  size_t diff = 0;
  for (size_t i = 36000; i < 48000; ++i) diff += got[i] != unedited[i] ? 1u : 0u;
  CHECK(diff > 6000);  // the new formant settings are heard
}

// AQ.21: any new tempo image faded every clip out and started it again; a Complex clip was silent until it was primed.
TEST_CASE("AQ.21: a time signature change while playing leaves every clip as it sounds") {
  const e::ClipSample cs = makeSample(480000, 1, busy);
  for (const pq::dsp::AudioWarp w : {pq::dsp::AudioWarp::Complex, pq::dsp::AudioWarp::Beats, pq::dsp::AudioWarp::RePitch}) {
    CAPTURE(static_cast<int>(w));
    const std::vector<e::AudioTrackDesc> slots = {{1, {warped(w, 1, 0, kPpq * 8, 110.0)}}};
    auto run = [&](bool change) {
      Rig rig(64);
      rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
      rig.audio(slots, {cs});
      rig.play(0);
      std::vector<float> out = rig.render(48000);
      if (change) {  // as the app publishes it: the same clips, built for the new image, then the image
        const pq::TempoPoint p{0, 120.0, pq::TempoCurve::Step};
        const pq::TimeSigChange sig{0, {3, 4}};
        auto t = e::TempoImage::create({&p, 1}, {&sig, 1});
        REQUIRE(t.ok());
        e::AudioBuildOptions o;
        o.sampleRate = kSr;
        o.tempoSerial = t.value()->serial();
        auto img = e::AudioSequenceImage::build(slots, {cs}, rig.map, o);
        REQUIRE(img.ok());
        REQUIRE(rig.tl->publishAudio(std::move(img.value())).ok());
        REQUIRE(rig.tl->publishTempo(std::move(t.value())).ok());
      }
      const std::vector<float> rest = rig.render(48000);
      out.insert(out.end(), rest.begin(), rest.end());
      if (change) {
        CHECK(rig.tl->stats().tempoSwaps == 2);
        CHECK(rig.tl->stats().audioSwaps == 2);
        CHECK(rig.tl->clipPlayer().stats().faded == 0);
      }
      return out;
    };
    const std::vector<float> as = run(false), changed = run(true);
    float peak = 0.0f;
    for (size_t i = 48000; i < 52800; ++i) peak = std::max(peak, std::abs(as[i]));
    CHECK(peak > 0.05f);
    CHECK((as == changed));
  }
}

// Tempo changes under playing Complex clips, and Complex clips read plainly.
namespace {

// As the app publishes a tempo step: the clips built for the new map, then the map.
void tempoStep(Rig& rig, const std::vector<e::AudioTrackDesc>& slots, const e::ClipSample& s, double bpm) {
  const pq::TempoPoint p{0, bpm, pq::TempoCurve::Step};
  rig.map = tempoMap({p});
  auto t = e::TempoImage::create({&p, 1}, {});
  REQUIRE(t.ok());
  e::AudioBuildOptions o;
  o.sampleRate = kSr;
  o.tempoSerial = t.value()->serial();
  auto img = e::AudioSequenceImage::build(slots, {s}, rig.map, o);
  REQUIRE(img.ok());
  REQUIRE(rig.tl->publishAudio(std::move(img.value())).ok());
  REQUIRE(rig.tl->publishTempo(std::move(t.value())).ok());
}

// A sustained chord: no silence and no attack of its own, so a gap or a click in a render is the player's.
float chordOf(uint32_t c, int64_t i) {
  double v = 0.0;
  for (const double f : {196.0, 247.0, 311.0}) v += 0.2 * std::sin(2.0 * std::numbers::pi * f * static_cast<double>(i) / kSr + c);
  return static_cast<float>(v);
}

struct Smooth {
  double quietest = 1e9;   // the RMS of the quietest 64-frame block
  double step = 0.0;       // the largest |x[i + 1] − x[i]|
  double bend = 0.0;       // the largest |x[i + 1] − 2·x[i] + x[i − 1]|: any click or crossfade stands out of a low chord by far
};
Smooth smoothness(const std::vector<float>& x, size_t from, size_t to) {
  Smooth r;
  for (size_t at = from; at + 64 <= to; at += 64) {
    double e2 = 0.0;
    for (size_t i = at; i < at + 64; ++i) e2 += static_cast<double>(x[i]) * x[i];
    r.quietest = std::min(r.quietest, std::sqrt(e2 / 64.0));
  }
  for (size_t i = from + 1; i + 1 < to; ++i) {
    r.step = std::max(r.step, std::abs(static_cast<double>(x[i + 1]) - x[i]));
    r.bend = std::max(r.bend, std::abs(static_cast<double>(x[i + 1]) - 2.0 * x[i] + x[i - 1]));
  }
  return r;
}

size_t longestSilence(const std::vector<float>& x, size_t from, size_t to) {
  size_t run = 0, worst = 0;
  for (size_t i = from; i < to; ++i) {
    run = std::abs(x[i]) < 1e-5f ? run + 1 : 0;
    worst = std::max(worst, run);
  }
  return worst;
}

}  // namespace

TEST_CASE("a tempo drag while playing: a Complex clip plays through all 20 steps with the voice it has, no gap, no click") {
  const e::ClipSample s = makeSample(48000 * 20, 2, chordOf);
  struct Case {
    double from, by, ratio;  // BPM of the first step's start, per step; pitch ratio
    bool reverse;
  };
  // (120: the source's own tempo — the drag starts on a plain read, and the third one crosses it.)
  for (const pq::dsp::AudioWarp w : {pq::dsp::AudioWarp::Complex, pq::dsp::AudioWarp::ComplexPro})
  for (const Case k : {Case{100.0, 1.0, 1.0, false}, Case{140.0, -1.0, 1.19, false}, Case{110.0, 1.0, 1.0, false},
                       Case{120.0, 1.0, 1.0, false}, Case{120.0, -2.0, 1.0, true}}) {
    CAPTURE(static_cast<int>(w));
    CAPTURE(k.from);
    CAPTURE(k.by);
    CAPTURE(k.ratio);
    e::AudioClipDesc c = warped(w, 1, 0, kPpq * 32, 120.0);
    c.stretch.pitchRatio = k.ratio;
    c.reverse = k.reverse;
    const std::vector<e::AudioTrackDesc> slots = {{1, {c}}};
    Rig rig(64);
    tempoStep(rig, slots, s, k.from);
    rig.play(kPpq * 2);
    std::vector<float> out = rig.render(48000);
    const uint64_t claims = rig.tl->clipPlayer().stats().stretchClaims;
    const uint64_t swaps = rig.tl->stats().tempoSwaps;
    for (int i = 1; i <= 20; ++i) {  // every 16 ms, as a mouse drag's frames
      tempoStep(rig, slots, s, k.from + k.by * i);
      const std::vector<float> part = rig.render(768);
      out.insert(out.end(), part.begin(), part.end());
    }
    const std::vector<float> rest = rig.render(48000);
    out.insert(out.end(), rest.begin(), rest.end());
    const e::ClipPlayerStats& st = rig.tl->clipPlayer().stats();
    CHECK(rig.tl->stats().tempoSwaps == swaps + 20);  // no step waits
    const bool fromPlain = k.from == 120.0;
    CHECK(claims == (fromPlain ? 0u : 1u));
    CHECK(st.stretchClaims == 1);  // one voice, primed once
    CHECK(st.kept >= 20);
    CHECK(st.stretchFallbacks == 0);
    CHECK_FALSE(rig.tl->clipPlayer().swapping());
    const Smooth still = smoothness(out, 24000, 48000), drag = smoothness(out, 48000, out.size());
    MESSAGE("from ", k.from, " by ", k.by, " ratio ", k.ratio, ": quietest block ", still.quietest, " -> ", drag.quietest, ", largest step ", still.step, " -> ", drag.step, ", bend ", still.bend, " -> ", drag.bend);
    CHECK(still.quietest > 0.005);
    CHECK(longestSilence(out, 48000, out.size()) < 64);
    // No 10 ms falls away (the chord's own beats go down to a tenth of it).
    double lowest = 1e9, lowestStill = 1e9;
    for (size_t at = 24000; at + 480 <= 48000; at += 480) lowestStill = std::min(lowestStill, rmsOf(out, at, at + 480));
    for (size_t at = 48000; at + 480 <= out.size(); at += 480) lowest = std::min(lowest, rmsOf(out, at, at + 480));
    CHECK(lowest > 0.4 * lowestStill);
    CHECK(drag.step < 1.25 * still.step);
    if (!fromPlain) CHECK(drag.bend < 1.6 * still.bend);  // (from a plain read: one 2 ms crossfade)
    // In time afterwards: what a voice that starts under the final tempo plays has the same level.
    CHECK(rmsOf(out, out.size() - 24000, out.size()) > 0.8 * rmsOf(out, 24000, 48000));
  }
}

TEST_CASE("a tempo change while playing: the Complex clip is where the new tempo puts it, also the clip and the wrap ahead") {
  // Clicks every quarter beat of the source: after a change they come where the new map has them.
  const e::ClipSample s = makeSample(48000 * 20, 1, [](uint32_t, int64_t i) {
    const double t = static_cast<double>(i % 24000) / kSr;
    return static_cast<float>(0.7 * std::exp(-t / 0.01) * std::sin(2.0 * std::numbers::pi * 900.0 * t));
  });
  const std::vector<e::AudioTrackDesc> slots = {{1, {warped(pq::dsp::AudioWarp::Complex, 1, 0, kPpq * 4, 120.0),
                                                    warped(pq::dsp::AudioWarp::Complex, 2, kPpq * 4, kPpq * 12, 120.0)}}};
  Rig rig(64);
  tempoStep(rig, slots, s, 100.0);
  e::TransportCommand loop;
  loop.kind = e::TransportCommandKind::SetLoop;
  loop.loopEnabled = true;
  loop.loopStart = kPpq * 2;
  loop.loopEnd = kPpq * 8;
  rig.tl->apply(loop);
  rig.play(0);
  (void)rig.render(24000 * 4);  // beat 3.33: clip 2 is primed ahead
  tempoStep(rig, slots, s, 110.0);
  // From here to 0.3 beats before the wrap (its cue is running), then another step.
  const auto at = [&](double beat) { return rig.map.ticksToSamples(static_cast<Ticks>(beat * static_cast<double>(kPpq)), kSr); };
  const SampleTime p1 = at(96000.0 / 28800.0);
  const uint64_t n1 = static_cast<uint64_t>(at(7.7) - p1) / 64 * 64;
  const std::vector<float> a = rig.render(n1);
  auto beatRms = [&](const std::vector<float>& x, SampleTime from, double beat) {  // the click of `beat`: its 20 ms, and the 20 ms before
    const auto b = static_cast<size_t>(at(beat) - from);
    return std::pair(rmsOf(x, b, b + 960), rmsOf(x, b - 1920, b - 960));
  };
  for (const double beat : {4.0, 5.0, 6.0, 7.0}) {
    CAPTURE(beat);
    const auto [on, before] = beatRms(a, p1, beat);
    CHECK(on > 0.05);
    CHECK(on > 4.0 * before);
  }
  const double beatNow = 7.7;
  tempoStep(rig, slots, s, 125.0);
  const SampleTime p2 = at(beatNow);
  const std::vector<float> b = rig.render(static_cast<uint64_t>(at(8.0) - p2 + at(5.0) - at(2.0)));
  const SampleTime wrap = at(8.0) - p2;  // (± a block: the render above ended on one)
  CHECK(rig.tl->stats().loopWraps == 1);
  CHECK(rig.tl->clipPlayer().stats().stretchLateStarts <= 1);  // Play only: neither clip 2 nor the wrap
  // Beat 2 right after the wrap, at once and not faded late; then beat 3.
  CHECK(rmsOf(b, static_cast<size_t>(wrap + 64), static_cast<size_t>(wrap + 1100)) > 0.05);
  CHECK(rmsOf(b, static_cast<size_t>(wrap + at(3.0) - at(2.0) - 64), static_cast<size_t>(wrap + at(3.0) - at(2.0) + 1100)) > 0.05);
}

TEST_CASE("a Complex clip at its own tempo and pitch nulls against Warp Off, without a stretcher (reverse, a tempo change elsewhere)") {
  const e::ClipSample s = makeSample(48000 * 10, 2, busy);
  for (const pq::dsp::AudioWarp w : {pq::dsp::AudioWarp::Complex, pq::dsp::AudioWarp::ComplexPro})
  for (const bool reverse : {false, true})
  for (const double ratio : {1.0, 1.25}) {  // 1.25: as fast as it is high
    CAPTURE(static_cast<int>(w));
    CAPTURE(reverse);
    CAPTURE(ratio);
    if (w == pq::dsp::AudioWarp::ComplexPro && ratio != 1.0) continue;  // (it moves the formants)
    e::AudioClipDesc c = warped(w, 1, kPpq, kPpq * 6, 120.0 / ratio);
    c.stretch.pitchRatio = ratio;
    c.contentStart = kPpq / 2;
    c.reverse = reverse;
    c.fadeIn = kPpq / 4;
    c.loop = {true, 0, kPpq * 7};  // it ends before its loop's end
    c.segments = {{0, 0.0, c.framesPerTick}, {kPpq * 3, 3.0 * kPpq * c.framesPerTick, c.framesPerTick}};
    e::AudioClipDesc off = c;
    off.warp = pq::dsp::AudioWarp::Off;
    off.loop = {};
    off.segments.clear();
    off.contentStartFrame = c.framesPerTick * static_cast<double>(c.contentStart);
    off.speed = kSr * ratio;
    auto run = [&](const e::AudioClipDesc& d, uint64_t* cells) {
      Rig rig(256);
      rig.tempo({{0, 120.0, pq::TempoCurve::Step}, {kPpq * 8, 90.0, pq::TempoCurve::Step}});
      rig.audio({{1, {d}}}, {s});
      rig.play(0);
      std::vector<float> out = rig.render(48000 * 4);
      *cells = rig.tl->clipPlayer().stats().stretchCells;
      if (d.warp != pq::dsp::AudioWarp::Off) CHECK(rig.tl->clipPlayer().stretchPool()->size() == 0);
      return out;
    };
    uint64_t cells = 0, none = 0;
    const std::vector<float> got = run(c, &cells), want = run(off, &none);
    CHECK(cells == 0);
    size_t diff = 0;
    double peak = 0.0;
    for (size_t i = 0; i < got.size(); ++i) {
      diff += got[i] != want[i] ? 1u : 0u;
      peak = std::max(peak, static_cast<double>(std::abs(want[i])));
    }
    CHECK(peak > 0.2);
    CHECK(diff == 0);
  }
  // What is not a straight read stretches: a loop that wraps, a marker off the line, a tempo change under it.
  Rig rig(64);
  rig.tempo({{0, 120.0, pq::TempoCurve::Step}, {kPpq * 8, 90.0, pq::TempoCurve::Step}});
  e::AudioClipDesc straight = warped(pq::dsp::AudioWarp::Complex, 1, 0, kPpq * 4, 120.0);
  e::AudioClipDesc looped = straight, marked = straight, across = straight, moved = straight;
  looped.loop = {true, 0, kPpq * 2};
  marked.segments = {{0, 0.0, straight.framesPerTick}, {kPpq, kPpq * straight.framesPerTick, 1.1 * straight.framesPerTick}};
  across.length = kPpq * 9;
  moved.start = kPpq * 9;
  auto plain = [&](const e::AudioClipDesc& d) { return rig.build({{1, {d}}}, {s})->clips(0)[0].plain; };
  CHECK(plain(straight));
  CHECK_FALSE(plain(looped));
  CHECK_FALSE(plain(marked));
  CHECK_FALSE(plain(across));
  CHECK_FALSE(plain(moved));
}

TEST_CASE("a transpose away from and back to a Complex clip's own pitch: no gap and no click between plain and stretched") {
  const e::ClipSample s = makeSample(48000 * 10, 2, chordOf);
  auto clipWith = [&](double ratio) {
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Complex, 1, 0, kPpq * 16, 120.0);
    c.stretch.pitchRatio = ratio;
    return c;
  };
  Rig rig(64);
  rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
  rig.audio({{1, {clipWith(1.0)}}}, {s});
  rig.play(kPpq);
  std::vector<float> out = rig.render(24000);
  CHECK(rig.tl->clipPlayer().stats().stretchClaims == 0);
  for (const double ratio : {std::exp2(1.0 / 12.0), 1.0}) {
    rig.audio({{1, {clipWith(ratio)}}}, {s});
    const std::vector<float> part = rig.render(24000);
    out.insert(out.end(), part.begin(), part.end());
  }
  const e::ClipPlayerStats& st = rig.tl->clipPlayer().stats();
  CHECK(st.handovers == 2);
  CHECK(st.faded == 0);
  CHECK(st.stretchClaims == 1);
  const Smooth still = smoothness(out, 4800, 24000), after = smoothness(out, 24000, out.size());
  MESSAGE("largest step ", still.step, " -> ", after.step);
  CHECK(longestSilence(out, 24000, out.size()) < 64);
  CHECK(after.step < 1.25 * still.step);
  // Plain again: the source itself.
  double worst = 0.0;
  for (size_t i = 60000; i < 72000; ++i) worst = std::max(worst, std::abs(static_cast<double>(out[i]) - chordOf(0, static_cast<int64_t>(i) + 24000)));
  CHECK(worst < 1e-6);
}

TEST_CASE("a streamed Complex clip at its own tempo: plain equals the resident render; a tempo step and a transpose back lose no frame") {
  const fs::path wav = writeWav("warp_plain.wav", 48000 * 8, 2, chordOf);
  auto renderWith = [&](bool streamed) {
    pq::media::PoolConfig pc;
    pc.residentLimitBytes = streamed ? 0 : (1ull << 30);
    pc.headFrames = 4000;
    pc.streamSlots = 32;
    pc.ringFloats = 2 * 16384;
    pq::media::SamplePool pool(pc);
    pool.startDiskThread();
    auto smp = pool.load(wav);
    REQUIRE(smp.ok());
    REQUIRE((*smp)->view().streamed() == streamed);
    std::vector<float> out;
    {
      Rig rig(64, &pool.streams());
      rig.tl->clipPlayer().setStreamFill(&fillWait, &pool);
      e::ClipSample cs;
      cs.pooled = *smp;
      e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Complex, 1, 0, kPpq * 16, 120.0);
      tempoStep(rig, {{1, {c}}}, cs, 120.0);
      pool.engage();
      rig.play(0);
      auto more = [&](uint64_t frames) {
        const std::vector<float> part = rig.render(frames);
        out.insert(out.end(), part.begin(), part.end());
      };
      more(48000);
      CHECK(rig.tl->clipPlayer().stats().stretchClaims == 0);  // read plainly so far
      tempoStep(rig, {{1, {c}}}, cs, 126.0);
      more(24000);
      tempoStep(rig, {{1, {c}}}, cs, 120.0);  // (the voice stretches on)
      more(24000);
      c.stretch.pitchRatio = 1.06;
      tempoStep(rig, {{1, {c}}}, cs, 120.0);
      more(24000);
      c.stretch.pitchRatio = 1.0;
      tempoStep(rig, {{1, {c}}}, cs, 120.0);  // back to a plain read, its stream claimed first
      more(24000);
      pool.disengage();
      const e::ClipPlayerStats& st = rig.tl->clipPlayer().stats();
      CHECK(st.missingFrames == 0);
      CHECK(st.faded == 0);
      CHECK(st.handovers == 2);
    }
    pool.stopDiskThread();
    return out;
  };
  const std::vector<float> res = renderWith(false), str = renderWith(true);
  size_t diff = 0;
  for (size_t i = 0; i < 48000; ++i) diff += res[i] != str[i] ? 1u : 0u;
  CHECK(diff == 0);
  for (const std::vector<float>* x : {&res, &str}) CHECK(longestSilence(*x, 4800, x->size()) < 64);
  std::error_code ec;
  fs::remove_all(wav.parent_path(), ec);
}

TEST_CASE("a tempo that falls at once while playing: a second Complex voice takes over, the catching-up is not heard (no dip)") {
  const e::ClipSample s = makeSample(48000 * 30, 1, [](uint32_t, int64_t i) {
    return static_cast<float>(0.4 * std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / kSr));
  });
  for (const auto& [from, to] : {std::pair{100.0, 60.0}, std::pair{180.0, 60.0}, std::pair{60.0, 180.0}, std::pair{100.0, 96.0}}) {
    CAPTURE(from);
    CAPTURE(to);
    const std::vector<e::AudioTrackDesc> slots = {{1, {warped(pq::dsp::AudioWarp::Complex, 1, 0, kPpq * 32, 118.0)}}};
    Rig rig(64);
    tempoStep(rig, slots, s, from);
    rig.play(kPpq * 3);
    const std::vector<float> before = rig.render(48000);
    tempoStep(rig, slots, s, to);
    const std::vector<float> after = rig.render(24000);
    const double level = rmsOf(before, 24000, 48000);
    double lowest = 1e9;
    for (size_t at = 0; at + 480 <= after.size(); at += 240) lowest = std::min(lowest, rmsOf(after, at, at + 480));
    MESSAGE(from, " -> ", to, ": lowest 10 ms ", lowest / level, " of the level");
    CHECK(lowest > 0.6 * level);  // (without the second voice: 0.08 at a halving; the crossfade meets at any phase)
    CHECK(rig.tl->clipPlayer().stats().stretchClaims == (to * 1.2 < from ? 2u : 1u));
  }
}

TEST_CASE("rt: a tempo drag under Complex clips (plain, stretched, pending, cued) allocates nothing") {
  REQUIRE(pq::alloc_trap::installed());
  const e::ClipSample s = makeSample(48000 * 10, 2, busy);
  std::vector<e::AudioTrackDesc> slots = {{1, {warped(pq::dsp::AudioWarp::Complex, 1, 0, kPpq * 8, 120.0)}},
                                          {2, {warped(pq::dsp::AudioWarp::ComplexPro, 2, 0, kPpq * 2, 97.0),
                                               warped(pq::dsp::AudioWarp::Complex, 3, kPpq * 2, kPpq * 6, 97.0)}},
                                          {3, everyMode()}};
  for (auto& c : slots[2].clips) c.id += 100;
  Rig rig(64);
  tempoStep(rig, slots, s, 120.0);
  e::TransportCommand loop;
  loop.kind = e::TransportCommandKind::SetLoop;
  loop.loopEnabled = true;
  loop.loopStart = 0;
  loop.loopEnd = kPpq * 3;
  rig.tl->apply(loop);
  rig.play(0);
  uint64_t violations = 0;
  for (int k = 0; k < 160; ++k) {
    tempoStep(rig, slots, s, 120.0 + 20.0 * std::sin(k * 0.2));
    violations += pq::alloc_trap::countRtViolations([&] {
      for (int b = 0; b < 12; ++b) {
        rig.tl->process(rig.time, 64);
        rig.time += 64;
      }
    });
  }
  CHECK(violations == 0);
  CHECK(rig.tl->stats().loopWraps >= 1);
  CHECK(rig.tl->clipPlayer().stats().kept > 100);
}

TEST_CASE("AC.fix: a transpose while playing hands a Complex voice over (it plays on until the new one sounds, no gap)") {
  const e::ClipSample s = makeSample(400000, 2, busy);
  for (const pq::dsp::AudioWarp w : {pq::dsp::AudioWarp::Complex, pq::dsp::AudioWarp::ComplexPro}) {
    for (const bool drag : {false, true}) {
      CAPTURE(static_cast<int>(w));
      CAPTURE(drag);
      auto clipWith = [&](double ratio) {
        e::AudioClipDesc c = warped(w, 1, 0, kPpq * 8, 120.0);
        c.stretch.pitchRatio = ratio;
        return c;
      };
      Rig rig(64);
      rig.tempo({{0, 97.0, pq::TempoCurve::Step}});
      rig.audio({{1, {clipWith(1.0)}}}, {s});
      rig.play(0);
      std::vector<float> got = rig.render(24000);
      // One semitone, or a drag: a new image every 10 ms for 0.2 s (to +6.7 st; Complex Pro grows quieter further up).
      for (int k = 1; k <= (drag ? 20 : 1); ++k) {
        rig.audio({{1, {clipWith(std::exp2(static_cast<double>(k) / (drag ? 36.0 : 12.0)))}}}, {s});
        const std::vector<float> part = rig.render(480);
        got.insert(got.end(), part.begin(), part.end());
      }
      const std::vector<float> rest = rig.render(60000 - got.size());
      got.insert(got.end(), rest.begin(), rest.end());
      const e::ClipPlayerStats& st = rig.tl->clipPlayer().stats();
      CHECK(st.handovers >= 1);
      CHECK(st.faded == 0);
      CHECK(st.stretchRetries == 0);
      auto rms = [&](size_t from, size_t n) {
        double e2 = 0.0;
        for (size_t i = from; i < from + n; ++i) e2 += static_cast<double>(got[i]) * got[i];
        return std::sqrt(e2 / static_cast<double>(n));
      };
      const double before = rms(12000, 12000);
      REQUIRE(before > 0.05);
      double quietest = 1e9;
      for (size_t w0 = 24000; w0 + 480 <= 60000; w0 += 480) quietest = std::min(quietest, rms(w0, 480));
      CHECK(quietest > 0.3 * before);  // before AC.fix: ~70 ms of silence per step, silent through the drag
      CHECK(st.swaps >= (drag ? 2u : 1u));  // a drag's images wait while a handover plays (a few are skipped)
      double tail = 0.0;
      for (size_t i = 48000; i < 60000; ++i) tail = std::max(tail, static_cast<double>(std::abs(got[i])));
      CHECK(tail > 0.2);
      CHECK(rig.tl->clipPlayer().swapping() == false);
    }
  }
}

TEST_CASE("warp: streamed samples render bit-identically to resident ones (offline blocking fills), every mode") {
  const fs::path wav = writeWav("warp_streamed.wav", 400000, 2, busy);
  auto renderWith = [&](bool streamed) {
    pq::media::PoolConfig pc;
    pc.residentLimitBytes = streamed ? 0 : (1ull << 30);
    pc.headFrames = 4000;
    pc.streamSlots = 32;
    pc.ringFloats = 2 * 16384;
    pq::media::SamplePool pool(pc);
    pool.startDiskThread();
    auto smp = pool.load(wav);
    REQUIRE(smp.ok());
    REQUIRE((*smp)->view().streamed() == streamed);
    std::vector<float> out;
    uint64_t claims = 0;
    {
      Rig rig(128, &pool.streams());
      rig.tl->clipPlayer().setStreamFill(&fillWait, &pool);
      rig.tempo({{0, 111.0, pq::TempoCurve::Step}});
      e::ClipSample cs;
      cs.pooled = *smp;
      rig.audio({{1, everyMode()}}, {cs});
      pool.engage();
      rig.play(0);
      std::vector<float> r;
      out = rig.render(static_cast<uint64_t>(rig.map.ticksToSamples(kEveryModeEnd, kSr)), 0, 0, &r);
      out.insert(out.end(), r.begin(), r.end());
      pool.disengage();
      CHECK(rig.tl->clipPlayer().stats().missingFrames == 0);
      claims = rig.tl->clipPlayer().stats().sliceClaims;
    }
    pool.stopDiskThread();
    if (streamed) CHECK(claims > 0);
    return out;
  };
  const std::vector<float> res = renderWith(false);
  const std::vector<float> str = renderWith(true);
  REQUIRE(res.size() == str.size());
  size_t diff = 0;
  for (size_t i = 0; i < res.size(); ++i) diff += res[i] != str[i] ? 1u : 0u;
  CHECK(diff == 0);
  std::error_code ec;
  fs::remove_all(wav.parent_path(), ec);
}

// The grains of Tones and Texture and the loops of a Beats slice read back. Where the first read that ended past the resident head
// was not the one that began lowest, the next one fell below the history: the stream was claimed anew, a hole until the disk came.
// The same clips begin at the file's: their first grains reach below frame 0 (Tones' search by up to 864 frames less k * 90), which
// must not move the reader either (it claimed its stream anew there, and threw away what had been read ahead).
TEST_CASE("warp: a streamed clip crosses the end of its resident head on the stream it claimed, wherever its grains fall") {
  const fs::path wav = writeWav("warp_head.wav", 120000, 2, busy);
  auto renderWith = [&](bool streamed, const e::AudioClipDesc& c) {
    pq::media::PoolConfig pc;
    pc.residentLimitBytes = streamed ? 0 : (1ull << 30);
    pc.headFrames = 24000;  // (well over the 4096 frames kept behind a read)
    pc.streamSlots = 16;
    pc.ringFloats = 2 * 16384;
    pq::media::SamplePool pool(pc);
    pool.startDiskThread();
    auto smp = pool.load(wav);
    REQUIRE(smp.ok());
    REQUIRE((*smp)->view().streamed() == streamed);
    std::vector<float> out;
    {
      Rig rig(128, &pool.streams());
      rig.tl->clipPlayer().setStreamFill(&fillWait, &pool);
      rig.tempo({{0, 126.0, pq::TempoCurve::Step}});
      e::ClipSample cs;
      cs.pooled = *smp;
      rig.audio({{1, {c}}}, {cs});
      pool.engage();
      rig.play(0);
      out = rig.render(36000);
      pool.disengage();
      const e::ClipPlayerStats& st = rig.tl->clipPlayer().stats();
      CHECK(st.missingFrames == 0);
      CHECK(st.streamRestarts == 0);
    }
    pool.stopDiskThread();
    return out;
  };
  for (const pq::dsp::AudioWarp w : {pq::dsp::AudioWarp::Tones, pq::dsp::AudioWarp::Texture})
    for (const double pitch : {1.0, 1.5})
      for (int k = 0; k < 8; ++k) {  // over one hop
        CAPTURE(static_cast<int>(w));
        CAPTURE(pitch);
        CAPTURE(k);
        e::AudioClipDesc c = warped(w, 1, 0, kPpq * 3, 120.0);
        c.contentStart = static_cast<Ticks>(k * 90 / c.framesPerTick);
        c.stretch.pitchRatio = pitch;
        const std::vector<float> res = renderWith(false, c), str = renderWith(true, c);
        CHECK(rmsOf(res, 20000, 30000) > 0.01);
        CHECK(res == str);
      }
  std::error_code ec;
  fs::remove_all(wav.parent_path(), ec);
}

TEST_CASE("rt: the warp modes (Re-Pitch markers, Beats, Tones, Texture, Complex, Complex Pro; streamed, swaps) allocate nothing") {
  REQUIRE(pq::alloc_trap::installed());
  const fs::path wav = writeWav("warp_rt.wav", 400000, 2, busy);
  pq::media::PoolConfig pc;
  pc.residentLimitBytes = 0;
  pc.headFrames = 2000;
  pc.streamSlots = 32;
  pc.ringFloats = 2 * 8192;
  pq::media::SamplePool pool(pc);
  pool.startDiskThread();
  auto streamed = pool.load(wav);
  REQUIRE(streamed.ok());
  {
    Rig rig(64, &pool.streams());
    rig.tempo({{0, 120.0, pq::TempoCurve::Linear}, {kPpq * 10, 90.0, pq::TempoCurve::Step}});
    e::ClipSample cs;
    cs.pooled = *streamed;
    const e::ClipSample res = makeSample(400000, 2, busy);
    std::vector<e::AudioClipDesc> a = everyMode(), b = everyMode();
    for (auto& c : b) c.sample = 1;  // the same clips on the resident copy, on slot 1
    for (auto& c : b) c.id += 100;
    auto img1 = rig.build({{1, a}, {2, b}}, {cs, res});
    for (auto& c : a) c.gain = 0.6f;
    auto img2 = rig.build({{1, a}, {2, b}}, {cs, res});
    for (auto& c : a) c.stretch.pitchRatio *= 1.06;  // AC.fix: a law change hands Complex voices over
    for (auto& c : b) c.stretch.formants = 40.0f;    // AC.fix: a formant edit keeps them
    auto img3 = rig.build({{1, a}, {2, b}}, {cs, res});
    rig.play(0);
    REQUIRE(rig.tl->publishAudio(std::move(img1)).ok());
    pool.engage();
    (void)rig.render(64);
    uint64_t violations = 0;
    for (int round = 0; round < 4; ++round) {
      violations += pq::alloc_trap::countRtViolations([&] {
        for (int k = 0; k < (round == 2 ? 800 : 4000); ++k) {
          rig.tl->process(rig.time, 64);
          rig.time += 64;
        }
      });
      if (round == 0) REQUIRE(rig.tl->publishAudio(std::move(img2)).ok());
      if (round == 2) REQUIRE(rig.tl->publishAudio(std::move(img3)).ok());  // ≈ 11.7 s: inside the Complex clip
    }
    CHECK(violations == 0);
    const e::ClipPlayerStats& st = rig.tl->clipPlayer().stats();
    CHECK(st.grains > 0);
    CHECK(st.slicePasses > 0);
    CHECK(st.stretchCells > 0);  // T6.5: Complex / Complex Pro rendered (streamed and resident)
    CHECK(st.stretchFallbacks == 0);
    CHECK(st.handovers > 0);
    pool.disengage();
  }
  pool.stopDiskThread();
  std::error_code ec;
  fs::remove_all(wav.parent_path(), ec);
}

// ---- T6.5: Complex / Complex Pro ---------------------------------------------------------------------------------------

namespace {

// A vowel-like source: a 150 Hz harmonic series (to 6 kHz) shaped by formants at 700 / 1200 / 2600 Hz.
constexpr double kVowelF0 = 150.0;
double vowelEnvelope(double f) {
  auto res = [&](double fc, double bw, double a) { return a / std::sqrt(1.0 + ((f - fc) / bw) * ((f - fc) / bw)); };
  return res(700.0, 110.0, 1.0) + res(1200.0, 140.0, 0.6) + res(2600.0, 220.0, 0.3) + 0.02;
}
float vowel(int64_t i) {
  double y = 0.0;
  const double t = static_cast<double>(i) / kSr;
  for (int h = 1; h * kVowelF0 < 6000.0; ++h)
    y += vowelEnvelope(h * kVowelF0) * std::sin(2.0 * std::numbers::pi * h * kVowelF0 * t + 0.7 * h * h);
  return static_cast<float>(0.12 * y);
}

// The formant shift of a render whose fundamental is f0: the factor α that best explains its harmonic amplitudes (to
// 4 kHz) as the source's envelope moved by α (least squares in log amplitude, a free gain).
double formantShift(const std::vector<float>& y, size_t from, size_t n, double f0) {
  std::vector<double> fh, la;
  for (int h = 1; h * f0 < 4000.0; ++h) {
    fh.push_back(h * f0);
    la.push_back(std::log(dtftMag(y, from, n, h * f0) + 1e-9));
  }
  double bestA = 1.0, bestE = 1e300;
  for (double a = 0.7; a <= 2.0; a += 0.0025) {
    std::vector<double> d(fh.size());
    double mean = 0.0;
    for (size_t k = 0; k < fh.size(); ++k) {
      d[k] = la[k] - std::log(vowelEnvelope(fh[k] / a));
      mean += d[k];
    }
    mean /= static_cast<double>(fh.size());
    double e = 0.0;
    for (const double x : d) e += (x - mean) * (x - mean);
    if (e < bestE) {
      bestE = e;
      bestA = a;
    }
  }
  return bestA;
}

// A ClipPlayer driven directly (its stretch pool size is the ClipPlayer's own config).
std::vector<std::vector<float>> playDirect(e::ClipPlayer& player, const e::AudioSequenceImage& img, uint32_t slots,
                                           SampleTime frames, uint32_t block) {
  std::vector<std::vector<float>> out(slots * 2);
  for (SampleTime s = 0; s < frames; s += block) {
    const auto n = static_cast<uint32_t>(std::min<SampleTime>(block, frames - s));
    player.beginBlock(n);
    if (s == 0) {
      player.setImage(&img, 0, true);
      player.seek(0);
    }
    player.play(0, s, n);
    player.endBlock();
    for (uint32_t k = 0; k < slots * 2; ++k) {
      const float* c = player.channels()[k];
      out[k].insert(out[k].end(), c, c + n);
    }
  }
  return out;
}

}  // namespace

TEST_CASE("warp: Complex / Complex Pro keep a 220 Hz sine within ±1 ¢ at 0.5× / 2× tempo; +3 steps of 31-EDO") {
  const e::ClipSample sine = makeSample(static_cast<int64_t>(kSr * 20.0), 1, [](uint32_t, int64_t i) {
    return static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / kSr));
  });
  struct Case {
    double bpm;
    double ratio;
    double expectCents;
  };
  const double steps = 3.0 * 1200.0 / 31.0;
  for (const pq::dsp::AudioWarp w : {pq::dsp::AudioWarp::Complex, pq::dsp::AudioWarp::ComplexPro})
  for (const Case k : {Case{60.0, 1.0, 0.0}, Case{240.0, 1.0, 0.0}, Case{60.0, std::exp2(3.0 / 31.0), steps},
                       Case{240.0, std::exp2(3.0 / 31.0), steps}, Case{120.0, std::exp2(3.0 / 31.0), steps}}) {
    CAPTURE(static_cast<int>(w));
    CAPTURE(k.bpm);
    CAPTURE(k.ratio);
    Rig rig(128);
    rig.tempo({{0, k.bpm, pq::TempoCurve::Step}});
    e::AudioClipDesc c = warped(w, 1, 0, kPpq * 16, 120.0);
    c.stretch.pitchRatio = k.ratio;
    rig.audio({{1, {c}}}, {sine});
    rig.play(0);
    const std::vector<float> out = rig.render(static_cast<uint64_t>(kSr * 3.2));
    // Sustained: the pitch over the first and the second half of the window.
    double worst = 0.0;
    for (const size_t from : {size_t{4800}, size_t{4800 + 65536}}) {
      const double f = peakHz(out, from, 65536, 220.0 * k.ratio);
      const double err = cents(f, 220.0) - k.expectCents;
      const std::string name = w == pq::dsp::AudioWarp::Complex ? "Complex" : "Complex Pro";
      MESSAGE(name, " at ", k.bpm, " BPM, ratio ", k.ratio, ": ", f, " Hz, error ", err, " cents");
      worst = std::max(worst, std::abs(err));
    }
    CHECK(worst <= 1.0);
    double peak = 0.0;
    for (size_t i = 4800; i < out.size(); ++i) peak = std::max(peak, static_cast<double>(std::abs(out[i])));
    CHECK(peak > 0.35);
    CHECK(peak < 0.65);
    const e::ClipPlayerStats& st = rig.tl->clipPlayer().stats();
    CHECK(st.stretchClaims == 1);
    CHECK(st.stretchFallbacks == 0);
    CHECK(st.stretchCells > 1000);
  }
}

TEST_CASE("warp: Complex is sample-aligned (no latency) and keeps a drum loop's onsets on the warped grid at 90 / 150 BPM") {
  const e::ClipSample loop = makeSample(kHitFrames * kHits, 1, [](uint32_t, int64_t i) { return drum(i); });
  const std::vector<float> src = [&] {
    std::vector<float> v(static_cast<size_t>(kHitFrames * kHits));
    for (size_t i = 0; i < v.size(); ++i) v[i] = drum(static_cast<int64_t>(i));
    return v;
  }();
  const double srcCentroid = centroid(src, 0, src.size());
  const float* sch = src.data();
  const std::vector<double> srcOnsets = pq::media::detectTransients(&sch, 1, static_cast<int64_t>(src.size()), 48000);
  REQUIRE(srcOnsets.size() == static_cast<size_t>(kHits));
  for (const double bpm : {120.0, 90.0, 150.0}) {
    CAPTURE(bpm);
    Rig rig(256);
    rig.tempo({{0, bpm, pq::TempoCurve::Step}});
    // The clip starts at beat 1 (its voice primes before it starts, in step with the song).
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Complex, 1, kPpq, kPpq * 8, 120.0);
    if (bpm == 120.0) c = stretchedAnyway(c, kPpq * 8);
    rig.audio({{1, {c}}}, {loop});
    rig.play(0);
    const SampleTime end = rig.map.ticksToSamples(kPpq * 9, kSr);
    const std::vector<float> out = rig.render(static_cast<uint64_t>(end));
    // Silent before the clip starts.
    const SampleTime s0 = rig.map.ticksToSamples(kPpq, kSr);
    double before = 0.0;
    for (SampleTime i = 0; i < s0; ++i) before = std::max(before, static_cast<double>(std::abs(out[static_cast<size_t>(i)])));
    CHECK(before == 0.0);
    // Every hit's onset (the transient detector on the output) where the warp puts the source's onset (the same
    // detector on the source: its own bias cancels). A stretched waveform is not the source's, so its onsets are
    // compared, not its samples.
    const float* och = out.data() + s0;
    const std::vector<double> got = pq::media::detectTransients(&och, 1, static_cast<int64_t>(out.size()) - s0, 48000);
    double worst = 0.0;
    int found = 1;
    for (int h = 1; h < kHits; ++h) {  // the clip's first hit: its start, checked below (the edge declick fades it in)
      const double srcOn = srcOnsets[static_cast<size_t>(h)];
      const double expected = static_cast<double>(rig.map.ticksToSamples(kPpq + static_cast<Ticks>(std::llround(srcOn / fptAt(120.0))), kSr) - s0);
      double best = 1e30;
      for (const double g : got) best = std::abs(g - expected) < std::abs(best) ? g - expected : best;
      if (std::abs(best) > 48.0) MESSAGE("hit ", h, ": onset ", best, " samples from ", expected);
      if (std::abs(best) < 480.0) ++found;
      worst = std::max(worst, std::abs(best));
    }
    MESSAGE("Complex at ", bpm, " BPM: worst onset offset ", worst / 48.0, " ms (", got.size(), " onsets)");
    CHECK(found == kHits);
    // ±2.5 ms: the vocoder's 120 ms windows smear attacks by a couple of ms when it stretches (measured 2.2 ms at 90
    // BPM, 1.7 at 150; Beats is the mode that keeps hits within ±1 ms); 0 at the source tempo.
    CHECK(worst <= 120.0);
    const double cen = centroid(out, static_cast<size_t>(s0), out.size());
    MESSAGE("centroid ", cen, " Hz (source ", srcCentroid, " Hz)");
    CHECK(std::abs(cen / srcCentroid - 1.0) <= 0.05);
    if (bpm == 120.0) {  // the source's own tempo: the output lines up with the source to the frame
      double bestC = -1e300;
      int bestLag = 0;
      for (int lag = -64; lag <= 64; ++lag) {
        double num = 0.0;
        for (int64_t i = 2000; i < 2 * kHitFrames * 4; ++i) num += out[static_cast<size_t>(s0 + i + lag)] * src[static_cast<size_t>(i)];
        if (num > bestC) {
          bestC = num;
          bestLag = lag;
        }
      }
      MESSAGE("Complex at the source tempo: lag ", bestLag, " frames");
      CHECK(std::abs(bestLag) <= 1);
      // The clip's first 20 ms (its first hit) against the source's, past the 2 ms declick.
      double err = 0.0, ref = 0.0;
      for (int64_t i = 96; i < 960; ++i) {
        const double d = out[static_cast<size_t>(s0 + i)] - src[static_cast<size_t>(i)];
        err += d * d;
        ref += static_cast<double>(src[static_cast<size_t>(i)]) * src[static_cast<size_t>(i)];
      }
      MESSAGE("Complex at the source tempo: the first 20 ms within ", 10.0 * std::log10(err / ref), " dB of the source");
      CHECK(err < 1e-8 * ref);
    }
  }
}

TEST_CASE("warp: Complex Pro holds a vowel's formants at +7 st (shift < 5 %); Complex moves them with the pitch (> 30 %)") {
  const e::ClipSample v = makeSample(static_cast<int64_t>(kSr * 6.0), 1, [](uint32_t, int64_t i) { return vowel(i); });
  const double ratio = std::exp2(7.0 / 12.0);
  double shift[2] = {0.0, 0.0};
  for (const pq::dsp::AudioWarp w : {pq::dsp::AudioWarp::Complex, pq::dsp::AudioWarp::ComplexPro}) {
    Rig rig(256);
    rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
    e::AudioClipDesc c = warped(w, 1, 0, kPpq * 8, 120.0);
    c.stretch.pitchRatio = ratio;
    rig.audio({{1, {c}}}, {v});
    rig.play(0);
    const std::vector<float> out = rig.render(static_cast<uint64_t>(kSr * 3.0));
    const double f0 = peakHz(out, 24000, 65536, kVowelF0 * ratio);
    CHECK(std::abs(cents(f0, kVowelF0 * ratio)) <= 1.0);
    const double a = formantShift(out, 24000, 65536, f0);
    shift[w == pq::dsp::AudioWarp::ComplexPro ? 1 : 0] = a;
    const std::string name = w == pq::dsp::AudioWarp::ComplexPro ? "Complex Pro" : "Complex";
    MESSAGE(name, ": formant shift ", (a - 1.0) * 100.0, " %");
  }
  // The estimator on the source itself.
  std::vector<float> src(static_cast<size_t>(kSr * 3.0));
  for (size_t i = 0; i < src.size(); ++i) src[i] = vowel(static_cast<int64_t>(i));
  CHECK(std::abs(formantShift(src, 24000, 65536, kVowelF0) - 1.0) < 0.01);
  CHECK(std::abs(shift[1] - 1.0) < 0.05);
  CHECK(shift[0] - 1.0 > 0.30);
}

TEST_CASE("a tempo change under more plain Complex clips than there are stretchers: the rest go on in time, as Tones") {
  const e::ClipSample s = makeSample(48000 * 20, 1, [](uint32_t, int64_t i) {  // a click every beat of the source
    const double t = static_cast<double>(i % 24000) / kSr;
    return static_cast<float>(0.7 * std::exp(-t / 0.01) * std::sin(2.0 * std::numbers::pi * 900.0 * t));
  });
  auto image = [&](double bpm) {
    e::AudioBuildOptions o;
    o.sampleRate = kSr;
    std::vector<e::AudioTrackDesc> slots;
    for (uint32_t k = 0; k < 3; ++k) slots.push_back({1 + k, {warped(pq::dsp::AudioWarp::Complex, 1 + k, 0, kPpq * 32, 120.0)}});
    auto r = e::AudioSequenceImage::build(slots, {s}, tempoMap({{0, bpm, pq::TempoCurve::Step}}), o);
    REQUIRE(r.ok());
    return std::move(r.value());
  };
  const auto a = image(120.0), b = image(150.0);
  e::ClipPlayerConfig pc;
  pc.slots = 3;
  pc.maxBlockFrames = 240;
  pc.sampleRate = kSr;
  pc.stretchVoices = 1;
  pc.stretchCapacity = 1;
  e::ClipPlayer p(pc);
  (void)playDirect(p, *a, 3, 48000, 240);  // beat 2: sample 38400 at 150 BPM
  CHECK(p.stats().stretchClaims == 0);
  std::vector<std::vector<float>> out(3);
  for (SampleTime at = 38400; at < 38400 + 96000; at += 240) {
    p.beginBlock(240);
    if (at == 38400) {
      const e::ClipPlayer::Move m{48000, INT64_MIN};
      p.setImage(b.get(), at, true, &m);
    }
    p.play(0, at, 240);
    p.endBlock();
    for (uint32_t k = 0; k < 3; ++k) out[k].insert(out[k].end(), p.channels()[k * e::kClipChannels], p.channels()[k * e::kClipChannels] + 240);
  }
  CHECK(p.stats().stretchClaims == 1);
  CHECK(p.stats().stretchFallbacks >= 2);
  for (uint32_t k = 0; k < 3; ++k) {
    CAPTURE(k);
    for (size_t beat = 1; beat < 5; ++beat) {  // a beat of 150 BPM: 19200 samples
      CAPTURE(beat);
      const double on = rmsOf(out[k], beat * 19200, beat * 19200 + 960);
      CHECK(on > 0.05);
      CHECK(on > 4.0 * rmsOf(out[k], beat * 19200 - 1920, beat * 19200 - 960));
    }
  }
}

TEST_CASE("warp: an exhausted stretch pool plays Complex as Tones (counted, no click); renders are deterministic") {
  const e::ClipSample s = makeSample(400000, 2, busy);
  auto image = [&](pq::dsp::AudioWarp second) {
    e::AudioClipDesc a = warped(pq::dsp::AudioWarp::Complex, 1, 0, kPpq * 6, 120.0);
    a.stretch.pitchRatio = 1.05;
    e::AudioClipDesc b = warped(second, 2, kPpq, kPpq * 4, 97.0);  // starts while the first holds the only stretcher
    b.stretch.pitchRatio = 0.9;
    e::AudioBuildOptions o;
    o.sampleRate = kSr;
    auto r = e::AudioSequenceImage::build(std::vector<e::AudioTrackDesc>{{1, {a}}, {2, {b}}}, {s},
                                          tempoMap({{0, 100.0, pq::TempoCurve::Step}}), o);
    REQUIRE(r.ok());
    return std::move(r.value());
  };
  e::ClipPlayerConfig pc;
  pc.slots = 2;
  pc.maxBlockFrames = 1024;
  pc.sampleRate = kSr;
  pc.stretchVoices = 1;
  const SampleTime frames = static_cast<SampleTime>(kSr * 4.0);
  const auto img = image(pq::dsp::AudioWarp::Complex);
  e::ClipPlayer p1(pc);
  REQUIRE(p1.stretchPool() != nullptr);
  const auto got = playDirect(p1, *img, 2, frames, 256);
  CHECK(p1.stats().stretchClaims == 1);
  CHECK(p1.stats().stretchFallbacks == 1);
  // The fallback voice is exactly a Tones clip.
  const auto tonesImg = image(pq::dsp::AudioWarp::Tones);
  e::ClipPlayer p2(pc);
  const auto tones = playDirect(p2, *tonesImg, 2, frames, 256);
  CHECK(got[2] == tones[2]);
  CHECK(got[3] == tones[3]);
  // No click where it starts: the largest step there is no larger than the material's own.
  const SampleTime b0 = tempoMap({{0, 100.0, pq::TempoCurve::Step}}).ticksToSamples(kPpq, kSr);
  double stepAtStart = 0.0, stepLater = 0.0;
  for (SampleTime i = b0 - 64; i < b0 + 480; ++i)
    stepAtStart = std::max(stepAtStart, static_cast<double>(std::abs(got[2][static_cast<size_t>(i + 1)] - got[2][static_cast<size_t>(i)])));
  for (SampleTime i = b0 + 480; i < b0 + 48000; ++i)
    stepLater = std::max(stepLater, static_cast<double>(std::abs(got[2][static_cast<size_t>(i + 1)] - got[2][static_cast<size_t>(i)])));
  MESSAGE("fallback start: largest step ", stepAtStart, " (later ", stepLater, ")");
  CHECK(stepAtStart <= stepLater);
  // The first slot (with the stretcher) renders the same again, in another player and with another block.
  e::ClipPlayer p3(pc);
  const auto again = playDirect(p3, *img, 2, frames, 1000);
  CHECK(again[0] == got[0]);
  CHECK(again[1] == got[1]);
  // A 3× stretch (the library randomises phases beyond 2×): deterministic too.
  e::ClipPlayerConfig pc2 = pc;
  pc2.stretchVoices = 2;
  auto slow = [&] {
    e::AudioClipDesc a = warped(pq::dsp::AudioWarp::Complex, 5, 0, kPpq * 4, 120.0);
    e::AudioBuildOptions o;
    o.sampleRate = kSr;
    auto r = e::AudioSequenceImage::build(std::vector<e::AudioTrackDesc>{{1, {a}}}, {s}, tempoMap({{0, 40.0, pq::TempoCurve::Step}}), o);
    REQUIRE(r.ok());
    e::ClipPlayer p(pc2);
    return playDirect(p, *r.value(), 1, frames, 256);
  };
  CHECK(slow()[0] == slow()[0]);
  const auto t0 = std::chrono::steady_clock::now();
  const pq::dsp::StretchPool pool32(32, kSr);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  MESSAGE("stretch pool of 32 (the default) at 48 kHz: ", static_cast<double>(pool32.memoryBytes()) / 1048576.0,
          " MiB (estimated), made in ", ms, " ms");
}

// ---- T6.5b: no priming burst; mono stretchers ------------------------------------------------------------------------

namespace {

// N Complex clips (one per slot) over [0, 16 beats) of a stereo source at 120 BPM (its own tempo).
std::vector<e::AudioTrackDesc> complexTracks(uint32_t n) {
  std::vector<e::AudioTrackDesc> t;
  for (uint32_t k = 0; k < n; ++k) {
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Complex, 1 + k, 0, kPpq * 16, 120.0);
    c.stretch.pitchRatio = k % 2 == 0 ? 1.0 : 1.09;  // copies and sinc reads
    t.push_back({1 + k, {stretchedAnyway(c, kPpq * 15)}});
  }
  return t;
}

void command(Rig& rig, e::TransportCommandKind kind, Ticks tick) {
  e::TransportCommand c;
  c.kind = kind;
  c.tick = tick;
  rig.tl->apply(c);
}

// The most vocoder chunks one 256-frame block may run per voice: priming at kComplexPrimeRate × the playing rate (pitch
// rate ≤ 1.09: ≤ 9 chunks) or the block a voice starts in (a playing block, the priming schedule's step and the
// resampler's reach: ≤ 13), rounded up.
constexpr uint64_t kCellsPerVoiceBlock = 16;

}  // namespace

TEST_CASE("T6.5b: Play inside 8 Complex clips never primes in a burst; uncued it starts late, cued on time, same audio") {
  const e::ClipSample s = makeSample(48000 * 10, 2, busy);
  constexpr uint32_t kN = 8;
  const Ticks at = kPpq * 2;  // 1 s into every clip
  const uint64_t frames = 48000;
  // Uncued: Play straight into the clips.
  Rig a(256);
  a.tempo({{0, 120.0, pq::TempoCurve::Step}});
  a.audio(complexTracks(kN), {s});
  a.play(at);
  std::vector<std::vector<float>> late(kN);
  for (uint64_t done = 0; done < frames; done += 256) {
    a.tl->process(a.time, 256);
    a.time += 256;
    for (uint32_t k = 0; k < kN; ++k) {
      const float* c = a.tl->clipPlayer().channels()[k * e::kClipChannels];
      late[k].insert(late[k].end(), c, c + 256);
    }
  }
  const e::ClipPlayerStats& sa = a.tl->clipPlayer().stats();
  MESSAGE("uncued Play inside ", kN, " Complex clips: at most ", sa.stretchCellsBlockMax, " vocoder chunks in a block (",
          sa.stretchLateStarts, " late starts; before T6.5b about 80 per voice in the first block)");
  CHECK(sa.stretchClaims == kN);
  CHECK(sa.stretchLateStarts == kN);
  CHECK(sa.stretchCellsBlockMax <= kN * kCellsPerVoiceBlock);
  // Cued: stopped at the position for 30 blocks (160 ms), then Play there.
  Rig b(256);
  b.tempo({{0, 120.0, pq::TempoCurve::Step}});
  b.audio(complexTracks(kN), {s});
  command(b, e::TransportCommandKind::Locate, at);
  for (int k = 0; k < 30; ++k) {
    b.tl->process(b.time, 256);
    b.time += 256;
  }
  CHECK(b.tl->clipPlayer().stats().stretchCues == kN);
  {  // cues are silent (MT.6: ClipPlayer::anyActive is gone; the slots' activity says it)
    const e::ClipPlayer& cp = b.tl->clipPlayer();
    CHECK(std::none_of(cp.active(), cp.active() + cp.numSlots(), [](uint8_t a) { return a != 0; }));
  }
  b.play(at);
  std::vector<std::vector<float>> cued(kN);
  for (uint64_t done = 0; done < frames; done += 256) {
    b.tl->process(b.time, 256);
    b.time += 256;
    for (uint32_t k = 0; k < kN; ++k) {
      const float* c = b.tl->clipPlayer().channels()[k * e::kClipChannels];
      cued[k].insert(cued[k].end(), c, c + 256);
    }
  }
  const e::ClipPlayerStats& sb = b.tl->clipPlayer().stats();
  MESSAGE("cued Play: at most ", sb.stretchCellsBlockMax, " vocoder chunks in a block");
  CHECK(sb.stretchCuesAdopted == kN);
  CHECK(sb.stretchLateStarts == 0);
  CHECK(sb.stretchClaims == kN);  // the cues' claims are the voices'
  CHECK(sb.stretchCellsBlockMax <= kN * kCellsPerVoiceBlock);
  for (uint32_t k = 0; k < kN; ++k) {
    CAPTURE(k);
    // Cued: sounding from the Play position (past the 2 ms fade in).
    CHECK(rmsOf(cued[k], 96, 960) > 0.1);
    // Uncued: silent until its schedule caught up (< 100 ms), then the very same audio as the cued voice (same song
    // time, same vocoder frames: no wrong-time audio), faded in.
    size_t first = 0;
    while (first < late[k].size() && late[k][first] == 0.0f) ++first;
    MESSAGE("voice ", k, " uncued: starts ", static_cast<double>(first) / 48.0, " ms late");
    CHECK(first > 0);
    CHECK(first < 4800);
    size_t diff = 0;
    for (size_t i = first + 96; i < late[k].size(); ++i) diff += late[k][i] != cued[k][i] ? 1u : 0u;
    CHECK(diff == 0);
    // No click where it starts: no step larger than the material's own.
    double stepStart = 0.0, stepLater = 0.0;
    for (size_t i = first; i < first + 96; ++i)
      stepStart = std::max(stepStart, static_cast<double>(std::abs(late[k][i + 1] - late[k][i])));
    for (size_t i = first + 960; i < first + 24000; ++i)
      stepLater = std::max(stepLater, static_cast<double>(std::abs(late[k][i + 1] - late[k][i])));
    CHECK(stepStart <= stepLater);
  }
}

TEST_CASE("T6.5b: a loop wrap into Complex clips starts primed (cued before the wrap), no burst; RtScope") {
  REQUIRE(pq::alloc_trap::installed());
  const e::ClipSample s = makeSample(48000 * 10, 2, busy);
  constexpr uint32_t kN = 4;
  Rig rig(256);
  rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
  rig.audio(complexTracks(kN), {s});
  e::TransportCommand loop;
  loop.kind = e::TransportCommandKind::SetLoop;
  loop.loopEnabled = true;
  loop.loopStart = kPpq * 2;
  loop.loopEnd = kPpq * 6;  // 2 s
  rig.tl->apply(loop);
  command(rig, e::TransportCommandKind::Locate, kPpq * 4);
  std::vector<float> out;
  out.reserve(48000 * 6);
  uint64_t violations = pq::alloc_trap::countRtViolations([&] {
    for (int k = 0; k < 20; ++k) {  // stopped: cues
      rig.tl->process(rig.time, 256);
      rig.time += 256;
    }
  });
  command(rig, e::TransportCommandKind::Play, kPpq * 4);
  const SampleTime wrapAt = 48000;  // 1 s to the loop end, then every 2 s
  for (int k = 0; k < 48000 * 5 / 256; ++k) {
    violations += pq::alloc_trap::countRtViolations([&] {
      rig.tl->process(rig.time, 256);
      rig.time += 256;
    });
    const float* c = rig.tl->clipPlayer().channels()[0];
    out.insert(out.end(), c, c + 256);
  }
  CHECK(violations == 0);
  const e::ClipPlayerStats& st = rig.tl->clipPlayer().stats();
  MESSAGE("loop: ", st.stretchCuesAdopted, " cues adopted, ", st.stretchLateStarts, " late starts, at most ",
          st.stretchCellsBlockMax, " chunks in a block");
  CHECK(rig.tl->stats().loopWraps == 2);
  CHECK(st.stretchCuesAdopted == kN * 3);  // the Play and two wraps
  CHECK(st.stretchLateStarts == 0);
  CHECK(st.stretchCellsBlockMax <= kN * kCellsPerVoiceBlock);
  CHECK(rmsOf(out, 96, 960) > 0.1);
  for (const SampleTime w : {wrapAt, wrapAt + 96000})  // sounding right after each wrap (past the fade in)
    CHECK(rmsOf(out, static_cast<size_t>(w + 96), static_cast<size_t>(w + 960)) > 0.1);
}

TEST_CASE("T6.5b: a mono source runs a mono stretcher (half the work), the same audio as through a stereo one") {
  const e::ClipSample v = makeSample(static_cast<int64_t>(kSr * 6.0), 1, [](uint32_t, int64_t i) { return vowel(i); });
  auto img = [&] {
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::ComplexPro, 1, kPpq, kPpq * 6, 120.0);
    c.stretch.pitchRatio = std::exp2(5.0 / 12.0);
    e::AudioClipDesc d = warped(pq::dsp::AudioWarp::Complex, 2, kPpq, kPpq * 6, 97.0);
    e::AudioBuildOptions o;
    o.sampleRate = kSr;
    auto r = e::AudioSequenceImage::build(std::vector<e::AudioTrackDesc>{{1, {c}}, {2, {d}}}, {v},
                                          tempoMap({{0, 120.0, pq::TempoCurve::Step}}), o);
    REQUIRE(r.ok());
    return std::move(r.value());
  }();
  e::ClipPlayerConfig pc;
  pc.slots = 2;
  pc.maxBlockFrames = 256;
  pc.sampleRate = kSr;
  pc.stretchVoices = 2;
  pc.stretchMonoVoices = 2;
  e::ClipPlayer mono(pc);
  const auto a = playDirect(mono, *img, 2, static_cast<SampleTime>(kSr * 3.0), 256);
  CHECK(mono.stats().stretchMonoClaims == 2);
  pc.stretchMonoVoices = 0;  // no mono stretchers: a stereo one, fed the channel twice (as in T6.5)
  e::ClipPlayer stereo(pc);
  const auto b = playDirect(stereo, *img, 2, static_cast<SampleTime>(kSr * 3.0), 256);
  CHECK(stereo.stats().stretchMonoClaims == 0);
  CHECK(stereo.stats().stretchClaims == 2);
  CHECK(mono.stats().stretchCells == stereo.stats().stretchCells);
  const pq::dsp::StretchPool monoPool(0, kSr, 32);
  CHECK(monoPool.size() == 32);
  CHECK(monoPool.availableMono() == 32);
  MESSAGE("32 mono stretchers (the default): ", static_cast<double>(monoPool.memoryBytes()) / 1048576.0, " MiB (estimated)");
  for (const uint32_t k : {0u, 2u}) {
    CAPTURE(k);
    double peak = 0.0, worst = 0.0;
    for (size_t i = 0; i < a[k].size(); ++i) {
      peak = std::max(peak, static_cast<double>(std::abs(b[k][i])));
      worst = std::max(worst, static_cast<double>(std::abs(a[k][i] - b[k][i])));
    }
    MESSAGE("mono vs stereo stretcher: peak ", peak, ", largest difference ", worst);
    CHECK(peak > 0.1);
    CHECK(worst == 0.0);
  }
}

// ---- T6.x-fix-warp (M6 review) ----------------------------------------------------------------------------------------

namespace {

// One Complex clip of a 220 Hz stereo sine from beat 1, played from 0 at its own tempo (120 BPM), `seconds` of slot 0
// channel 0 at `block` frames per engine block; `stats` gets the clip player's counters.
std::vector<float> complexSine(double engineRate, uint32_t block, double ratio, double seconds, e::ClipPlayerStats* stats) {
  const e::ClipSample s = makeSample(48000 * 12, 2, [](uint32_t c, int64_t i) {
    return static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / kSr + c));
  });
  Rig rig(block, nullptr, engineRate);
  rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
  e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Complex, 1, kPpq, kPpq * 12, 120.0);  // framesPerTick of a 48 kHz file
  c.stretch.pitchRatio = ratio;
  rig.audio({{1, {stretchedAnyway(c, kPpq * 12)}}}, {s});
  rig.play(0);
  std::vector<float> out = rig.render(static_cast<uint64_t>(engineRate * seconds));
  *stats = rig.tl->clipPlayer().stats();
  return out;
}

}  // namespace

TEST_CASE("M6 C2: a Complex voice read slower than its resampler's reach per block never re-primes (block 64 == 1024)") {
  // The vocoder runs in chunks on a grid fixed by the voice's start, so a render must not depend on the engine block.
  // Before the fix, a read that moved less than ~taps/2 frames per block (pitch rate x block) reset the stretcher on
  // most blocks: ratio 0.5 at block 64 ran 2813 chunks instead of 1112 (81 in one block), with 0.96 steps on a 0.5 sine;
  // a 48 kHz file in a 96 kHz engine (pitch rate 0.5 from the file rate alone) 12142 instead of 2220 (160 in a block).
  struct Case {
    double engineRate, ratio;
    const char* name;
  };
  for (const Case k : {Case{kSr, 0.5, "48 kHz, ratio 0.5"}, Case{kSr, 0.3, "48 kHz, ratio 0.3"},
                       Case{96000.0, 1.0, "48 kHz file in a 96 kHz engine"}}) {
    CAPTURE(std::string(k.name));
    e::ClipPlayerStats s64, s1024;
    const std::vector<float> a = complexSine(k.engineRate, 64, k.ratio, 6.0, &s64);
    const std::vector<float> b = complexSine(k.engineRate, 1024, k.ratio, 6.0, &s1024);
    MESSAGE(std::string(k.name), ": block 64 ", s64.stretchCells, " chunks (at most ", s64.stretchCellsBlockMax, " in a block), block 1024 ",
            s1024.stretchCells, " (", s1024.stretchCellsBlockMax, ")");
    REQUIRE(a.size() == b.size());
    size_t diff = 0;
    for (size_t i = 0; i < a.size(); ++i) diff += a[i] != b[i] ? 1u : 0u;
    CHECK(diff == 0);
    CHECK(s64.stretchCells == s1024.stretchCells);
    CHECK(s64.stretchCells > 500);
    // Playing: pitch rate x 64 frames < one chunk per block; priming (pending, from the look-ahead): at most
    // kComplexPrimeRate x that, rounded up, plus the chunk a block boundary splits.
    CHECK(s64.stretchCellsBlockMax <= 3);
    double peak = 0.0;
    for (size_t i = static_cast<size_t>(k.engineRate * 0.6); i < a.size(); ++i) peak = std::max(peak, static_cast<double>(std::abs(a[i])));
    CHECK(peak > 0.3);
  }
}

TEST_CASE("M6 H2 / L15: the stretch pool is sized from the project's Complex clips (none without), no Tones fallback") {
  const e::ClipSample s = makeSample(48000 * 10, 2, busy);
  const e::ClipSample m = makeSample(48000 * 10, 1, [](uint32_t, int64_t i) { return busy(0, i); });
  // No Complex clip: no stretcher at all.
  {
    Rig rig(64);
    rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
    rig.audio({{1, {warped(pq::dsp::AudioWarp::Tones, 1, 0, kPpq * 4, 120.0)}}}, {s});
    rig.play(0);
    (void)rig.render(4800);
    const pq::dsp::StretchPool* pool = rig.tl->clipPlayer().stretchPool();
    REQUIRE(pool != nullptr);
    CHECK(pool->size() == 0);
    CHECK(pool->memoryBytes() == 0);
  }
  // 24 tracks (the review's probe saw fallbacks from 17 on with the fixed pool of 32), each with two back-to-back
  // Complex clips (bar 1 → 2), under a 2 s arrangement loop across the boundary: every clip boundary and loop wrap
  // needs a second stretcher per track (the next clip's look-ahead claim, the cue before the wrap).
  constexpr uint32_t kTracks = 24;
  Rig rig(64, nullptr, kSr, kTracks);
  rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
  std::vector<e::AudioTrackDesc> t;
  for (uint32_t k = 0; k < kTracks; ++k) {
    e::AudioClipDesc a = warped(pq::dsp::AudioWarp::Complex, 1 + 2 * k, 0, kPpq * 4, 118.0);
    e::AudioClipDesc b = warped(pq::dsp::AudioWarp::ComplexPro, 2 + 2 * k, kPpq * 4, kPpq * 4, 118.0);
    a.sample = b.sample = k % 4 == 3 ? 1u : 0u;  // every fourth track mono
    a.crossfadeIn = b.crossfadeIn = 0;
    t.push_back({1 + k, {a, b}});
  }
  rig.audio(t, {s, m});
  e::TransportCommand loop;
  loop.kind = e::TransportCommandKind::SetLoop;
  loop.loopEnabled = true;
  loop.loopStart = kPpq * 2;
  loop.loopEnd = kPpq * 6;
  rig.tl->apply(loop);
  rig.play(0);
  (void)rig.render(static_cast<uint64_t>(kSr * 7.5));  // the boundary at 2 s, wraps at 3, 5 and 7 s
  const e::ClipPlayer& cp = rig.tl->clipPlayer();
  const e::ClipPlayerStats& st = cp.stats();
  CHECK(rig.tl->stats().loopWraps == 3);
  MESSAGE(kTracks, " tracks of back-to-back Complex clips over 3 loop wraps: ", st.stretchClaims, " claims, ",
          st.stretchFallbacks, " fallbacks; pool ", cp.stretchPool()->size(), " stretchers, ",
          static_cast<double>(cp.stretchPool()->memoryBytes()) / 1048576.0, " MiB (estimated)");
  CHECK(st.stretchFallbacks == 0);
  CHECK(cp.stretchFallbacksShared() == 0);
  CHECK(st.stretchCuesAdopted > 0);
  const e::ClipPlayer::StretchDemand d = e::ClipPlayer::stretchDemand(*rig.build(t, {s, m}));
  CHECK(d.stereo == 18 * 3);
  CHECK(d.mono == 6 * 3);
  CHECK(cp.stretchPool()->size() == d.stereo + d.mono);
  // A smaller project later: the pool keeps what it has (it grows only).
  rig.audio({{1, {warped(pq::dsp::AudioWarp::Complex, 900, 0, kPpq * 4, 120.0)}}}, {s});
  (void)rig.render(640);
  CHECK(cp.stretchPool()->size() == d.stereo + d.mono);
}

TEST_CASE("M6 H2: a Complex voice that fell back to Tones takes a stretcher when one frees (2 ms crossfade, no click)") {
  const e::ClipSample sine = makeSample(48000 * 10, 2, [](uint32_t, int64_t i) {
    return static_cast<float>(0.5 * std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / kSr));
  });
  // One stretcher: clip a holds it for 2 beats; clip b (another slot) starts at beat 1 as Tones, and takes the
  // stretcher once a has ended (beat 2 = 1 s at 120 BPM), primed like a locate's start (late, faded in).
  e::AudioClipDesc a = warped(pq::dsp::AudioWarp::Complex, 1, 0, kPpq * 2, 118.0);  // (120: read plainly, no stretcher)
  e::AudioClipDesc b = warped(pq::dsp::AudioWarp::Complex, 2, kPpq, kPpq * 8, 120.0);
  b.stretch.pitchRatio = 1.25;
  e::AudioBuildOptions o;
  o.sampleRate = kSr;
  auto r = e::AudioSequenceImage::build(std::vector<e::AudioTrackDesc>{{1, {a}}, {2, {b}}}, {sine},
                                        tempoMap({{0, 120.0, pq::TempoCurve::Step}}), o);
  REQUIRE(r.ok());
  e::ClipPlayerConfig pc;
  pc.slots = 2;
  pc.maxBlockFrames = 256;
  pc.sampleRate = kSr;
  pc.stretchVoices = 1;
  pc.stretchCapacity = 1;
  e::ClipPlayer p(pc);
  const auto got = playDirect(p, *r.value(), 2, static_cast<SampleTime>(kSr * 3.0), 256);
  const e::ClipPlayerStats& st = p.stats();
  CHECK(st.stretchFallbacks == 1);
  CHECK(p.stretchFallbacksShared() == 1);
  CHECK(st.stretchRetries == 1);
  CHECK(st.stretchClaims == 2);
  CHECK(st.stretchLateStarts == 2);  // a (Play at its start, uncued) and b's replacement (primed from the retry)
  const std::vector<float>& y = got[2];
  // Sounding throughout from beat 1 on: no gap where the Tones voice hands over.
  double minRms = 1.0;
  for (size_t at = 24000 + 960; at + 480 < y.size(); at += 480) minRms = std::min(minRms, rmsOf(y, at, at + 480));
  MESSAGE("fallen-back voice: quietest 10 ms after its start ", minRms);
  CHECK(minRms > 0.25);
  // No click: no step larger than the 275 Hz sine's own (0.5 · 2π · 275 / 48000 = 0.018) beyond a small margin.
  double worst = 0.0;
  for (size_t i = 24000 + 96; i + 1 < y.size(); ++i) worst = std::max(worst, static_cast<double>(std::abs(y[i + 1] - y[i])));
  MESSAGE("largest step ", worst);
  CHECK(worst < 0.025);
}

TEST_CASE("M6 M12: Tones is exact for one pitched voice only; on a chord its partials drift (pinned); Complex keeps them") {
  // Tones aligns each grain by one lag (WSOLA), which can continue one period: a triad's partials drift. Pinned as
  // measured (the M6 review's probe), so a change of behaviour shows; the mode's docs and tooltip say "monophonic".
  const double fs[3] = {220.0, 277.18, 329.63};
  const e::ClipSample chord = makeSample(static_cast<int64_t>(kSr * 20.0), 1, [&](uint32_t, int64_t i) {
    double v = 0.0;
    for (const double f : fs) v += 0.25 * std::sin(2.0 * std::numbers::pi * f * static_cast<double>(i) / kSr);
    return static_cast<float>(v);
  });
  for (const pq::dsp::AudioWarp w : {pq::dsp::AudioWarp::Tones, pq::dsp::AudioWarp::Complex}) {
    CAPTURE(static_cast<int>(w));
    Rig rig(128);
    rig.tempo({{0, 97.0, pq::TempoCurve::Step}});
    rig.audio({{1, {warped(w, 1, 0, kPpq * 16, 120.0)}}}, {chord});
    rig.play(0);
    const std::vector<float> o = rig.render(static_cast<uint64_t>(kSr * 3.2));
    double err[3], level[3];
    for (int k = 0; k < 3; ++k) {
      err[k] = cents(peakHz(o, 4800, 131072, fs[k]), fs[k]);
      level[k] = dtftMag(o, 4800, 131072, fs[k]) / (0.25 * 131072 / 4);
    }
    MESSAGE(std::string(w == pq::dsp::AudioWarp::Tones ? "Tones" : "Complex"), " on a 220 / 277 / 330 Hz triad at 97 BPM: errors ", err[0], " / ",
            err[1], " / ", err[2], " cents; levels ", level[0], " / ", level[1], " / ", level[2]);
    if (w == pq::dsp::AudioWarp::Tones) {  // measured +20.1 / −0.6 / −5.6 ¢, levels 0.28 / 0.88 / 0.43
      CHECK(err[0] == doctest::Approx(20.1).epsilon(0.1));
      CHECK(std::abs(err[1]) < 2.0);
      CHECK(err[2] == doctest::Approx(-5.6).epsilon(0.2));
      CHECK(level[0] == doctest::Approx(0.28).epsilon(0.2));
    } else {
      for (int k = 0; k < 3; ++k) {
        CHECK(std::abs(err[k]) <= 1.0);
        CHECK(level[k] > 0.8);
      }
    }
  }
}

// SM.4: the Beats / Tones / Texture renderer moved into dsp::WarpVoice (pq/dsp/warp_voice.h); the clip player is its
// first client. These hashes were recorded from the clip player BEFORE the extraction (main 939bcf57): every render
// below must stay bit-identical (FNV-1a over both channels' float bits).
namespace {

uint64_t fnv(const std::vector<float>& v) {
  uint64_t h = 1469598103934665603ull;
  for (float f : v) {
    const auto b = std::bit_cast<uint32_t>(f);
    for (int k = 0; k < 4; ++k) {
      h ^= (b >> (8 * k)) & 0xFFu;
      h *= 1099511628211ull;
    }
  }
  return h;
}

std::vector<e::AudioClipDesc> sm4Cases() {
  std::vector<e::AudioClipDesc> v = everyMode();
  // More of the Beats / Tones / Texture paths: Off loops, an envelope, transient slices, forward Texture, a loud
  // transpose (mips), a slow Tones (alignment over long lags).
  e::AudioClipDesc b = warped(pq::dsp::AudioWarp::Beats, 11, 0, kPpq * 3, 120.0);
  b.stretch.sliceLoop = pq::dsp::WarpSliceLoop::Off;
  b.stretch.envelope = 35.0f;
  b.stretch.pitchRatio = 0.8;
  v.push_back(b);
  e::AudioClipDesc bt = warped(pq::dsp::AudioWarp::Beats, 12, 0, kPpq * 3, 120.0);
  bt.stretch.granulation = 0;
  bt.stretch.sliceLoop = pq::dsp::WarpSliceLoop::Forward;
  static const std::vector<double> onsets = [] {
    std::vector<double> o;
    for (int h = 0; h < kHits; ++h) o.push_back(static_cast<double>(h * kHitFrames) + 3.0);
    return o;
  }();
  bt.transients = onsets;
  v.push_back(bt);
  e::AudioClipDesc x = warped(pq::dsp::AudioWarp::Texture, 13, 0, kPpq * 3, 90.0);
  x.stretch.flux = 100.0f;
  x.stretch.pitchRatio = 1.3;
  v.push_back(x);
  e::AudioClipDesc t = warped(pq::dsp::AudioWarp::Tones, 14, 0, kPpq * 3, 140.0);
  t.stretch.pitchRatio = 2.9;  // above rate 2
  t.stretch.grainSeconds = 0.08;
  v.push_back(t);
  e::AudioClipDesc t2 = warped(pq::dsp::AudioWarp::Tones, 15, 0, kPpq * 3, 70.0);
  t2.stretch.pitchRatio = 0.6;
  t2.reverse = true;
  v.push_back(t2);
  return v;
}

}  // namespace

// SM.15: these hashes pin the UNIFIED renderer (pq/dsp/warp_voice.h: one Beats — integer-clock events, clock fades —
// and one Hann window for the clip player and the Sampler). They were re-recorded once, with SM.15, after every
// quality check in this file (Beats ± 1 ms, Tones ± 0.5 ¢, Texture's level, the Complex cases, block-size and
// streamed = resident identity) passed unchanged; before SM.15 they pinned T6.3's closed-form Beats. A change that
// moves them changes what clips sound like: look at why before recording again.
TEST_CASE("SM.15: clip-player Beats / Tones / Texture renders are pinned (the unified warp renderer)") {
  const e::ClipSample s = makeSample(400000, 2, busy);
  const std::vector<e::AudioClipDesc> all = sm4Cases();
  std::vector<uint64_t> got;
  for (size_t only = 0; only < all.size(); ++only)
    for (const bool ramp : {false, true}) {
      if (pq::dsp::warpComplex(all[only].warp) || all[only].warp == pq::dsp::AudioWarp::RePitch) continue;
      CAPTURE(only);
      CAPTURE(ramp);
      std::vector<uint64_t> h;
      for (uint32_t block : {64u, 37u}) {
        Rig rig(block);
        if (ramp) rig.tempo({{0, 100.0, pq::TempoCurve::Linear}, {kEveryModeEnd, 150.0, pq::TempoCurve::Step}});
        else rig.tempo({{0, 128.0, pq::TempoCurve::Step}});
        e::AudioClipDesc c = all[only];
        c.crossfadeIn = 0;
        const Ticks end = c.start + c.length;
        rig.audio({{1, {c}}}, {s});
        rig.play(c.start > kPpq ? c.start - kPpq : 0);
        std::vector<float> r;
        std::vector<float> l = rig.render(static_cast<uint64_t>(rig.map.ticksToSamples(end - (c.start > kPpq ? c.start - kPpq : 0), kSr)), 0, 0, &r);
        l.insert(l.end(), r.begin(), r.end());
        float peak = 0.0f;
        for (float y : l) peak = std::max(peak, std::abs(y));
        CHECK(peak > 0.05f);
        h.push_back(fnv(l));
      }
      CHECK(h[0] == h[1]);
      got.push_back(h[0]);
    }
  // Every everyMode() clip at once (crossfades, Complex and Re-Pitch around the stretch modes).
  for (const bool ramp : {false, true}) {
    Rig rig(64);
    if (ramp) rig.tempo({{0, 100.0, pq::TempoCurve::Linear}, {kEveryModeEnd, 150.0, pq::TempoCurve::Step}});
    else rig.tempo({{0, 128.0, pq::TempoCurve::Step}});
    rig.audio({{1, everyMode()}}, {s});
    rig.play(0);
    std::vector<float> r;
    std::vector<float> l = rig.render(static_cast<uint64_t>(rig.map.ticksToSamples(kEveryModeEnd, kSr)), 0, 0, &r);
    l.insert(l.end(), r.begin(), r.end());
    got.push_back(fnv(l));
  }
  std::string list;
  for (uint64_t x : got) list += std::to_string(x) + "ull, ";
  MESSAGE("hashes: ", list);
  const std::vector<uint64_t> want = {
      6206821551932379371ull, 9561215612330997534ull, 5034239892005293371ull, 10067565212378688804ull,
      7361752640460143538ull, 2303909819983500404ull, 8525543786382301828ull, 2557884976587432538ull,
      13237843331323705060ull, 4804409974389055079ull, 4880291945834386167ull, 11281089271503207507ull,
      42480860076646277ull, 17916843422693529066ull, 12744396353475487886ull, 3797839237123770861ull,
      12619082166495659721ull, 11952104424440661977ull, 3069216394029115078ull, 8453846467329063909ull,
      6209463455402179531ull, 16959117394207452233ull};
  CHECK(got == want);
}

// ---- SM.16: one Complex stream ------------------------------------------------------------------------------------------
namespace {

// What dsp::ComplexStream did in one chunk (the test probe, complex_stream.h): the vocoder frame it starts at, the
// unfolded source frames it consumed and a hash of the input it gathered.
struct StreamChunk {
  int64_t vHi = 0, from = 0, to = 0, lead = 0;
  uint64_t hash = 0;
  friend bool operator==(const StreamChunk&, const StreamChunk&) = default;
};
struct StreamTrace {
  std::vector<StreamChunk> chunks;
  pq::dsp::ComplexProbe probe{&StreamTrace::on, this};
  static void on(void* user, const pq::dsp::ComplexStream& st, int64_t k0, int64_t k1, int64_t lead, const pq::dsp::ComplexIn& in,
                 uint32_t channels) {
    uint64_t h = 1469598103934665603ull;
    for (uint32_t c = 0; c < channels; ++c)
      for (int64_t i = 0; i < k1 - k0 - lead; ++i) h = (h ^ std::bit_cast<uint32_t>(in.ch[c][i])) * 1099511628211ull;
    static_cast<StreamTrace*>(user)->chunks.push_back({st.vHi, st.u0 + k0, st.u0 + k1, lead, h});
  }
};

}  // namespace

TEST_CASE("SM.16: the clip player and the Sampler's Complex voice drive the same stream (same chunks, same input, same audio)") {
  // One stereo source (noise + a tone), played at 90 BPM against its own 120 (the vocoder stretches by 4 / 3), pitch
  // rate 1, by a Complex clip and by a Sampler Complex voice. Both hosts are dsp::ComplexStream's: the stream primes
  // on the same grid, consumes the same source frames chunk by chunk, feeds the vocoder the same input, and — the
  // clip copying the vocoder's output, the voice's cubic reading it on whole frames — the two play the same samples.
  constexpr int64_t kLen = 48000 * 3;
  constexpr uint32_t kSeedOfVoices = 0x5A3D17u;  // (the Sampler's stretcher seed: the clip's is its `seed`)
  std::vector<float> l(static_cast<size_t>(kLen)), r(l.size());
  uint32_t x = 12345;
  for (size_t i = 0; i < l.size(); ++i) {
    x = x * 1664525u + 1013904223u;
    const float nz = static_cast<float>(static_cast<int32_t>(x >> 8) & 0xFFFF) / 65536.0f - 0.5f;
    l[i] = 0.3f * nz + 0.3f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 220.0 * static_cast<double>(i) / kSr));
    r[i] = 0.3f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 331.0 * static_cast<double>(i) / kSr)) - 0.2f * nz;
  }
  constexpr size_t kFrames = 40000;  // of the voice / of the clip from its start

  // The clip: from beat 1 (primed in its look-ahead: no late start), played from 0.
  StreamTrace clipTrace;
  std::vector<float> clipL, clipR;
  SampleTime clipStart = 0;
  {
    const e::ClipSample s = makeSample(kLen, 2, [&](uint32_t c, int64_t i) { return (c == 0 ? l : r)[static_cast<size_t>(i)]; });
    Rig rig(64);
    rig.tempo({{0, 90.0, pq::TempoCurve::Step}});
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Complex, 1, kPpq, kPpq * 8, 120.0);
    c.stretch.seed = kSeedOfVoices;
    rig.audio({{1, {c}}}, {s});
    rig.play(0);
    clipStart = rig.map.ticksToSamples(kPpq, kSr);
    pq::dsp::tComplexProbe = &clipTrace.probe;
    clipL = rig.render(static_cast<uint64_t>(clipStart) + kFrames, 0, 0, &clipR);
    pq::dsp::tComplexProbe = nullptr;
    CHECK(rig.tl->clipPlayer().stats().stretchLateStarts == 0);
  }

  // The voice: triggered at frame 0 on stretcher 0 (lead 0), rate 1, the same tempi.
  StreamTrace voiceTrace;
  std::vector<float> voiceL(kFrames), voiceR(kFrames);
  {
    pq::EpochReclaimer reclaimer{1};
    pq::dsp::SampleSlot slot;
    auto data = pq::dsp::SampleData::build(l, r).value();
    REQUIRE(slot.publish(pq::dsp::SampleData::source(data, kSr), kSr, reclaimer).ok());
    const pq::dsp::WarpSource src = pq::dsp::warpSourceOf(*slot.acquire());
    auto bank = pq::dsp::SamplerStretch::build(1, 2, kSr);
    pq::dsp::WarpVoiceRun run;
    run.mode = pq::dsp::AudioWarp::Complex;
    run.start = 0.0;
    run.end = static_cast<double>(kLen);
    run.bpm = 90.0;
    run.sampleBpm = 120.0;
    run.sampleRate = kSr;
    const pq::dsp::WarpRunLaw law = pq::dsp::warpRunLaw(src, run);
    std::vector<float> gain(pq::dsp::kWarpVoiceChunk + 16), ca(pq::dsp::kWarpMaxAlignLen + 64),
        cb(pq::dsp::kWarpMaxAlignLen + 2 * pq::dsp::kWarpMaxAlignLags + 64), gather(2 * pq::dsp::kWarpGatherFrames);
    const pq::dsp::WarpScratch ws{gain.data(), ca.data(), cb.data(), gather.data()};
    pq::dsp::WarpVoice v;
    pq::dsp::ComplexVoice cv;
    v.trigger(src, run, law);
    cv.trigger(bank.get(), 0);
    std::vector<float> rate(64, 1.0f), pos(64), playing(64);
    pq::DenormalGuard dg;
    pq::dsp::tComplexProbe = &voiceTrace.probe;
    for (size_t t = 0; t < kFrames; t += 64)
      cv.render(bank.get(), 0, v, src, run, law, rate.data(), 64, voiceL.data() + t, voiceR.data() + t, pos.data(), playing.data(), ws);
    pq::dsp::tComplexProbe = nullptr;
    CHECK(cv.phase == pq::dsp::ComplexVoice::kOn);
  }

  // The same chunk schedule and vocoder input (the clip also computes its lead ahead, and its pre-roll: compare the
  // chunks both made).
  const size_t common = std::min(clipTrace.chunks.size(), voiceTrace.chunks.size());
  MESSAGE("chunks: clip ", clipTrace.chunks.size(), ", voice ", voiceTrace.chunks.size());
  REQUIRE(common > 300);
  size_t differ = 0;
  for (size_t i = 0; i < common; ++i) differ += clipTrace.chunks[i] == voiceTrace.chunks[i] ? 0u : 1u;
  CHECK(differ == 0);
  CHECK(clipTrace.chunks[0].vHi == voiceTrace.chunks[0].vHi);
  CHECK(clipTrace.chunks[common - 1].to == voiceTrace.chunks[common - 1].to);
  // 4 / 3 stretch: a chunk of 128 vocoder frames consumes 96 source frames.
  CHECK(voiceTrace.chunks[200].to - voiceTrace.chunks[200].from == 96);
  // The same audio once the voice plays its vocoder (its Tones onset and 2 ms cross are over well before 8000).
  size_t audio = 0;
  float peak = 0.0f;
  for (size_t y = 8000; y < kFrames; ++y) {
    audio += clipL[static_cast<size_t>(clipStart) + y] != voiceL[y] ? 1u : 0u;
    audio += clipR[static_cast<size_t>(clipStart) + y] != voiceR[y] ? 1u : 0u;
    peak = std::max(peak, std::abs(voiceL[y]));
  }
  CHECK(audio == 0);
  CHECK(peak > 0.1f);
}

// BL: a looped Beats clip plays every loop pass like the first (user report: from the second pass on every slice was
// far louder and clicked). A 1-bar drum loop (a hit every eighth) looped over the whole bar, 4 passes at 90 / 150 BPM:
// each pass's RMS and peak within 1 % of pass 1's, its largest sample-to-sample step no larger than pass 1's (+5 %).
TEST_CASE("BL: a looped Beats clip plays every loop pass like the first (level, peaks, no clicks; reverse too)") {
  const e::ClipSample loop = makeSample(kHitFrames * 8, 1, [](uint32_t, int64_t i) { return drum(i); });
  const std::vector<float> src = [&] {
    std::vector<float> v(static_cast<size_t>(kHitFrames * 8));
    for (size_t i = 0; i < v.size(); ++i) v[i] = drum(static_cast<int64_t>(i));
    return v;
  }();
  const float* ch = src.data();
  const std::vector<double> onsets = pq::media::detectTransients(&ch, 1, static_cast<int64_t>(src.size()), 48000);
  struct Case {
    double bpm;
    Ticks granulation;
    pq::dsp::WarpSliceLoop loopMode;
    float envelope;
    Ticks loopStart;
    bool reverse = false;
  };
  const Ticks bar = kPpq * 4;
  for (const Case k : {Case{90.0, kPpq / 4, pq::dsp::WarpSliceLoop::Forward, 100.0f, 0},
                       Case{150.0, kPpq / 4, pq::dsp::WarpSliceLoop::Forward, 100.0f, 0},
                       Case{90.0, 0, pq::dsp::WarpSliceLoop::Forward, 100.0f, 0},
                       Case{90.0, 0, pq::dsp::WarpSliceLoop::BackForward, 100.0f, 0},
                       Case{90.0, 0, pq::dsp::WarpSliceLoop::Off, 100.0f, 0},
                       Case{90.0, 0, pq::dsp::WarpSliceLoop::Forward, 60.0f, 0},
                       Case{90.0, kPpq / 4, pq::dsp::WarpSliceLoop::Forward, 100.0f, kPpq},
                       Case{90.0, 0, pq::dsp::WarpSliceLoop::Forward, 100.0f, 0, true},
                       Case{150.0, 0, pq::dsp::WarpSliceLoop::BackForward, 60.0f, 0, true}}) {
    CAPTURE(k.bpm);
    CAPTURE(k.granulation);
    CAPTURE(static_cast<int>(k.loopMode));
    CAPTURE(k.envelope);
    CAPTURE(k.loopStart);
    CAPTURE(k.reverse);
    Rig rig(256);
    rig.tempo({{0, k.bpm, pq::TempoCurve::Step}});
    const Ticks span = bar - k.loopStart;
    const int passes = 4;
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Beats, 1, 0, k.loopStart + span * passes, 120.0);
    c.stretch.granulation = k.granulation;
    c.stretch.sliceLoop = k.loopMode;
    c.stretch.envelope = k.envelope;
    c.transients = onsets;
    c.loop = {true, k.loopStart, bar};
    c.reverse = k.reverse;
    rig.audio({{1, {c}}}, {loop});
    rig.play(0);
    const SampleTime end = rig.map.ticksToSamples(c.length, kSr);
    const std::vector<float> out = rig.render(static_cast<uint64_t>(end));
    struct Stat {
      double rms = 0.0;
      float peak = 0.0f, step = 0.0f;
    };
    std::vector<Stat> st;
    for (int p = 0; p < passes; ++p) {
      // Each pass, skipping 5 ms at both ends (the wrap's own crossfade belongs to neither).
      const SampleTime a = rig.map.ticksToSamples(k.loopStart + span * p, kSr) + 240;
      const SampleTime b = rig.map.ticksToSamples(k.loopStart + span * (p + 1), kSr) - 240;
      Stat s;
      s.rms = rmsOf(out, static_cast<size_t>(a), static_cast<size_t>(b));
      for (SampleTime t = a; t < b; ++t) {
        s.peak = std::max(s.peak, std::abs(out[static_cast<size_t>(t)]));
        s.step = std::max(s.step, std::abs(out[static_cast<size_t>(t)] - out[static_cast<size_t>(t - 1)]));
      }
      MESSAGE("pass ", p, ": rms ", s.rms, " peak ", s.peak, " max step ", s.step);
      st.push_back(s);
    }
    // (With a loop start past the content start, pass 0 also plays the content before the loop: compare from pass 1.)
    const Stat ref = st[k.loopStart > 0 ? 1 : 0];
    REQUIRE(ref.rms > 0.01);
    for (int p = 1; p < passes; ++p) {
      CAPTURE(p);
      CHECK(std::abs(st[static_cast<size_t>(p)].rms / ref.rms - 1.0) <= 0.01);
      CHECK(std::abs(st[static_cast<size_t>(p)].peak / ref.peak - 1.0f) <= 0.01f);
      CHECK(st[static_cast<size_t>(p)].step <= ref.step * 1.05f);
    }
  }
}

// ---- GR.13: audio clips under a groove (audio_sequence.h "Clip warp") -------------------------------------------------
// A clip's anchors: its start and end, its warp markers (each loop pass), its crossfade edges and (GL.3,
// docs/plans/BR13.md "GL.3": the user reversed GR.13's "existing points only" on 2026-12-14) the groove's division
// points inside it; Warp Off only its ends. These replace GR.9's cases (every clip read R⁻¹ and Warp Off was
// resampled: gone by the user's decision, docs/plans/GR.md "Round 3", 5).

namespace {

// A track groove warp R over [begin, end) repeating one cycle of `period` with one node written `src` → played `dst`.
struct Region {
  pq::WarpPool pool;
  pq::WarpRange range;
  pq::TimeWarp view() const { return pool.view(range); }
};
Region region(Ticks begin, Ticks end, Ticks period, Ticks src, Ticks dst, double amount = 1.0) {
  Region r;
  const pq::WarpCycleId cy = r.pool.addCycle(period, std::vector<pq::WarpNode>{{src, dst}}, amount);
  r.range = r.pool.addWarp(std::vector<pq::WarpPiece>{{cy, begin, end, begin}});
  return r;
}

// The image of `slots` under the track groove `r` (every slot's): the clips' warps through e::setClipWarps.
std::unique_ptr<e::AudioSequenceImage> buildWarped(const Rig& rig, std::vector<e::AudioTrackDesc> slots, std::vector<e::ClipSample> samples,
                                                   const Region& r) {
  e::AudioBuildOptions o;
  o.sampleRate = rig.cfg.sampleRate;
  for (e::AudioTrackDesc& t : slots) e::setClipWarps(t, r.view(), o.warps);
  auto img = e::AudioSequenceImage::build(slots, std::move(samples), rig.map, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  return std::move(img.value());
}

// `extra` and every multiple of `step` in [0, end] (GL.3: a groove's division points are a clip's anchors).
std::vector<Ticks> gridAnd(Ticks step, Ticks end, std::initializer_list<Ticks> extra) {
  std::vector<Ticks> v(extra);
  for (Ticks t = 0; t <= end; t += step) v.push_back(t);
  return v;
}

// The straight lines through (written anchor, R(anchor)), computed here: written → played and back.
struct Anchors {
  std::vector<double> x, y;
  Anchors(const Region& r, std::initializer_list<Ticks> written) : Anchors(r, std::vector<Ticks>(written)) {}
  Anchors(const Region& r, std::vector<Ticks> written) {
    std::sort(written.begin(), written.end());
    written.erase(std::unique(written.begin(), written.end()), written.end());
    for (const Ticks a : written) {
      x.push_back(static_cast<double>(a));
      y.push_back(static_cast<double>(r.view().fwd(a)));
    }
  }
  static double lerp(const std::vector<double>& from, const std::vector<double>& to, double v) {
    size_t k = 1;
    while (k + 1 < from.size() && v >= from[k]) ++k;
    return to[k - 1] + (v - from[k - 1]) * (to[k] - to[k - 1]) / (from[k] - from[k - 1]);
  }
  double played(double written) const { return lerp(x, y, written); }
  double written(double played) const { return lerp(y, x, played); }
};

e::ClipSample sine64(int64_t frames) {
  return makeSample(frames, 1, [](uint32_t, int64_t i) { return static_cast<float>(std::sin(2.0 * std::numbers::pi * static_cast<double>(i) / 64.0)); });
}

// The worst phase error (source frames) of a render of a period-64 sine against the law (source frames from s0),
// over 256-sample windows on one linear piece of the law. *windows: how many were fitted.
double worstPhase(const std::vector<float>& out, const std::vector<double>& law, SampleTime s0, SampleTime from, SampleTime to, int* windows) {
  constexpr double P = 64.0;
  double worst = 0.0;
  *windows = 0;
  for (SampleTime w = from; w + 256 < to; w += 1000) {
    const double fA = law[static_cast<size_t>(w - s0)], fB = law[static_cast<size_t>(w - s0 + 255)];
    const double rate = (fB - fA) / 255.0;
    bool kink = false;
    for (int i = 1; i < 255 && !kink; ++i)
      kink = std::abs(law[static_cast<size_t>(w - s0 + i)] - (fA + rate * i)) > 1e-6;
    if (kink) continue;
    const double omega = 2.0 * std::numbers::pi * rate / P;
    double sc = 0, ss = 0, cc = 0, cs = 0, s2 = 0;
    for (int i = 0; i < 256; ++i) {
      const double y = out[static_cast<size_t>(w + i)], co = std::cos(omega * i), si = std::sin(omega * i);
      sc += y * co, ss += y * si, cc += co * co, s2 += si * si, cs += co * si;
    }
    const double det = cc * s2 - cs * cs;
    const double a = (sc * s2 - ss * cs) / det, b = (ss * cc - sc * cs) / det;
    double err = std::fmod(std::atan2(a, b) / (2.0 * std::numbers::pi) * P - std::fmod(fA, P) + 10.0 * P, P);
    if (err > P / 2) err -= P;
    worst = std::max(worst, std::abs(err));
    ++*windows;
  }
  return worst;
}

size_t diffCount(const std::vector<float>& a, const std::vector<float>& b) {
  if (a.size() != b.size()) return std::max(a.size(), b.size());
  size_t d = 0;
  for (size_t k = 0; k < a.size(); ++k) d += a[k] != b[k] ? 1u : 0u;
  return d;
}

// The samples (from s0) where the law's rate changes: |second difference| above 1e-6 frames.
std::vector<SampleTime> rateChanges(const std::vector<double>& law, SampleTime s0) {
  std::vector<SampleTime> out;
  for (size_t i = 1; i + 1 < law.size(); ++i)
    if (std::abs(law[i + 1] - 2.0 * law[i] + law[i - 1]) > 1e-6) out.push_back(s0 + static_cast<SampleTime>(i));
  return out;
}

// A warped clip whose markers (segment starts) sit at `markers` on one straight law (the markers change no rate
// themselves: whatever changes at them is the groove's doing).
e::AudioClipDesc marked(pq::dsp::AudioWarp w, uint32_t id, Ticks start, Ticks length, std::initializer_list<Ticks> markers) {
  e::AudioClipDesc c = warped(w, id, start, length, 120.0);
  for (const Ticks m : markers) c.segments.push_back({m, c.framesPerTick * static_cast<double>(m), c.framesPerTick});
  return c;
}

}  // namespace

TEST_CASE("GL.3: Re-Pitch under a swing groove changes rate at the groove's divisions (each plays at R); a marker written "
          "at a plays at R(a)") {
  Rig rig(64);
  rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
  // 8th swing over the clip: R's divisions are every 8th (the written offbeat plays at 2/3 of its beat). The clip's
  // ends sit on beats (R is the identity there); its markers: the written offbeat of beat 1 (a division itself), one in
  // a stretched part, one in a squeezed part (both on R's line between two divisions: they bend nothing).
  const Region sw = region(0, kPpq * 8, kPpq, kPpq / 2, kPpq * 2 / 3);
  const Ticks m1 = kPpq + kPpq / 2, m2 = kPpq * 3 + kPpq / 4, m3 = kPpq * 5 + kPpq * 3 / 4;
  const e::AudioClipDesc c = marked(pq::dsp::AudioWarp::RePitch, 1, 0, kPpq * 8, {m1, m2, m3});  // rate 1 unwarped
  const Anchors an(sw, gridAnd(kPpq / 2, kPpq * 8, {m1, m2, m3}));
  CHECK(sw.view().fwd(m1) == kPpq + kPpq * 2 / 3);  // R(1.5) = 1 2/3
  auto img = buildWarped(rig, {{1, {c}}}, {sine64(300000)}, sw);
  const e::AudioSequenceImage::Clip& ic = img->clips(0)[0];
  REQUIRE(ic.warped);
  CHECK(ic.bodyStart == 0);
  CHECK(ic.bodyEnd == rig.map.ticksToSamples(kPpq * 8, kSr));
  // The law: the source frame of the written tick the anchors' straight lines put at each sample.
  std::vector<double> law;
  double lawErr = 0.0;
  for (SampleTime s = ic.bodyStart; s < ic.bodyEnd; ++s) {
    law.push_back(*img->sourceFrame(ic, s));
    lawErr = std::max(lawErr, std::abs(law.back() - an.written(rig.map.samplesToTicks(s, kSr)) * c.framesPerTick));
  }
  CHECK(lawErr < 1e-6);
  // Each marker plays at R(marker): the frame at that sample is the marker's (within the sample's rounding).
  for (const Ticks m : {m1, m2, m3}) {
    const SampleTime s = rig.map.ticksToSamples(sw.view().fwd(m), kSr);
    CHECK(std::abs(law[static_cast<size_t>(s)] - static_cast<double>(m) * c.framesPerTick) < 2.0);
  }
  // The rate changes at every division (played: each beat and 2/3 of each beat) and nowhere else (not at m2, m3).
  std::vector<SampleTime> divSamples;
  for (Ticks d = kPpq / 2; d < kPpq * 8; d += kPpq / 2) divSamples.push_back(rig.map.ticksToSamples(sw.view().fwd(d), kSr));
  const std::vector<SampleTime> ch = rateChanges(law, ic.bodyStart);
  std::vector<size_t> seen(divSamples.size(), 0);
  for (const SampleTime s : ch) {
    bool atDiv = false;
    for (size_t k = 0; k < divSamples.size(); ++k)
      if (std::abs(s - divSamples[k]) <= 1) {
        atDiv = true;
        ++seen[k];
      }
    CHECK_MESSAGE(atDiv, "rate change at sample ", s);
  }
  for (size_t k = 0; k < seen.size(); ++k) CHECK_MESSAGE(seen[k] > 0, "no rate change at division ", k + 1);
  // The rates: over the first written 8th (0 → 0, 0.5 → 2/3 beats) 0.75, over the second 1.5; pitch follows.
  CHECK((law[5000] - law[4000]) / 1000.0 == doctest::Approx(0.75).epsilon(1e-6));
  CHECK((law[21000] - law[20000]) / 1000.0 == doctest::Approx(1.5).epsilon(1e-6));
  const SampleTime s0 = ic.bodyStart, s1 = ic.bodyEnd;
  REQUIRE(rig.tl->publishAudio(std::move(img)).ok());
  rig.play(0);
  const std::vector<float> out = rig.render(static_cast<uint64_t>(s1));
  int windows = 0;
  const double worst = worstPhase(out, law, s0, s0 + 512, s1 - 512, &windows);
  MESSAGE("Re-Pitch under a groove: worst source position error ", worst, " frames over ", windows, " windows");
  CHECK(windows > 100);
  CHECK(worst < 0.01);
}

TEST_CASE("GL.3: Beats under a swing groove: the slices move with Rc — a hit on a marker plays at R(marker), every hit on a "
          "division at R of it (within 1 ms; grid and transient slices); the law bends only at the anchors") {
  const e::ClipSample loop = makeSample(kHitFrames * kHits, 1, [](uint32_t, int64_t i) { return drum(i); });
  std::vector<float> src(static_cast<size_t>(kHitFrames * kHits));
  for (size_t i = 0; i < src.size(); ++i) src[i] = drum(static_cast<int64_t>(i));
  const float* ch = src.data();
  const std::vector<double> onsets = pq::media::detectTransients(&ch, 1, static_cast<int64_t>(src.size()), 48000);
  REQUIRE(onsets.size() == static_cast<size_t>(kHits));
  const Region sw = region(0, kPpq * 8, kPpq, kPpq / 2, kPpq * 2 / 3);
  const Ticks m1 = kPpq + kPpq / 2, m2 = kPpq * 5;  // the offbeat of beat 1 (R: 1 2/3), beat 5 (R: 5)
  const Anchors an(sw, gridAnd(kPpq / 2, kPpq * 8, {m1, m2}));
  for (const Ticks gran : {kPpq / 4, Ticks{0}}) {
    CAPTURE(gran);
    Rig rig(256);
    rig.tempo({{0, 120.0, pq::TempoCurve::Step}});  // the source's tempo: only the groove moves the hits
    e::AudioClipDesc c = marked(pq::dsp::AudioWarp::Beats, 1, 0, kPpq * 8, {m1, m2});
    c.stretch.granulation = gran;
    c.transients = onsets;
    auto img = buildWarped(rig, {{1, {c}}}, {loop}, sw);
    const e::AudioSequenceImage::Clip& ic = img->clips(0)[0];
    REQUIRE(ic.warped);
    std::vector<double> law;
    for (SampleTime s = ic.bodyStart; s < ic.bodyEnd; ++s) law.push_back(*img->sourceFrame(ic, s));
    for (const SampleTime s : rateChanges(law, ic.bodyStart)) {
      bool atAnchor = false;
      for (const double y : an.y) atAnchor = atAnchor || std::abs(s - rig.map.ticksToSamples(static_cast<Ticks>(y), kSr)) <= 1;
      CHECK_MESSAGE(atAnchor, "rate change at sample ", s);
    }
    REQUIRE(rig.tl->publishAudio(std::move(img)).ok());
    rig.play(0);
    const std::vector<float> out = rig.render(static_cast<uint64_t>(rig.map.ticksToSamples(kPpq * 8, kSr)));
    double worst = 0.0, moved = 0.0;
    for (int h = 0; h < kHits; ++h) {
      const Ticks written = static_cast<Ticks>(h) * kPpq / 2;
      const auto played = static_cast<Ticks>(std::llround(an.played(static_cast<double>(written))));
      moved = std::max(moved, std::abs(static_cast<double>(played - written)));
      const SampleTime expected = rig.map.ticksToSamples(played, kSr);
      const double off = std::abs(static_cast<double>(hitNear(out, expected, src, static_cast<int64_t>(h) * kHitFrames)));
      if (off > 48.0) MESSAGE("hit ", h, ": ", off, " samples from ", expected);
      worst = std::max(worst, off);
    }
    MESSAGE("Beats under a groove: worst hit offset ", worst / 48.0, " ms");
    CHECK(worst <= 48.0);
    CHECK(moved > static_cast<double>(kPpq) / 8.0);  // (the groove did move hits)
  }
}

TEST_CASE("GL.3: a break with no markers, its edges on beats, under a 16th swing: the hit on each written 16th plays at "
          "that 16th's R (within 1 ms on the render; grid and transient slices)") {
  // The loop read as 60 BPM (its 8ths, 12000 frames, are 16ths at 60 BPM) at 60 BPM in Beats: a hit on every written
  // 16th, nothing stretched but by the groove. 16th swing: the odd 16ths at 2/3 of their 8th.
  // GR.13 left this clip unwarped (no anchor inside it moved); GL.3's divisions move every odd 16th.
  const e::ClipSample loop = makeSample(kHitFrames * kHits, 1, [](uint32_t, int64_t i) { return drum(i); });
  std::vector<float> src(static_cast<size_t>(kHitFrames * kHits));
  for (size_t i = 0; i < src.size(); ++i) src[i] = drum(static_cast<int64_t>(i));
  const float* ch = src.data();
  const std::vector<double> onsets = pq::media::detectTransients(&ch, 1, static_cast<int64_t>(src.size()), 48000);
  REQUIRE(onsets.size() == static_cast<size_t>(kHits));
  const Ticks len = kHits * kPpq / 4;
  const Region sw = region(0, len, kPpq / 2, kPpq / 4, kPpq / 3);
  for (const Ticks gran : {kPpq / 4, Ticks{0}}) {
    CAPTURE(gran);
    Rig rig(256);
    rig.tempo({{0, 60.0, pq::TempoCurve::Step}});
    e::AudioClipDesc c = warped(pq::dsp::AudioWarp::Beats, 1, 0, len, 60.0);
    c.stretch.granulation = gran;
    c.transients = onsets;
    auto img = buildWarped(rig, {{1, {c}}}, {loop}, sw);
    REQUIRE(img->clips(0)[0].warped);
    REQUIRE(rig.tl->publishAudio(std::move(img)).ok());
    rig.play(0);
    const std::vector<float> out = rig.render(static_cast<uint64_t>(rig.map.ticksToSamples(len + kPpq, kSr)));
    double worst = 0.0;
    int moved = 0;
    for (int h = 0; h < kHits; ++h) {
      const Ticks written = static_cast<Ticks>(h) * kPpq / 4, played = sw.view().fwd(written);
      moved += played != written ? 1 : 0;
      const SampleTime expected = rig.map.ticksToSamples(played, kSr);
      const double off = std::abs(static_cast<double>(hitNear(out, expected, src, static_cast<int64_t>(h) * kHitFrames)));
      if (off > 48.0) MESSAGE("hit ", h, ": ", off, " samples from ", expected);
      worst = std::max(worst, off);
    }
    MESSAGE("a break under a 16th swing (no markers): worst hit offset ", worst / 48.0, " ms");
    CHECK(worst <= 48.0);
    CHECK(moved == kHits / 2);
  }
}

TEST_CASE("GR.13: 16 one-shot Warp Off clips on 16ths under a 16th swing start at R(16th), their samples bit-equal to the "
          "same clips unwarped") {
  // 16th swing: the odd 16ths play at 2/3 of their eighth. Each clip: a 32nd of the sample from its own frame, at a
  // speed that is not the engine's (the resampler reads fractional positions: they must be the same ones).
  const Region sw = region(0, kPpq * 4, kPpq / 2, kPpq / 4, kPpq / 3);
  const e::ClipSample s = makeSample(200000, 2, busy);
  std::vector<e::AudioClipDesc> clips;
  for (uint32_t k = 0; k < 16; ++k) {
    e::AudioClipDesc c;
    c.id = k + 1;
    c.warp = pq::dsp::AudioWarp::Off;
    c.start = static_cast<Ticks>(k) * kPpq / 4;
    c.length = kPpq / 8;
    c.speed = 44100.0;
    c.contentStartFrame = 1000.0 + 5000.0 * k;
    c.fadeOut = kPpq / 32;
    clips.push_back(c);
  }
  std::vector<std::vector<float>> renders;  // straight, swung
  std::vector<std::vector<std::pair<SampleTime, SampleTime>>> bodies;
  for (const bool swung : {false, true}) {
    Rig rig(64);
    rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
    auto img = swung ? buildWarped(rig, {{1, clips}}, {s}, sw) : rig.build({{1, clips}}, {s});
    std::vector<std::pair<SampleTime, SampleTime>> b;
    for (const e::AudioSequenceImage::Clip& c : img->clips(0)) {
      CHECK(!c.warped);  // Off never reads a warp at RT: the plain law from a moved start
      b.emplace_back(c.bodyStart, c.bodyEnd);
    }
    bodies.push_back(std::move(b));
    REQUIRE(rig.tl->publishAudio(std::move(img)).ok());
    rig.play(0);
    renders.push_back(rig.render(static_cast<uint64_t>(rig.map.ticksToSamples(kPpq * 5, kSr))));
  }
  Rig ref(64);
  ref.tempo({{0, 120.0, pq::TempoCurve::Step}});
  int cutShort = 0, whole = 0, movedClips = 0;
  for (size_t k = 0; k < 16; ++k) {
    CAPTURE(k);
    const auto [a0, a1] = bodies[0][k];
    const auto [b0, b1] = bodies[1][k];
    CHECK(b0 == ref.map.ticksToSamples(sw.view().fwd(clips[k].start), kSr));  // it starts at R(16th)
    movedClips += b0 != a0 ? 1 : 0;
    // Lengthened by the groove: its own seconds, whole. Shortened: cut at R(end) with the edge declick.
    CHECK(b1 - b0 <= a1 - a0);
    const bool cut = b1 - b0 < a1 - a0;
    (cut ? cutShort : whole) += 1;
    const SampleTime n = cut ? b1 - b0 - 96 : a1 - a0;  // (2 ms declick at a cut end)
    REQUIRE(n > 1000);
    size_t diff = 0;
    double peak = 0.0;
    for (SampleTime j = 0; j < n; ++j) {
      diff += renders[1][static_cast<size_t>(b0 + j)] != renders[0][static_cast<size_t>(a0 + j)] ? 1u : 0u;
      peak = std::max(peak, static_cast<double>(std::abs(renders[1][static_cast<size_t>(b0 + j)])));
    }
    CHECK(diff == 0);
    CHECK(peak > 0.05);
  }
  CHECK(movedClips == 8);  // the odd 16ths
  CHECK(cutShort == 8);    // (they are squeezed: 2/3 of their written length)
  CHECK(whole == 8);
}

TEST_CASE("GR.13: adjacent clips stay adjacent under a groove (the boundary plays at R(boundary) in both); a crossfade's "
          "window is the same samples in both clips and a split clip's two laws agree over it") {
  Rig rig(64);
  rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
  const Region sw = region(0, kPpq * 8, kPpq, kPpq / 2, kPpq * 2 / 3);
  const Ticks b = kPpq * 2 + kPpq / 2;  // R(b) = 2 2/3 beats
  const SampleTime sb = rig.map.ticksToSamples(sw.view().fwd(b), kSr);
  REQUIRE(sb != rig.map.ticksToSamples(b, kSr));
  for (const pq::dsp::AudioWarp w : {pq::dsp::AudioWarp::RePitch, pq::dsp::AudioWarp::Tones, pq::dsp::AudioWarp::Off}) {
    CAPTURE(static_cast<int>(w));
    // One recording split at b: the right clip's content starts where the left one's ends.
    e::AudioClipDesc l = warped(w, 1, 0, b, 120.0), r = warped(w, 2, b, kPpq * 8 - b, 120.0);
    r.contentStart = b;
    l.speed = r.speed = kSr;
    r.contentStartFrame = rig.map.ticksToSamplesF(b, kSr);
    {
      auto img = buildWarped(rig, {{1, {l, r}}}, {sine64(300000)}, sw);
      const auto cl = img->clips(0);
      CHECK(cl[1].bodyStart == sb);
      if (w == pq::dsp::AudioWarp::Off) CHECK(cl[0].bodyEnd <= sb);  // (lengthened: its own seconds, then a gap)
      else CHECK(cl[0].bodyEnd == sb);
      CHECK(cl[0].playEnd <= cl[1].playStart);
    }
    r.crossfadeIn = kPpq / 4;
    auto img = buildWarped(rig, {{1, {l, r}}}, {sine64(300000)}, sw);
    const auto cl = img->clips(0);
    const Ticks half = r.crossfadeIn / 2;
    CHECK(cl[1].xinStart == rig.map.ticksToSamples(sw.view().fwd(b - half), kSr));
    CHECK(cl[1].xinEnd == rig.map.ticksToSamples(sw.view().fwd(b + half), kSr));
    CHECK(cl[0].xoutStart == cl[1].xinStart);
    CHECK(cl[0].xoutEnd == cl[1].xinEnd);
    CHECK(cl[0].playEnd == cl[1].xinEnd);
    CHECK(cl[1].playStart == cl[1].xinStart);
    if (w != pq::dsp::AudioWarp::Off) {
      CHECK(cl[1].xinLinear);  // one continuous law across the window: equal gain
      for (SampleTime s = cl[1].xinStart; s < cl[1].xinEnd; s += 97)
        CHECK(*img->sourceFrame(cl[0], s) == doctest::Approx(*img->sourceFrame(cl[1], s)).epsilon(1e-12));
    }
  }
}

TEST_CASE("GR.13 / GL.3: a looped Re-Pitch clip with a marker under a groove: every pass's marker plays at R of its own "
          "tick, the rate changes only there and at the groove's divisions; every block size") {
  // A 3-beat cycle: the first 1.5 beats stretched to 2, the rest squeezed into 1. The clip loops 2 beats of content
  // with a marker a quarter beat in: its passes' markers at 0.25, 2.25 and 4.25 beats sit under different parts of R.
  constexpr Ticks P = kPpq * 3, S = kPpq * 3 / 2, D = kPpq * 2;
  const Region rg = region(0, kPpq * 6, P, S, D);
  e::AudioClipDesc rp = marked(pq::dsp::AudioWarp::RePitch, 1, 0, kPpq * 6, {kPpq / 4});
  rp.loop = {true, 0, kPpq * 2};
  // GL.3: R's divisions (every S) are anchors too; none is within S / 8 of a marker.
  const Ticks mk[] = {kPpq / 4, kPpq * 9 / 4, kPpq * 17 / 4};
  const Anchors an(rg, gridAnd(S, kPpq * 6, {mk[0], mk[1], mk[2]}));
  const pq::TimeWarp R = rg.view();
  CHECK(R.fwd(mk[0]) != mk[0]);
  CHECK(R.fwd(mk[1]) - mk[1] != R.fwd(mk[0]) - mk[0]);  // (the passes are moved differently)
  std::vector<std::vector<float>> renders;
  for (const uint32_t block : {64u, 1000u}) {
    CAPTURE(block);
    Rig rig(block);
    rig.tempo({{0, 120.0, pq::TempoCurve::Step}});
    auto img = buildWarped(rig, {{1, {rp}}}, {sine64(400000)}, rg);
    const e::AudioSequenceImage::Clip& a = img->clips(0)[0];
    REQUIRE(a.warped);
    std::vector<double> law;
    double err = 0.0;
    const double span = static_cast<double>(kPpq * 2);
    for (SampleTime s = a.bodyStart; s < a.bodyEnd; ++s) {
      law.push_back(*img->sourceFrame(a, s));
      const double p = std::fmod(an.written(rig.map.samplesToTicks(s, kSr)), span);
      if (p > 1e-6 && span - p > 1e-6) err = std::max(err, std::abs(law.back() - p * rp.framesPerTick));  // (not on a wrap)
    }
    CHECK(err < 1e-6);
    // Rate changes: at the three marker occurrences and the divisions (and the law's jumps at the two loop wraps).
    std::vector<SampleTime> allowed;
    for (const Ticks m : mk) {
      const SampleTime s = rig.map.ticksToSamples(R.fwd(m), kSr);
      CHECK(std::abs(law[static_cast<size_t>(s)] - static_cast<double>(kPpq / 4) * rp.framesPerTick) < 2.0);  // the marker's frame
    }
    for (const double y : an.y) allowed.push_back(rig.map.ticksToSamples(static_cast<Ticks>(y), kSr));
    const SampleTime w1 = static_cast<SampleTime>(std::ceil(rig.map.ticksToSamplesF(static_cast<Ticks>(an.played(span)), kSr)));
    const SampleTime w2 = static_cast<SampleTime>(std::ceil(rig.map.ticksToSamplesF(static_cast<Ticks>(an.played(2.0 * span)), kSr)));
    allowed.push_back(w1);
    allowed.push_back(w2);
    for (const SampleTime s : rateChanges(law, a.bodyStart)) {
      bool ok = false;
      for (const SampleTime k : allowed) ok = ok || std::abs(s - k) <= 2;
      CHECK_MESSAGE(ok, "rate change at sample ", s);
    }
    REQUIRE(rig.tl->publishAudio(std::move(img)).ok());
    rig.play(0);
    std::vector<float> out = rig.render(static_cast<uint64_t>(rig.map.ticksToSamples(kPpq * 7, kSr)));
    // Each pass sounds its law (away from the wraps' declicks, which ramp the sine's amplitude).
    int windows = 0;
    double worst = 0.0;
    for (const auto& [from, to] : {std::pair<SampleTime, SampleTime>{512, w1 - 512}, {w1 + 512, w2 - 512}, {w2 + 512, static_cast<SampleTime>(law.size()) - 512}}) {
      int n = 0;
      worst = std::max(worst, worstPhase(out, law, 0, from, to, &n));
      windows += n;
    }
    MESSAGE("looped Re-Pitch under a groove: worst source position error ", worst, " frames over ", windows, " windows");
    CHECK(windows > 50);
    CHECK(worst < 0.01);
    renders.push_back(std::move(out));
  }
  CHECK(diffCount(renders[0], renders[1]) == 0);
}

TEST_CASE("GR.13 / GL.3: every mode under a groove renders bit-identically across blocks; a groove outside the clips or "
          "at identity changes no bit") {
  const e::ClipSample s = makeSample(400000, 2, busy);
  const std::vector<e::AudioClipDesc> all = everyMode();
  // A cycle that is not a whole beat: clip edges and markers fall inside it (every clip has a moved anchor).
  constexpr Ticks P = kPpq * 7 / 8;
  const Region sw = region(0, kEveryModeEnd + kPpq, P, P / 2, P * 2 / 3);
  // GL.3: a straight groove (amount 0: the identity) over the clips. (GR.13's "swung whole beats under clips whose
  // edges sit on beats change nothing" is gone: the divisions inside a clip are its anchors now.)
  const Region straight = region(0, kEveryModeEnd + kPpq, kPpq, kPpq / 2, kPpq * 2 / 3, 0.0);
  const Region far = region(kEveryModeEnd + 4 * kPpq, kEveryModeEnd + 8 * kPpq, kPpq, kPpq / 2, kPpq * 2 / 3);
  auto renderWith = [&](uint32_t block, const Region* r, const std::vector<e::AudioClipDesc>& clips) {
    Rig rig(block);
    rig.tempo({{0, 100.0, pq::TempoCurve::Linear}, {kEveryModeEnd, 150.0, pq::TempoCurve::Step}});
    auto img = r != nullptr ? buildWarped(rig, {{1, clips}}, {s}, *r) : rig.build({{1, clips}}, {s});
    for (const e::AudioSequenceImage::Clip& c : img->clips(0)) CHECK(c.warped == (r == &sw));
    REQUIRE(rig.tl->publishAudio(std::move(img)).ok());
    rig.play(0);
    std::vector<float> r2;
    std::vector<float> l = rig.render(static_cast<uint64_t>(rig.map.ticksToSamples(kEveryModeEnd, kSr)), 0, 0, &r2);
    l.insert(l.end(), r2.begin(), r2.end());
    return l;
  };
  const std::vector<float> plain = renderWith(64, nullptr, all);
  CHECK(diffCount(plain, renderWith(64, &far, all)) == 0);
  CHECK(diffCount(plain, renderWith(64, &straight, all)) == 0);
  const std::vector<float> w64 = renderWith(64, &sw, all), w1000 = renderWith(1000, &sw, all);
  CHECK(diffCount(w64, w1000) == 0);
  CHECK(diffCount(w64, plain) > 0);
  double peak = 0.0;
  for (float v : w64) peak = std::max(peak, static_cast<double>(std::abs(v)));
  CHECK(peak > 0.2);
}

TEST_CASE("rt: every warp mode under a groove (and swaps between grooves) allocates nothing") {
  REQUIRE(pq::alloc_trap::installed());
  Rig rig(64);
  rig.tempo({{0, 120.0, pq::TempoCurve::Linear}, {kPpq * 10, 90.0, pq::TempoCurve::Step}});
  const e::ClipSample res = makeSample(400000, 2, busy);
  std::vector<e::AudioClipDesc> a = everyMode();
  e::AudioClipDesc off;
  off.id = 50;
  off.warp = pq::dsp::AudioWarp::Off;
  off.start = kPpq * 23;
  off.length = kPpq * 4;
  off.speed = 52000.0;
  a.push_back(off);
  constexpr Ticks P = kPpq * 7 / 8;
  const Region r1 = region(0, kPpq * 30, P, P / 2, P * 2 / 3);
  const Region r2 = region(0, kPpq * 30, P, P / 2, P * 2 / 3, 0.5);
  auto img1 = buildWarped(rig, {{1, a}}, {res}, r1);
  for (const e::AudioSequenceImage::Clip& c : img1->clips(0)) CHECK(c.warped == (c.warp != pq::dsp::AudioWarp::Off));
  auto img2 = buildWarped(rig, {{1, a}}, {res}, r2);  // another groove: the voices are handed over
  for (auto& c : a) c.gain = 0.7f;
  auto img3 = buildWarped(rig, {{1, a}}, {res}, r2);  // the same groove: kept
  rig.play(0);
  REQUIRE(rig.tl->publishAudio(std::move(img1)).ok());
  (void)rig.render(64);
  uint64_t violations = 0;
  for (int round = 0; round < 3; ++round) {
    violations += pq::alloc_trap::countRtViolations([&] {
      for (int k = 0; k < 3000; ++k) {
        rig.tl->process(rig.time, 64);
        rig.time += 64;
      }
    });
    if (round == 0) REQUIRE(rig.tl->publishAudio(std::move(img2)).ok());
    if (round == 1) REQUIRE(rig.tl->publishAudio(std::move(img3)).ok());
  }
  CHECK(violations == 0);
  const e::ClipPlayerStats& st = rig.tl->clipPlayer().stats();
  CHECK(st.grains > 0);
  CHECK(st.slicePasses > 0);
}
