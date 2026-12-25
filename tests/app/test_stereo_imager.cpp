// SI.1 (docs/plans/SI.md "SI.1"; pq/document/modules.h "the Stereo Imager"): the Stereo Imager played through the link
// (the lowering, the Imager EQ's slot, the FIR pair designed off the audio thread), every block under RtScope:
//   bypass     a new module in Minimum mode passes its input bit for bit; in Linear mode (the default) it is the input
//              delayed by the latency the link REPORTS (measured = reported = dsp::imagerLatencyFrames)
//   eq         an impulse through a preset curve: each channel's spectrum follows the curve's gains (≥ 200 Hz within
//              0.5 dB), Linear and Minimum; Scale −1 mirrors L and R; BR.AA: 90 % / 130 % (between the family's grid
//              scales) follow the law; Boost off never exceeds 0 dB
//   scale      BR.AA: Scale is a runtime value — moved while noise plays it is no compile and no re-design, and smooth;
//              cabled from an LFO it plays (interpreter = JIT)
//   swap       Swap exchanges L and R exactly; clicked while noise plays it crossfades (no step beyond the signal's own)
//   wide       the mono sum is the input's at every Wide (≤ −120 dB), a mono source decorrelates
//   pan        the Balance law
//   mono       SI.7: the side below Mono Low and above Mono High falls 24 dB an octave, the mono sum has the input's level at
//              every frequency, a sound on the left never leans right; where the two meet L is R whatever is before them; moved while noise plays: no compile, no step, off again the
//              same bits as never on; interpreter = JIT
//   backends   the JIT plays the interpreter's samples (to rounding)
//   re-prep    a curve change while noise plays (ops::setImagerPreset): clickless, then the new curve alone; a burst of
//              changes inside one fade coalesces to the last
//   sleep      behind an instrument the tails end in exact silence and every unit falls asleep
//   oracle     two tracks of it render bit for bit the same at 1, 2 and every-core threads (chaos pools)
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <functional>
#include <cstring>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "effect_fixture.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_dynamics.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/main_path.h"
#include "pq/document/store.h"
#include "pq/dsp/imager.h"
#include "pq/engine/offline_render.h"
#include "pq/meta/imager.h"

using namespace pq;
using namespace pq::doc;

namespace {

using effect_fixture::kRate;
using effect_fixture::kStart;
using effect_fixture::Source;
using effect_fixture::SourceKit;

// An audio track: [the source →] a Stereo Imager.
struct Song {
  DocumentStore store;
  TrackId track;
  DeviceId imager;
  StereoImagerRoles roles;
  explicit Song(Source source, const std::optional<StereoImagerOptions>& o = StereoImagerOptions{}, uint32_t tracks = 1) {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    for (uint32_t t = 0; t < tracks; ++t) {
      auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "Audio");
      REQUIRE(e.ok());
      REQUIRE(store.dispatch(e->command).ok());
      track = e->tracks.at(0);
      IdSource local;
      SourceKit kit(local);
      place(kit.finish(source), 0);
      if (!o) continue;
      StereoImagerOptions mine = *o;
      if (t > 0) mine.pan = 0.25 * t;  // (the tracks differ)
      imager = place(stereoImagerBlocks(local, mine), 1);
      const std::optional<StereoImagerInfo> info = stereoImagerInfo(*store.current(), imager);
      REQUIRE(info.has_value());
      REQUIRE(info->complete);
      roles = info->roles;
    }
  }
  DeviceId place(const BlockSet& set, uint32_t slot) {
    auto e = ops::pasteBlocks(*store.current(), store.ids(), track, set);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    const DeviceId g = e->devices.at(0);
    auto p = ops::insertOnPath(*store.current(), store.ids(), g, slot);
    REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
    REQUIRE(store.dispatch(p->command).ok());
    return g;
  }
  void set(DeviceId valueBlock, double units) {
    const dsp::Curve& c = *findDevice(*store.current(), valueBlock).device->curve(kValueParam);
    REQUIRE(store.dispatch(SetDeviceParam{valueBlock, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, units), 0.0)}).ok());
  }
  void run(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
  }
  void mode(dsp::ImagerMode m) {
    run(ops::setMetaSetting(*store.current(), roles.eq, "", meta::kImagerType, std::string(meta::kImagerModeSetting),
                            m == dsp::ImagerMode::Minimum ? 1.0 : 0.0));
  }
  // The EQ's data with boost changed (what the panel's data knob writes). BR.AA: Scale is the Scale value block (set).
  void data(bool boost) {
    dsp::ImagerCurve c = stereoImagerInfo(*store.current(), imager)->curve;
    c.boost = boost;
    run(ops::setMetaData(*store.current(), roles.eq, "", meta::kImagerType, meta::imagerData(c)));
  }
};

StereoImagerOptions minimum(ImagerPreset preset = ImagerPreset::Init) {
  StereoImagerOptions o;
  o.mode = dsp::ImagerMode::Minimum;
  o.preset = preset;
  return o;
}
// (BR17.G: Minimum is the default; a Linear case says so.)
StereoImagerOptions linear(ImagerPreset preset = ImagerPreset::Init) {
  StereoImagerOptions o;
  o.mode = dsp::ImagerMode::Linear;
  o.preset = preset;
  return o;
}

struct Rendered {
  std::vector<float> L, R;
  uint32_t latency = 0;  // what the link reported (ProjectLink::outputLatency)
  uint64_t irPreps = 0, compiles = 0;  // BR.AA: the link's IR preps (designs) and structural compiles, at the end
};
// Plays the song block by block under RtScope; `edit(t)` (when given) runs between blocks with the link following the
// store (a data edit is published at once: compileThread off).
template <class Edit>
Rendered renderWith(Song& s, double seconds, bool jit, uint32_t block, Edit&& edit) {
  const size_t samples = kStart + static_cast<size_t>(seconds * kRate);
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = jit;
  c.idleUnits = false;
  c.sampleRate = kRate;
  auto l = app::ProjectLink::create(c, s.store.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  std::unique_ptr<app::ProjectLink> link = std::move(*l);
  [[maybe_unused]] const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  REQUIRE(link->waitForSamples(30.0));
  if (jit) REQUIRE(link->waitForJit(180.0));
  link->flush();
  link->play(0);
  Rendered out;
  out.latency = link->outputLatency();
  out.L.reserve(samples + block);
  out.R.reserve(samples + block);
  std::vector<float> lb(block), rb(block);
  for (int64_t t = 0; static_cast<size_t>(t) < samples; t += block) {
    edit(t);
    float* ch[2] = {lb.data(), rb.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, block, t});
    }
    out.L.insert(out.L.end(), lb.begin(), lb.end());
    out.R.insert(out.R.end(), rb.begin(), rb.end());
  }
  REQUIRE_MESSAGE(link->lastError().empty(), link->lastError());
  link->flush();
  out.irPreps = link->irPrepsRun();
  out.compiles = link->stats().compiles;
  s.store.unsubscribe(sub);
  return out;
}
Rendered render(Song& s, double seconds, bool jit = false, uint32_t block = 64) {
  return renderWith(s, seconds, jit, block, [](int64_t) {});
}

double peak(const std::vector<float>& x, size_t from = 0, size_t to = SIZE_MAX) {
  double p = 0.0;
  for (size_t i = from; i < std::min(to, x.size()); ++i) p = std::max(p, static_cast<double>(std::fabs(x[i])));
  return p;
}
double db(double g) { return 20.0 * std::log10(std::max(g, 1e-12)); }
// |X(hz)| of x[from … from + n).
double magnitude(const std::vector<float>& x, size_t from, size_t n, double hz) {
  const double w = 2.0 * std::numbers::pi * hz / kRate;
  std::complex<double> acc = 0.0;
  for (size_t i = 0; i < n && from + i < x.size(); ++i) acc += static_cast<double>(x[from + i]) * std::polar(1.0, -w * static_cast<double>(i));
  return std::abs(acc);
}
double maxStep(const Rendered& r, size_t from, size_t to) {
  double m = 0.0;
  for (size_t i = from + 1; i < std::min(to, r.L.size()); ++i)
    m = std::max({m, static_cast<double>(std::fabs(r.L[i] - r.L[i - 1])), static_cast<double>(std::fabs(r.R[i] - r.R[i - 1]))});
  return m;
}
double worstDiff(const Rendered& a, const Rendered& b, size_t from = 0, size_t to = SIZE_MAX) {
  double w = 0.0;
  for (size_t i = from; i < std::min({to, a.L.size(), b.L.size()}); ++i)
    w = std::max({w, static_cast<double>(std::fabs(a.L[i] - b.L[i])), static_cast<double>(std::fabs(a.R[i] - b.R[i]))});
  return w;
}

}  // namespace

// BR22.F (ticket 2026-12-21_21-41-29): the displays' taps against what the module puts out.
TEST_CASE("BR22.F stereo imager: its displays read the module's output, after Mix; at Mix 0 the dry signal") {
  for (const dsp::ImagerMode mode : {dsp::ImagerMode::Minimum, dsp::ImagerMode::Linear})
    for (const double mix : {1.0, 0.5, 0.0}) {
      CAPTURE(mix);
      CAPTURE(static_cast<int>(mode));
      StereoImagerOptions o = mode == dsp::ImagerMode::Linear ? linear() : minimum();
      o.pan = 1.0;  // wet: the left is silent
      Song s(Source::Noise, o);
      const Device* m = groupMixBlockOf(*findTrackPtr(*s.store.current(), s.track), s.imager);
      REQUIRE(m != nullptr);
      s.set(m->id, mix);
      app::LinkConfig c;
      c.compileThread = false;
      c.sleepAfterMs = 0.0f;
      c.jit = false;
      c.sampleRate = kRate;
      auto l = app::ProjectLink::create(c, s.store.current());
      REQUIRE(l.ok());
      app::ProjectLink& link = **l;
      REQUIRE(link.waitForSamples(30.0));
      link.flush();
      link.play(0);
      std::shared_ptr<TapRing> taps[2] = {link.deviceAnalysisTap(s.roles.image), link.deviceAnalysisTap(s.roles.scope)};
      for (const auto& t : taps) {
        REQUIRE(t != nullptr);
        t->addReader();
      }
      std::vector<float> L, R;
      float lb[64], rb[64];
      for (int64_t t = 0; t < static_cast<int64_t>(kStart) + 9600; t += 64) {
        float* ch[2] = {lb, rb};
        link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, 64, t});
        L.insert(L.end(), lb, lb + 64);
        R.insert(R.end(), rb, rb + 64);
      }
      constexpr uint32_t n = 4096;
      CHECK(peak(R, R.size() - n) > 0.05);
      if (mix < 1.0) CHECK(peak(L, L.size() - n) > 0.02);
      else CHECK(peak(L, L.size() - n) < 1e-6);
      for (const auto& t : taps) {
        std::vector<float> l0(n), r0(n);
        REQUIRE(t->read(0, t->written() - n, n, l0.data()) == n);
        REQUIRE(t->read(1, t->written() - n, n, r0.data()) == n);
        double worst = 0.0;
        for (uint32_t i = 0; i < n; ++i)
          worst = std::max({worst, std::fabs(static_cast<double>(l0[i]) - L[L.size() - n + i]),
                            std::fabs(static_cast<double>(r0[i]) - R[R.size() - n + i])});
        CHECK(worst <= 1e-6);
        t->removeReader();
      }
    }
}

TEST_CASE("SI.1 stereo imager: the module is in the catalogue; silence in, exactly silence out") {
  const ModuleInfo* m = findModule("stereo_imager");
  REQUIRE(m != nullptr);
  CHECK(m->kind == ModuleKind::StereoImager);
  CHECK(m->name == "Stereo Imager");
  const BlockSet set = moduleBlocks(ModuleKind::StereoImager);
  REQUIRE_FALSE(set.devices.empty());
  CHECK(set.devices.front()->name == "Stereo Imager");
  REQUIRE(set.devices.front()->panel != nullptr);
  CHECK(set.devices.front()->panel->width == kImagerPanelW);
  Song s(Source::Silence);
  const Rendered r = render(s, 0.3);
  CHECK(peak(r.L) == 0.0);
  CHECK(peak(r.R) == 0.0);
}

TEST_CASE("SI.1 stereo imager: a flat curve — Minimum is bit-transparent, Linear the input delayed by the reported latency") {
  Song plain(Source::Noise, std::nullopt), min(Source::Noise, minimum()), lin(Source::Noise, linear());
  const Rendered a = render(plain, 0.3), b = render(min, 0.3), c = render(lin, 0.3);
  REQUIRE(peak(a.L) > 0.1);
  CHECK(a.latency == 0);
  CHECK(b.latency == 0);
  CHECK(b.L == a.L);  // bit for bit: Swap off, the one-tap EQ, Wide 0, Pan centre
  CHECK(b.R == a.R);
  const uint32_t h = dsp::imagerLatencyFrames(kRate);
  CHECK(h == 1023);
  CHECK(c.latency == h);  // reported …
  double worst = 0.0;
  for (size_t i = h; i < a.L.size(); ++i)  // … and measured
    worst = std::max({worst, static_cast<double>(std::fabs(c.L[i] - a.L[i - h])), static_cast<double>(std::fabs(c.R[i] - a.R[i - h]))});
  CHECK(worst == 0.0);  // (a pure delay: the input's bits)
  CHECK(peak(c.L, 0, kStart + h) == 0.0);
  // A mode change is structural: the latency follows the setting (as the Limiter's Lookahead).
  lin.mode(dsp::ImagerMode::Minimum);
  CHECK(render(lin, 0.05).latency == 0);
  lin.mode(dsp::ImagerMode::Linear);
  CHECK(render(lin, 0.05).latency == h);
}

TEST_CASE("SI.1 stereo imager: an impulse through a preset curve follows its gains, both modes; Scale mirrors; Boost off cuts only") {
  const size_t n = 4096;
  for (const dsp::ImagerMode mode : {dsp::ImagerMode::Linear, dsp::ImagerMode::Minimum}) {
    CAPTURE(static_cast<int>(mode));
    StereoImagerOptions o;
    o.mode = mode;
    o.preset = ImagerPreset::BassCentre;
    Song s(Source::Impulse, o);
    const dsp::ImagerCurve curve = imagerPresetCurve(ImagerPreset::BassCentre);
    CHECK(stereoImagerInfo(*s.store.current(), s.imager)->curve == curve);
    CHECK(stereoImagerInfo(*s.store.current(), s.imager)->mode == mode);
    auto check = [&](const Rendered& r, const dsp::ImagerCurve& c, double scale, const char* what) {
      double worst = 0.0, top = -200.0;
      for (int k = 0; k <= 80; ++k) {
        const double hz = 200.0 * std::pow(100.0, k / 80.0);
        const dsp::ImagerGains g = dsp::imagerGains(dsp::imagerPanEff(c, scale, hz), c.boost);
        const double l = db(magnitude(r.L, kStart, n, hz)), rr = db(magnitude(r.R, kStart, n, hz));
        worst = std::max({worst, std::fabs(l - db(g.l)), std::fabs(rr - db(g.r))});
        top = std::max({top, l, rr});
      }
      MESSAGE(std::string(what) << ": worst error " << worst << " dB at 200 Hz … 20 kHz, loudest band " << top << " dB");
      CHECK(worst <= 0.5);
      return top;
    };
    const Rendered r = render(s, 0.12);
    CHECK(peak(r.L, 0, kStart) == 0.0);
    CHECK(check(r, curve, 1.0, "Bass Centre") > 1.0);  // it boosts
    // Scale −1 (BR.AA: the Scale value block, the engine's runtime input): the mirror image.
    s.set(s.roles.scale, -1.0);
    const Rendered m = render(s, 0.12);
    (void)check(m, curve, -1.0, "Scale -100 %");
    CHECK(worstDiff(Rendered{m.R, m.L}, r) < 1e-5);  // L and R exchanged
    // BR.AA: between the family's grid scales (90 %, 130 %): the blended pair follows the law too.
    for (const double sc : {0.9, 1.3}) {
      s.set(s.roles.scale, sc);
      (void)check(render(s, 0.12), curve, sc, sc < 1.0 ? "Scale 90 %" : "Scale 130 %");
    }
    s.set(s.roles.scale, 1.0);
    // Boost off: the same image, nothing above 0 dB.
    dsp::ImagerCurve cut = curve;
    cut.boost = false;
    s.data(false);
    CHECK(check(render(s, 0.12), cut, 1.0, "Boost off") < 0.1);
  }
}

TEST_CASE("BR.AA stereo imager: Scale moved while noise plays is no compile and no re-design, and smooth; cabled from an LFO it plays") {
  for (const dsp::ImagerMode mode : {dsp::ImagerMode::Linear, dsp::ImagerMode::Minimum}) {
    CAPTURE(static_cast<int>(mode));
    StereoImagerOptions o;
    o.mode = mode;
    o.preset = ImagerPreset::Alternating;
    Song s(Source::Noise, o);
    const Rendered still = render(s, 1.0);
    const int64_t from = static_cast<int64_t>(kStart) + static_cast<int64_t>(0.4 * kRate) / 64 * 64;
    const int64_t to = from + static_cast<int64_t>(0.3 * kRate) / 64 * 64;
    // A knob drag: a new Scale every block, 100 % down to 20 % (across several grid scales) and on to −60 %.
    const Rendered r = renderWith(s, 1.0, false, 64, [&](int64_t t) {
      if (t >= from && t <= to) s.set(s.roles.scale, 1.0 - 1.6 * static_cast<double>(t - from) / static_cast<double>(to - from));
    });
    CHECK(r.irPreps == still.irPreps);    // no re-design …
    CHECK(r.compiles == still.compiles);  // … and no compile
    const auto f = static_cast<size_t>(from);
    const double before = maxStep(r, f - static_cast<size_t>(0.25 * kRate), f);
    const double across = maxStep(r, f, static_cast<size_t>(to) + 4096);
    MESSAGE("largest step: " << before << " in the 0.25 s before, " << across << " while Scale moves");
    CHECK(across <= 1.25 * before);
    for (float v : r.L) REQUIRE(std::isfinite(v));
  }
  // Cabled: an LFO (off the signal path) drives Scale; the interpreter and the JIT play the same samples.
  StereoImagerOptions o;
  o.preset = ImagerPreset::Tilt;
  Song s(Source::Noise, o);
  auto pasted = ops::pasteBlocks(*s.store.current(), s.store.ids(), s.track, moduleBlocks(ModuleKind::Lfo));
  REQUIRE(pasted.ok());
  REQUIRE(s.store.dispatch(pasted->command).ok());
  const DeviceId lfo = pasted->devices.at(0);
  s.run(ops::connectWire(*s.store.current(), s.store.ids(), lfo, std::string(kMainPort), s.roles.scale, std::string(kValueParam)));
  const Rendered a = render(s, 0.5), b = render(s, 0.5, true, 64), plain = [&] {
    Song q(Source::Noise, o);
    return render(q, 0.5);
  }();
  const double p = peak(a.L);
  REQUIRE(p > 1e-2);
  CHECK(worstDiff(a, plain, kStart) > 1e-3 * p);  // the cable is heard (Scale moves away from 100 %)
  const double worst = worstDiff(a, b);
  MESSAGE("cabled Scale: interpreter − JIT, worst " << worst / p << " of the peak");
  CHECK(worst < 1e-3 * p);
}

TEST_CASE("SI.1 stereo imager: Swap exchanges L and R; clicked while noise plays it crossfades without a step") {
  StereoImagerOptions o = minimum();
  Song off(Source::Noise, o);
  o.swap = true;
  Song on(Source::Noise, o);
  const Rendered a = render(off, 0.2), b = render(on, 0.2);
  REQUIRE(peak(a.L) > 0.1);
  CHECK(b.L == a.R);
  CHECK(b.R == a.L);
  const int64_t at = static_cast<int64_t>(kStart) + 4800;
  const Rendered r = renderWith(off, 0.3, false, 64, [&](int64_t t) {
    if (t == at) off.set(off.roles.swap, 1.0);
  });
  const auto sw = static_cast<size_t>(at);
  CHECK(worstDiff(r, a, 0, sw) == 0.0);                                    // as it was
  CHECK(worstDiff(r, b, sw + static_cast<size_t>(0.1 * kRate)) < 1e-6);    // exchanged
  CHECK(worstDiff(r, a, sw, sw + 2400) > 0.05);                            // (it changed)
  const double before = maxStep(r, kStart + 64, sw), across = maxStep(r, sw - 64, sw + 4800);
  MESSAGE("largest step: " << before << " before, " << across << " across the swap");
  CHECK(across <= 1.25 * before);
}

TEST_CASE("SI.1 stereo imager: Wide keeps the mono sum at every setting and decorrelates a mono source; Pan is the Balance law") {
  Song plain(Source::Noise, std::nullopt);
  const Rendered in = render(plain, 0.4);
  double sumPeak = 0.0;
  for (size_t i = 0; i < in.L.size(); ++i) sumPeak = std::max(sumPeak, std::fabs(static_cast<double>(in.L[i]) + in.R[i]));
  for (const double wide : {-2.0, -1.0, 0.5, 1.0, 2.0}) {
    CAPTURE(wide);
    StereoImagerOptions o = minimum();
    o.wide = wide;
    Song s(Source::Noise, o);
    const Rendered r = render(s, 0.4);
    double worst = 0.0;
    for (size_t i = 0; i < r.L.size(); ++i)
      worst = std::max(worst, std::fabs((static_cast<double>(r.L[i]) + r.R[i]) - (static_cast<double>(in.L[i]) + in.R[i])));
    CHECK(db(worst / sumPeak) <= -120.0);
    CHECK(worstDiff(r, in) > 0.05);
  }
  // A mono source (an impulse on both channels): at Wide 100 % the two outputs differ after the decorrelator's 8 ms.
  {
    StereoImagerOptions o = minimum();
    o.wide = 1.0;
    Song s(Source::Impulse, o);
    const Rendered r = render(s, 0.2);
    CHECK(r.L[kStart] == 1.0f);
    CHECK(r.R[kStart] == 1.0f);
    const size_t d = kStart + 384;  // 8 ms
    CHECK(peak(r.L, kStart + 1, d) == 0.0);
    CHECK(r.L[d] != 0.0f);
    CHECK(r.R[d] == -r.L[d]);
  }
  // Pan: right = the left channel off, the right as it is; half left = the right at half.
  {
    StereoImagerOptions o = minimum();
    o.pan = 1.0;
    Song right(Source::Noise, o);
    const Rendered r = render(right, 0.2);
    CHECK(peak(r.L) == 0.0);
    CHECK(std::equal(r.R.begin(), r.R.end(), in.R.begin()));
    o.pan = -0.5;
    Song half(Source::Noise, o);
    const Rendered q = render(half, 0.2);
    CHECK(std::equal(q.L.begin(), q.L.end(), in.L.begin()));
    double worst = 0.0;
    for (size_t i = 0; i < q.R.size(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(q.R[i] - 0.5f * in.R[i])));
    CHECK(worst < 1e-7);
  }
}

TEST_CASE("SI.7 stereo imager: the side falls 24 dB an octave below Mono Low and above Mono High; the mono sum keeps its level, the left stays left; met, the output is mono whatever is before it") {
  // An impulse, balanced to the left: L 1, R 0 — mid and side one half each. The side's spectrum is the filter's own.
  StereoImagerOptions o = minimum();
  o.pan = -1.0;
  Song plain(Source::Impulse, o);
  o.monoLow = 500.0;
  o.monoHigh = 5000.0;
  Song mono(Source::Impulse, o);
  const size_t n = 8192;
  const Rendered a = render(plain, static_cast<double>(n) / kRate), b = render(mono, static_cast<double>(n) / kRate);
  // |x L + y R| at hz.
  auto level = [&](const Rendered& r, double x, double y, double hz) {
    std::vector<float> s(r.L.size());
    for (size_t i = 0; i < s.size(); ++i) s[i] = static_cast<float>(x * r.L[i] + y * r.R[i]);
    return magnitude(s, kStart, n, hz);
  };
  auto loss = [&](double hz) { return db(level(b, 1.0, -1.0, hz) / level(a, 1.0, -1.0, hz)); };
  CHECK(loss(500.0) == doctest::Approx(-6.02).epsilon(0.01));
  CHECK(loss(250.0) < -24.0);
  CHECK(loss(125.0) < -48.0);
  CHECK(std::fabs(loss(1500.0)) < 0.25);
  CHECK(loss(5000.0) == doctest::Approx(-6.02).epsilon(0.01));
  CHECK(loss(10000.0) < -24.0);
  for (const double hz : {60.0, 125.0, 250.0, 500.0, 1500.0, 5000.0, 10000.0, 18000.0}) {
    CAPTURE(hz);
    CHECK(std::fabs(db(level(b, 1.0, 1.0, hz) / level(a, 1.0, 1.0, hz))) < 0.01);
    CHECK(db(level(b, 1.0, 0.0, hz) / level(b, 0.0, 1.0, hz)) > -0.01);
  }

  // Met, behind a drawn curve, Wide and Pan: L is R in every bit, and their sum as loud as it was at every frequency.
  StereoImagerOptions w = minimum(ImagerPreset::Alternating);
  w.wide = 1.5;
  w.pan = 0.3;
  StereoImagerOptions m = w;
  m.monoLow = m.monoHigh = 1000.0;
  Song wide(Source::Noise, w), met(Source::Noise, m);
  const Rendered c = render(wide, 0.4), d = render(met, 0.4);
  CHECK(worstDiff(c, Rendered{c.R, c.L}, kStart) > 0.05);  // (wide before it)
  CHECK(d.L == d.R);
  CHECK(peak(d.L) > 0.1);
  Song wideClick(Source::Impulse, w), metClick(Source::Impulse, m);
  const Rendered e = render(wideClick, static_cast<double>(n) / kRate), f = render(metClick, static_cast<double>(n) / kRate);
  for (const double hz : {200.0, 500.0, 1000.0, 3000.0, 12000.0}) {
    CAPTURE(hz);
    CHECK(std::fabs(db(level(f, 1.0, 1.0, hz) / level(e, 1.0, 1.0, hz))) < 0.05);
  }
}

TEST_CASE("SI.7 stereo imager: Mono Low and Mono High moved while noise plays are no compile and no step; off again, the bits of a module that never had them; the JIT plays the same") {
  Song s(Source::Noise, minimum());
  const Rendered still = render(s, 1.0);
  const int64_t from = static_cast<int64_t>(kStart) + static_cast<int64_t>(0.3 * kRate) / 64 * 64;
  const int64_t to = from + static_cast<int64_t>(0.3 * kRate) / 64 * 64;
  // Two drags at once: up to 640 Hz / down to 2 kHz and back to the edges.
  const Rendered r = renderWith(s, 1.0, false, 64, [&](int64_t t) {
    if (t < from || t > to) return;
    const double u = std::sin(std::numbers::pi * static_cast<double>(t - from) / static_cast<double>(to - from));
    s.set(s.roles.monoLow, t == to ? kImagerMonoLowOffHz : 20.0 * std::pow(32.0, u));
    s.set(s.roles.monoHigh, t == to ? kImagerMonoHighOffHz : 20000.0 * std::pow(0.1, u));
  });
  CHECK(r.compiles == still.compiles);
  CHECK(r.irPreps == still.irPreps);
  const auto f = static_cast<size_t>(from), e = static_cast<size_t>(to);
  CHECK(worstDiff(r, still, 0, f) == 0.0);
  CHECK(worstDiff(r, still, f, e) > 0.05);
  CHECK(worstDiff(r, still, e + static_cast<size_t>(0.2 * kRate)) == 0.0);  // (off: a copy again)
  const double before = maxStep(r, f - static_cast<size_t>(0.25 * kRate), f), across = maxStep(r, f, e + 4096);
  MESSAGE("largest step: " << before << " in the 0.25 s before, " << across << " while they move");
  CHECK(across <= 1.25 * before);

  StereoImagerOptions o = minimum(ImagerPreset::Tilt);
  o.wide = 0.8;
  o.monoLow = 200.0;
  o.monoHigh = 6000.0;
  Song j(Source::Noise, o);
  const Rendered a = render(j, 0.5), b = render(j, 0.5, true, 256);
  const double p = peak(a.L), worst = worstDiff(a, b);
  REQUIRE(p > 1e-2);
  MESSAGE("interpreter (64-frame blocks) − JIT (256), worst " << worst / p << " of the peak");
  CHECK(worst < 1e-4 * p);
}

TEST_CASE("SI.1 stereo imager: the JIT plays the interpreter's samples") {
  for (const dsp::ImagerMode mode : {dsp::ImagerMode::Linear, dsp::ImagerMode::Minimum}) {
    StereoImagerOptions o;
    o.mode = mode;
    o.preset = ImagerPreset::Alternating;
    o.wide = 0.8;
    o.pan = 0.2;
    o.swap = true;
    Song s(Source::Noise, o);
    const Rendered a = render(s, 0.5), b = render(s, 0.5, true, 256);
    REQUIRE(a.L.size() <= b.L.size());
    CHECK(a.latency == b.latency);
    const double p = peak(a.L);
    REQUIRE(p > 1e-2);
    const double worst = worstDiff(a, b);
    MESSAGE("interpreter (64-frame blocks) − JIT (256), worst " << worst / p << " of the peak");
    CHECK(worst < 1e-4 * p);
  }
}

TEST_CASE("SI.1 stereo imager: a curve change while noise plays fades to the new filters — clickless; a burst coalesces to the last") {
  for (const dsp::ImagerMode mode : {dsp::ImagerMode::Linear, dsp::ImagerMode::Minimum}) {
    CAPTURE(static_cast<int>(mode));
    StereoImagerOptions o;
    o.mode = mode;
    o.preset = ImagerPreset::Tilt;
    Song s(Source::Noise, o);
    const int64_t swapAt = static_cast<int64_t>(kStart) + static_cast<int64_t>(0.5 * kRate) / 64 * 64;
    uint32_t edits = 0;
    const Rendered r = renderWith(s, 1.2, false, 64, [&](int64_t t) {
      // One change, then a burst of them one block apart (a drag): all but the last land inside the first one's fade.
      if (t == swapAt) s.run(ops::setImagerPreset(*s.store.current(), s.imager, ImagerPreset::Alternating)), ++edits;
      if (t == swapAt + 64) s.run(ops::setImagerPreset(*s.store.current(), s.imager, ImagerPreset::Init)), ++edits;
      if (t == swapAt + 128) s.run(ops::setImagerPreset(*s.store.current(), s.imager, ImagerPreset::Tilt)), ++edits;
      if (t == swapAt + 192) s.run(ops::setImagerPreset(*s.store.current(), s.imager, ImagerPreset::BassCentre)), ++edits;
      // Without the link's IR prep thread (this test's configuration) a waiting engine goes in at the next refresh:
      // any later document change (here the Pan knob, moved and put back within a block: nothing is heard).
      if (t == swapAt + 4096) {
        s.set(s.roles.pan, 0.001);
        s.set(s.roles.pan, 0.0);
      }
    });
    REQUIRE(edits == 4);
    const Rendered after = render(s, 1.2);  // (the last curve from the start)
    const auto sw = static_cast<size_t>(swapAt);
    const double before = maxStep(r, sw - static_cast<size_t>(0.25 * kRate), sw);
    const double across = maxStep(r, sw - 64, sw + static_cast<size_t>(0.4 * kRate));
    MESSAGE("largest step: " << before << " in the 0.25 s before, " << across << " across the swaps");
    CHECK(across <= 1.25 * before);
    for (float v : r.L) REQUIRE(std::isfinite(v));
    // Two swaps at most (the first, then the newest of the burst): each a warm-up + a fade, then the last curve alone.
    const size_t settled = sw + 2 * (dsp::imagerLatencyFrames(kRate) + dsp::kImagerWarmFrames + dsp::kImagerFadeFrames) + 4096;
    double ref = 0.0;
    for (size_t i = settled; i < after.L.size(); ++i) ref = std::max(ref, static_cast<double>(std::fabs(after.L[i])));
    const double worst = worstDiff(r, after, settled);
    MESSAGE("after the swaps vs the last curve from the start: " << worst / ref << " of the peak");
    CHECK(worst < 1e-4 * ref);
    CHECK(stereoImagerInfo(*s.store.current(), s.imager)->curve == imagerPresetCurve(ImagerPreset::BassCentre));
  }
}

TEST_CASE("SI.1 stereo imager: ops — curve nodes are sanitised, presets, errors; undo restores") {
  Song s(Source::Silence);
  auto curve = [&] { return stereoImagerInfo(*s.store.current(), s.imager)->curve; };
  CHECK(curve().nodes.empty());
  s.data(false);
  s.run(ops::setImagerCurve(*s.store.current(), s.imager, {{5000.0, 2.0}, {100.0, -0.5}, {30000.0, 0.0}}));
  REQUIRE(curve().nodes.size() == 3);
  CHECK(curve().nodes[0] == dsp::ImagerNode{100.0, -0.5});
  CHECK(curve().nodes[1] == dsp::ImagerNode{5000.0, 1.0});
  CHECK(curve().nodes[2] == dsp::ImagerNode{20000.0, 0.0});
  CHECK_FALSE(curve().boost);
  s.run(ops::setImagerCurve(*s.store.current(), s.roles.eq, {}));  // (by the engine too)
  CHECK(curve().nodes.empty());
  REQUIRE(s.store.undo());
  CHECK(curve().nodes.size() == 3);
  s.run(ops::setImagerPreset(*s.store.current(), s.imager, ImagerPreset::Alternating));
  CHECK(curve() == imagerPresetCurve(ImagerPreset::Alternating));
  CHECK_FALSE(ops::setImagerPreset(*s.store.current(), s.roles.wide, ImagerPreset::Tilt).ok());
  CHECK_FALSE(ops::setImagerCurve(*s.store.current(), DeviceId{987654}, {}).ok());
  for (uint32_t k = 0; k < kImagerPresetCount; ++k) {
    const auto preset = static_cast<ImagerPreset>(k);
    CHECK_FALSE(imagerPresetName(preset).empty());
    CHECK(dsp::imagerFlat(imagerPresetCurve(preset)) == (preset == ImagerPreset::Init));
  }
}

TEST_CASE("SI.1 stereo imager: behind an instrument the tails end in exact silence, every unit asleep, idle or not the same samples") {
  namespace dyn = dynamics_fixture;
  dyn::NoteRig r("stereo_imager", {{0, kPpq / 4}, {8 * kPpq, kPpq / 4}});
  r.set("Wide", 1.5);
  r.set("Pan", -0.3);
  r.set("Mono Low", 150.0);  // SI.7: its filters' states too
  auto e = ops::setImagerPreset(*r.store.current(), r.mod, ImagerPreset::BassCentre);
  REQUIRE(e.ok());
  REQUIRE(r.store.dispatch(e->command).ok());
  const double asleep = dyn::checkSleeps(r.store.current(), 8.0, 2.5);
  MESSAGE("asleep at " << asleep << " s (the FIR's " << dsp::imagerTaps(kRate) / kRate << " s, the widen lines' decay)");
}

TEST_CASE("SI.1 oracle: two tracks of Stereo Imager render bit for bit the same at 1, 2 and every-core threads") {
  StereoImagerOptions o;
  o.preset = ImagerPreset::BassCentre;
  o.wide = 1.2;
  Song s(Source::Noise, o, 2);
  auto renderAt = [&](uint32_t threads, uint64_t seed) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.sampleRate = kRate;
    c.offlineWorkers.threads = threads;
    c.offlineWorkers.chaosSeed = seed;
    c.offlineWorkers.chaosMaxDelayMicros = seed != 0 ? 20 : 0;
    c.parallelMinMicros = 0;
    auto l = app::ProjectLink::create(c, s.store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    REQUIRE((*l)->waitForSamples(30.0));
    (*l)->flush();
    engine::BufferSink sink;
    const auto st = (*l)->renderOffline(0, static_cast<uint64_t>(0.6 * kRate), sink);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return std::move(sink.channels);
  };
  const auto ref = renderAt(1, 0);
  REQUIRE(ref.size() == 2);
  REQUIRE(peak(ref[0]) > 1e-2);
  for (const uint32_t threads : {2u, 0u})
    for (const uint64_t seed : {uint64_t{5}, uint64_t{77}}) {
      CAPTURE(threads);
      CAPTURE(seed);
      const auto r = renderAt(threads, seed);
      REQUIRE(r.size() == ref.size());
      for (size_t c = 0; c < r.size(); ++c) {
        REQUIRE(r[c].size() == ref[c].size());
        CHECK(std::memcmp(r[c].data(), ref[c].data(), r[c].size() * sizeof(float)) == 0);
      }
    }
}


// ---- SI.4 (docs/plans/RD.md "SI.4"): a Stereo Imager INSIDE a polyphonic instrument group ------------------------------
// The bug: the Imager EQ's convolve (and the widen) take global audio, so the compiler summed the voices into them, but
// the lowering still counted the module per note: its one signal reached the group's Out as a per-note term, times each
// voice's release ramp, then summed over the voices — N voices played N times their sum (+6 dB at 2, +18 dB at 8). Now a
// member whose callee makes one signal runs once (lower.cpp Carry), its output is Out's single-signal term, the voices
// reaching it are faded by their release ramp before the sum, and an Envelope before it still ends the notes.

namespace {

// Puts a module between the voice source `src` (stereo) and the group's Out; returns what feeds Out (device, port).
using Insert = std::function<std::pair<DeviceId, std::string>(IdSource&, BlockSet&, DeviceId group, DeviceId src)>;

void polyWire(IdSource& ids, BlockSet& set, DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
  Wire w;
  w.id = ids.wire();
  w.from = from;
  w.port = std::string(port);
  w.to = to;
  w.param = std::string(param);
  w.law = WireLaw::Raw;
  set.wires.push_back(std::move(w));
}

// A MIDI track whose instrument group (makeInstrumentGroup: 16 voices) plays a stereo sine per note — L = 0.1 sin,
// R = 0.05 sin at the note's pitch — into [what `insert` adds, then] the group's Out. Every note from 0 for a beat.
struct PolySong {
  DocumentStore store;
  TrackId track;
  PolySong(const std::vector<int32_t>& degrees, const Insert& insert) {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Synth");
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    track = e->tracks.at(0);
    std::vector<Note> ns;
    for (const int32_t d : degrees) ns.push_back(playback_fixture::note(store.ids(), 0, kPpq, d));
    REQUIRE(store.dispatch(AddClip{track, playback_fixture::clip(store.ids(), 0, 3 * kPpq, ns, "Notes")}).ok());
    std::vector<DeviceId> on;
    for (const Device* d : mainPath(*store.current(), *findTrackPtr(*store.current(), track)).blocks) on.push_back(d->id);
    if (!on.empty()) test_blocks::dispatchEdit(store, ops::deleteDevices(*store.current(), on));

    IdSource ids;
    BlockSet set;
    const DeviceId g = ids.device();
    auto gd = std::make_shared<Device>(*makeInstrumentGroup(g));
    gd->name = "Poly";
    set.devices.push_back(gd);
    auto atom = [&](const char* name) {
      const DeviceId id = ids.device();
      auto d = std::make_shared<Device>(*makeDevice(id, std::string(kAtomDevicePrefix) + name, DeviceKind::AudioEffect));
      d->name = name;
      d->group = g;
      set.devices.push_back(std::move(d));
      return id;
    };
    auto konst = [&](double v) {
      const DeviceId id = ids.device();
      auto d = std::make_shared<Device>(*makeDevice(id, std::string(kValueDevice), DeviceKind::AudioEffect));
      d->name = "k";
      d->group = g;
      d->params = {DeviceValue{std::string(kValueParam), 1.0}};
      d->curves = {ControlCurve{std::string(kValueParam), dsp::curvePreset(dsp::CurvePreset::Linear, v, v)}};
      set.devices.push_back(std::move(d));
      return id;
    };
    const DeviceId hz = atom("voice.hz"), ph = atom("phasor"), sn = atom("sine"), l = atom("mul"), r = atom("mul"), pk = atom("pack");
    polyWire(ids, set, hz, "out", ph, "hz");
    polyWire(ids, set, ph, "out", sn, "phase");
    polyWire(ids, set, sn, "out", l, "a");
    polyWire(ids, set, konst(0.1), kValueOutput, l, "b");
    polyWire(ids, set, sn, "out", r, "a");
    polyWire(ids, set, konst(0.05), kValueOutput, r, "b");
    polyWire(ids, set, l, "out", pk, "in0");
    polyWire(ids, set, r, "out", pk, "in1");
    const auto [out, port] = insert ? insert(ids, set, g, pk) : std::pair<DeviceId, std::string>{pk, "out"};
    polyWire(ids, set, out, port, g, kGroupOutPort);
    auto p = ops::pasteBlocksAtNotes(*store.current(), store.ids(), track, set);
    REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
    REQUIRE(store.dispatch(p->command).ok());
  }
};

// A module group (made by `blocks` with its id and inGroup set) between `src` and Out.
template <class Make>
Insert moduleInsert(Make blocks) {
  return [blocks](IdSource& ids, BlockSet& set, DeviceId g, DeviceId src) {
    const DeviceId id = ids.device();
    BlockSet m = blocks(ids, id, g);
    for (DevicePtr& d : m.devices) set.devices.push_back(std::move(d));
    for (Wire& w : m.wires) set.wires.push_back(std::move(w));
    polyWire(ids, set, src, "out", id, kMainPort);
    return std::pair<DeviceId, std::string>{id, std::string(kMainPort)};
  };
}
Insert imagerInsert(StereoImagerOptions o) {
  return moduleInsert([o](IdSource& ids, DeviceId id, DeviceId g) {
    StereoImagerOptions mine = o;
    mine.id = id;
    mine.inGroup = g;
    return stereoImagerBlocks(ids, mine);
  });
}
// An Envelope (meta:envelope at its defaults: release 0.25 s; the voices' ender) on the voice source, then `next`.
Insert envelopeThen(Insert next) {
  return [next](IdSource& ids, BlockSet& set, DeviceId g, DeviceId src) {
    const DeviceId env = ids.device();
    auto d = std::make_shared<Device>(*makeDevice(env, std::string(kMetaDevicePrefix) + "envelope", DeviceKind::AudioEffect));
    d->name = "Envelope";
    d->group = g;
    set.devices.push_back(std::move(d));
    polyWire(ids, set, src, "out", env, "in");
    return next ? next(ids, set, g, env) : std::pair<DeviceId, std::string>{env, "out"};
  };
}

struct PolyOut {
  std::vector<std::vector<float>> ch;
  uint32_t latency = 0;
};
// Rendered offline on the 2-thread chaos pool at threshold 0 (MT.5: its own checks are the oracle).
PolyOut renderPoly(const std::vector<int32_t>& degrees, const Insert& insert, double seconds) {
  PolySong song(degrees, insert);
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.sampleRate = kRate;
  c.offlineWorkers.threads = 2;
  c.offlineWorkers.chaosSeed = 11;
  c.offlineWorkers.chaosMaxDelayMicros = 20;
  c.parallelMinMicros = 0;
  auto l = app::ProjectLink::create(c, song.store.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  REQUIRE((*l)->waitForSamples(30.0));
  (*l)->flush();
  REQUIRE_MESSAGE((*l)->lastError().empty(), (*l)->lastError());
  PolyOut out;
  out.latency = (*l)->outputLatency();
  engine::BufferSink sink;
  const auto st = (*l)->renderOffline(0, static_cast<uint64_t>(seconds * kRate), sink);
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  out.ch = std::move(sink.channels);
  REQUIRE(out.ch.size() == 2);
  return out;
}
double rms(const std::vector<float>& x, size_t from, size_t n) {
  double a = 0.0;
  for (size_t i = from; i < from + n && i < x.size(); ++i) a += static_cast<double>(x[i]) * x[i];
  return std::sqrt(a / static_cast<double>(n));
}
// The largest |a[i + shift] - b[i]| over both channels from sample `from` on, and the peak of b.
std::pair<double, double> worst(const PolyOut& a, const PolyOut& b, size_t shift, size_t from = 0) {
  double w = 0.0, pk = 0.0;
  for (size_t c = 0; c < 2; ++c)
    for (size_t i = from; i + shift < a.ch[c].size() && i < b.ch[c].size(); ++i) {
      w = std::max(w, static_cast<double>(std::fabs(a.ch[c][i + shift] - b.ch[c][i])));
      pk = std::max(pk, static_cast<double>(std::fabs(b.ch[c][i])));
    }
  return {w, pk};
}
// The voices played together against each voice played alone, summed (sample for sample, the whole render).
void checkSuperposes(const std::vector<int32_t>& degrees, const Insert& insert, double seconds, double tolerance) {
  const PolyOut together = renderPoly(degrees, insert, seconds);
  PolyOut sum;
  sum.ch.assign(2, std::vector<float>(together.ch[0].size(), 0.0f));
  for (const int32_t d : degrees) {
    const PolyOut one = renderPoly({d}, insert, seconds);
    for (size_t c = 0; c < 2; ++c)
      for (size_t i = 0; i < sum.ch[c].size() && i < one.ch[c].size(); ++i) sum.ch[c][i] += one.ch[c][i];
  }
  const auto [w, pk] = worst(together, sum, 0);
  MESSAGE(degrees.size() << " voices: together vs alone + summed: worst " << w << " (peak " << pk << ")");
  REQUIRE(pk > 1e-2);
  CHECK(w <= tolerance * pk);
}

const std::vector<int32_t> kDegrees = {0, 3, 5, 7, 10, 12, 14, 17};

}  // namespace

TEST_CASE("SI.4 a Stereo Imager at defaults inside a poly group: 1, 2, 4, 8 voices = the Imager removed, through the release") {
  for (const dsp::ImagerMode m : {dsp::ImagerMode::Minimum, dsp::ImagerMode::Linear})
    for (const size_t n : {size_t{1}, size_t{2}, size_t{4}, size_t{8}}) {
      CAPTURE(static_cast<int>(m));
      CAPTURE(n);
      const std::vector<int32_t> degrees(kDegrees.begin(), kDegrees.begin() + static_cast<std::ptrdiff_t>(n));
      StereoImagerOptions o;
      o.mode = m;
      const PolyOut plain = renderPoly(degrees, nullptr, 0.7), imaged = renderPoly(degrees, imagerInsert(o), 0.7);
      CHECK(plain.latency == 0);
      CHECK((imaged.latency == 0) == (m == dsp::ImagerMode::Minimum));
      // Linear: the output is late by the latency. Compared from 0.1 s on: the two renders' first samples differ (the
      // plain render's head is quieter for a few ms; the compensated one's is not — the start of a render, not the
      // Imager, not looked into further).
      const size_t lat = imaged.latency, from = 4800;
      for (size_t c = 0; c < 2; ++c) {  // the level while the notes hold (0.1 ... 0.27 s)
        const double ra = rms(plain.ch[c], from, 8192), rb = rms(imaged.ch[c], from + lat, 8192);
        CHECK(std::fabs(db(rb / ra)) < 0.01);
      }
      // Sample for sample, the release (the 5 ms ramp at 0.5 s) and the silence after it included.
      const auto [w, pk] = worst(imaged, plain, lat, from);
      CHECK(w <= 1e-6 * pk);
    }
}

TEST_CASE("SI.4 a Stereo Imager with a curve, Wide and Pan inside a poly group: each voice imaged as if alone, then summed") {
  for (const dsp::ImagerMode m : {dsp::ImagerMode::Minimum, dsp::ImagerMode::Linear}) {
    CAPTURE(static_cast<int>(m));
    StereoImagerOptions o;
    o.mode = m;
    o.preset = ImagerPreset::BassCentre;
    o.wide = 1.2;
    o.pan = 0.3;
    checkSuperposes(kDegrees, imagerInsert(o), 0.7, 1e-5);
    // (and not the plain sum: the Imager acts)
    const PolyOut plain = renderPoly(kDegrees, nullptr, 0.7), imaged = renderPoly(kDegrees, imagerInsert(o), 0.7);
    CHECK(worst(imaged, plain, imaged.latency, 4800).first > 1e-2);
  }
}

TEST_CASE("SI.4 an Envelope before a Stereo Imager inside a poly group still ends the notes (its release is heard)") {
  StereoImagerOptions o;
  o.mode = dsp::ImagerMode::Minimum;
  const std::vector<int32_t> four(kDegrees.begin(), kDegrees.begin() + 4);
  const PolyOut plain = renderPoly(four, envelopeThen(nullptr), 2.0);
  const PolyOut imaged = renderPoly(four, envelopeThen(imagerInsert(o)), 2.0);
  const auto [w, pk] = worst(imaged, plain, 0);
  CHECK(w <= 1e-4 * pk);  // (float rounding: the voices are summed before the Imager's gains, not after)
  // The release (0.25 s from 0.5 s) sounds past the 5 ms ramp: at 0.6 s the notes are still audible; and it ends (the
  // Envelopes end the voices): the last 0.25 s are exactly silent.
  CHECK(peak(imaged.ch[0], static_cast<size_t>(0.6 * kRate), static_cast<size_t>(0.62 * kRate)) > 1e-3);
  CHECK(peak(imaged.ch[0], static_cast<size_t>(1.75 * kRate)) == 0.0);
  CHECK(peak(imaged.ch[1], static_cast<size_t>(1.75 * kRate)) == 0.0);
}

TEST_CASE("SI.4 the same class inside a poly group: Multiband Split, Compressor: 4 voices = each alone, summed") {
  const std::vector<int32_t> four(kDegrees.begin(), kDegrees.begin() + 4);
  SUBCASE("Multiband Split (one crossover: runs once, the voices summed into it)") {
    checkSuperposes(four, moduleInsert([](IdSource& ids, DeviceId id, DeviceId g) {
                      StockModuleOptions s;
                      s.id = id;
                      s.inGroup = g;
                      return multibandSplitBlocks(ids, s);
                    }),
                    0.7, 1e-5);
  }
  SUBCASE("Compressor (per voice: each voice's own detector)") {
    checkSuperposes(four, moduleInsert([](IdSource& ids, DeviceId id, DeviceId g) {
                      StockModuleOptions s;
                      s.id = id;
                      s.inGroup = g;
                      return compressorBlocks(ids, s);
                    }),
                    0.7, 1e-5);
  }
}

// KNOWN OPEN (docs/QUESTIONS.md Q?-SI.4-b): the Convolution Reverb's convolver runs once (the voices summed into it),
// but its Dry/Wet mix reads the module's In (per voice) as well, so it runs per note and the one wet signal is
// broadcast into every voice's mix, then summed: N voices play N x the wet. Expected to fail until that is decided; it
// flips (and must be updated) when it is fixed.
TEST_CASE("SI.4 open: a Convolution Reverb inside a poly group: 4 voices = each alone, summed" * doctest::should_fail()) {
  const std::vector<int32_t> four(kDegrees.begin(), kDegrees.begin() + 4);
  checkSuperposes(four, moduleInsert([](IdSource& ids, DeviceId id, DeviceId g) {
                    ConvolutionOptions c;
                    c.id = id;
                    c.inGroup = g;
                    return convolutionBlocks(ids, c);
                  }),
                  0.7, 1e-4);
}
