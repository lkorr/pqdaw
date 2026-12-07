// SI.1 (docs/plans/SI.md "SI.1"; pq/document/modules.h "the Stereo Imager"): the Stereo Imager played through the link
// (the lowering, the Imager EQ's slot, the FIR pair designed off the audio thread), every block under RtScope:
//   bypass     a new module in Minimum mode passes its input bit for bit; in Linear mode (the default) it is the input
//              delayed by the latency the link REPORTS (measured = reported = dsp::imagerLatencyFrames)
//   eq         an impulse through a preset curve: each channel's spectrum follows the curve's gains (≥ 200 Hz within
//              0.5 dB), Linear and Minimum; Scale −1 mirrors L and R; Boost off never exceeds 0 dB
//   swap       Swap exchanges L and R exactly; clicked while noise plays it crossfades (no step beyond the signal's own)
//   wide       the mono sum is the input's at every Wide (≤ −120 dB), a mono source decorrelates
//   pan        the Balance law
//   backends   the JIT plays the interpreter's samples (to rounding)
//   re-prep    a curve change while noise plays (ops::setImagerPreset): clickless, then the new curve alone; a burst of
//              changes inside one fade coalesces to the last
//   sleep      behind an instrument the tails end in exact silence and every unit falls asleep
//   oracle     two tracks of it render bit for bit the same at 1, 2 and every-core threads (chaos pools)
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "dynamics_fixture.h"
#include "effect_fixture.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_ops.h"
#include "pq/document/modules.h"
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
  // The EQ's data with scale / boost changed (what the panel's data knobs write).
  void data(double scale, bool boost) {
    dsp::ImagerCurve c = stereoImagerInfo(*store.current(), imager)->curve;
    c.scale = scale;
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

struct Rendered {
  std::vector<float> L, R;
  uint32_t latency = 0;  // what the link reported (ProjectLink::outputLatency)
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
  Song plain(Source::Noise, std::nullopt), min(Source::Noise, minimum()), lin(Source::Noise);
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
    auto check = [&](const Rendered& r, const dsp::ImagerCurve& c, const char* what) {
      double worst = 0.0, top = -200.0;
      for (int k = 0; k <= 80; ++k) {
        const double hz = 200.0 * std::pow(100.0, k / 80.0);
        const dsp::ImagerGains g = dsp::imagerGains(dsp::imagerPanEff(c, hz), c.boost);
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
    CHECK(check(r, curve, "Bass Centre") > 1.0);  // it boosts
    // Scale −1 (the engine's data knob): the mirror image.
    dsp::ImagerCurve mirrored = curve;
    mirrored.scale = -1.0;
    s.data(-1.0, true);
    const Rendered m = render(s, 0.12);
    (void)check(m, mirrored, "Scale -100 %");
    CHECK(worstDiff(Rendered{m.R, m.L}, r) < 1e-5);  // L and R exchanged
    // Boost off: the same image, nothing above 0 dB.
    dsp::ImagerCurve cut = curve;
    cut.boost = false;
    s.data(1.0, false);
    CHECK(check(render(s, 0.12), cut, "Boost off") < 0.1);
  }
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
  s.data(-1.5, false);
  s.run(ops::setImagerCurve(*s.store.current(), s.imager, {{5000.0, 2.0}, {100.0, -0.5}, {30000.0, 0.0}}));
  REQUIRE(curve().nodes.size() == 3);
  CHECK(curve().nodes[0] == dsp::ImagerNode{100.0, -0.5});
  CHECK(curve().nodes[1] == dsp::ImagerNode{5000.0, 1.0});
  CHECK(curve().nodes[2] == dsp::ImagerNode{20000.0, 0.0});
  CHECK(curve().scale == -1.5);  // (kept)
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
