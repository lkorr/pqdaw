// CV.1 (docs/plans/CV.md "CV.1"; pq/document/modules.h "the Convolution Reverb"): the Convolution Reverb played through
// the link (the lowering, the Convolver's slot, the IR prepared off the audio thread), every block under RtScope:
//   silence    nothing in, exactly nothing out; Mix 0 passes the input
//   built-in   an impulse at Mix 1 with the filters open: no added latency (exactly 0 before the impulse, sound on its
//              frame), the built-in IR's energy (normalised to 1 per channel) and shape (correlation with dsp::builtinIr)
//   sample     a stereo 44.1 kHz WAV as the IR (ops::setConvolutionIr): each channel's impulse where the IR's is, at the
//              engine rate; the face names it; Stretch 2 (ops::setConvolutionPrep) moves them twice as late
//   presets    CV.2: each built-in through its preset (ops::setConvolutionPreset), the knobs opened: the measured RT60
//              of the module's impulse response within 10 % of the built-in's nominal one; the link's IR summary
//              (ProjectLink::convolverIr) carries the data's key and the same RT60
//   backends   the JIT plays the interpreter's samples (to rounding)
//   swap       a prep change while noise plays re-prepares the IR and crossfades: no step larger than the signal's own
//   sleep      behind an instrument the tail ends in exact silence and every unit falls asleep, the same samples whether
//              units may idle or not
//   oracle     two tracks of it render bit for bit the same at 1, 2 and every-core threads (chaos pools)
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <numeric>
#include <string>
#include <vector>

#include "dynamics_fixture.h"
#include "../support/blocks.h"
#include "effect_fixture.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/store.h"
#include "pq/dsp/conv_irs.h"
#include "pq/dsp/convolve.h"
#include "pq/engine/offline_render.h"
#include "pq/engine/wav_file.h"
#include "pq/meta/convolver.h"
#include "pq/meta/sampler.h"

using namespace pq;
using namespace pq::doc;

namespace {

namespace fs = std::filesystem;

using effect_fixture::kRate;
using effect_fixture::kStart;
using effect_fixture::Source;
using effect_fixture::SourceKit;

std::string utf8(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// An audio track: [the source →] a Convolution Reverb (Mix 1 unless said).
struct Song {
  DocumentStore store;
  TrackId track;
  DeviceId conv;
  ConvolutionRoles roles;
  fs::path dir;
  explicit Song(Source source, bool withConv = true, uint32_t tracks = 1) {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    for (uint32_t t = 0; t < tracks; ++t) {
      auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "Audio");
      REQUIRE(e.ok());
      REQUIRE(store.dispatch(e->command).ok());
      track = e->tracks.at(0);
      IdSource local;
      SourceKit kit(local);
      place(kit.finish(source), 0);
      if (!withConv) continue;
      conv = place(convolutionBlocks(local), 1);
      const std::optional<ConvolutionInfo> info = convolutionInfo(*store.current(), conv);
      REQUIRE(info.has_value());
      REQUIRE(info->complete);
      roles = info->roles;
      set(roles.mix, 1.0);
      open();
      if (t > 0) set(roles.predelay, 0.01 * t);
    }
  }
  ~Song() {
    std::error_code ec;
    if (!dir.empty()) fs::remove_all(dir, ec);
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
  // The knobs around the convolution neutral: no predelay, the filters open, Width 1, Gain 0 dB (a new module is the
  // Hall preset).
  void open() {
    set(roles.predelay, 0.0);
    set(roles.lowCut, kConvLowCutMin);
    set(roles.highCut, kConvHighCutMax);
    set(roles.width, 1.0);
    set(roles.gain, 0.0);
  }
  void set(DeviceId valueBlock, double units) {
    const dsp::Curve& c = *findDevice(*store.current(), valueBlock).device->curve(kValueParam);
    REQUIRE(store.dispatch(SetDeviceParam{valueBlock, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, units), 0.0)}).ok());
  }
  void run(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
  }
  // A stereo WAV at `rate` as the IR (written to a temp folder, added to the project's samples).
  SampleId addIr(const std::vector<std::vector<float>>& channels, uint32_t rate, const char* name) {
    dir = fs::temp_directory_path() / name;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const fs::path p = dir / "hall.wav";
    REQUIRE(engine::writeWav(p, channels, rate).ok());
    SampleRef s;
    s.id = store.ids().sample();
    s.path = utf8(p);
    s.size = fs::file_size(p);
    s.frames = static_cast<int64_t>(channels[0].size());
    s.rate = rate;
    s.channels = static_cast<uint32_t>(channels.size());
    s.displayName = "hall";
    REQUIRE(store.dispatch(Command{AddSample{s}}).ok());
    return s.id;
  }
};

struct Rendered {
  std::vector<float> L, R;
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
  out.L.reserve(samples + block);
  out.R.reserve(samples + block);
  std::vector<float> lb(block), rb(block);
  for (int64_t t = 0; static_cast<size_t>(t) < samples; t += block) {
    const Snapshot before = s.store.current();
    edit(t);
    if (s.store.current() != before) link->flush();  // (BR22.M: a structural edit is played from here on)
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
double energy(const std::vector<float>& x, size_t from = 0, size_t to = SIZE_MAX) {
  double e = 0.0;
  for (size_t i = from; i < std::min(to, x.size()); ++i) e += static_cast<double>(x[i]) * x[i];
  return e;
}
size_t argmaxAbs(const std::vector<float>& x) {
  size_t k = 0;
  for (size_t i = 0; i < x.size(); ++i)
    if (std::fabs(x[i]) > std::fabs(x[k])) k = i;
  return k;
}

}  // namespace

TEST_CASE("CV.1 convolution: silence in, exactly silence out; Mix 0 passes the input") {
  {
    Song s(Source::Silence);
    const Rendered r = render(s, 0.3);
    CHECK(peak(r.L) == 0.0);
    CHECK(peak(r.R) == 0.0);
  }
  Song plain(Source::Noise, false), dry(Source::Noise);
  dry.set(dry.roles.mix, 0.0);
  const Rendered a = render(plain, 0.2), b = render(dry, 0.2);
  REQUIRE(peak(a.L) > 0.1);
  double worst = 0.0;
  for (size_t i = 0; i < a.L.size(); ++i)
    worst = std::max({worst, static_cast<double>(std::fabs(a.L[i] - b.L[i])), static_cast<double>(std::fabs(a.R[i] - b.R[i]))});
  CHECK(worst < 1e-6);
}

TEST_CASE("CV.1 convolution: a left-only input at Mix 1 gives wet on the left only (L with the IR's L, R with its R)") {
  // (SI.1's finding: the lowering hands a meta module with a fixed-width output the MID of a stereo cable — lower.cpp
  // takesMid — which would put the left input's reverb on both sides.)
  Song s(Source::NoiseLeft);
  s.run(ops::setConvolutionPreset(*s.store.current(), s.conv, dsp::ConvBuiltin::Plate));
  s.open();
  const Rendered r = render(s, 0.5);
  MESSAGE("wet peaks: L " << peak(r.L) << ", R " << peak(r.R));
  CHECK(peak(r.L) > 0.05);
  CHECK(peak(r.R) == 0.0);
}

TEST_CASE("CV.1 convolution: the built-in IR at Mix 1 — no added latency, its energy and its shape") {
  Song s(Source::Impulse);
  s.run(ops::setConvolutionPreset(*s.store.current(), s.conv, dsp::ConvBuiltin::Plate));  // (dense from its first ms)
  s.open();
  const Rendered r = render(s, 2.6);
  const dsp::ConvIr ir = dsp::builtinIr(dsp::ConvBuiltin::Plate, kRate);
  for (uint32_t c = 0; c < 2; ++c) {
    const std::vector<float>& y = c == 0 ? r.L : r.R;
    // No added latency: exactly nothing before the IR's first non-zero sample, sound on it. (PX.6: the Plate's first
    // samples are 0; this checked y[kStart] ≠ 0, which held only through Mix 1's dry gain sin(π) ≈ −8.7e-8 — the
    // sine in half turns makes it exactly 0.)
    size_t first = 0;
    while (first < ir.frames() && ir.ch[c][first] == 0.0f) ++first;
    REQUIRE(first < ir.frames());
    CAPTURE(first);
    CHECK(peak(y, 0, kStart + first) == 0.0);
    CHECK(y[kStart + first] != 0.0f);
    const double e = energy(y, kStart);
    double dot = 0.0;
    for (size_t i = 0; i < ir.frames() && kStart + i < y.size(); ++i) dot += static_cast<double>(y[kStart + i]) * ir.ch[c][i];
    const double corr = dot / std::sqrt(e * energy(ir.ch[c]));
    MESSAGE("channel " << c << ": energy " << e << " (the IR's 1; the 20 Hz / 20 kHz filters take a little), correlation " << corr);
    CHECK(e > 0.6);
    CHECK(e < 1.05);
    CHECK(corr > 0.9);
    CHECK(energy(y, kStart + ir.frames() + 2 * dsp::kConvMaxPartition) == 0.0);  // the tail has ended with the IR
  }
}

TEST_CASE("CV.1 convolution: a stereo 44.1 kHz sample as the IR; the panel names it; Stretch 2 plays it twice as long") {
  Song s(Source::Impulse);
  // L: an impulse at 10 ms, R: a negative one at 20 ms (441 / 882 frames at 44.1 kHz), 30 ms long.
  std::vector<std::vector<float>> ch(2, std::vector<float>(1323, 0.0f));
  ch[0][441] = 1.0f;
  ch[1][882] = -1.0f;
  const SampleId id = s.addIr(ch, 44100, "pq_cv1_ir");
  s.run(ops::setConvolutionIr(*s.store.current(), s.conv, id));
  auto data = [&] { return findDevice(*s.store.current(), s.roles.convolver).device->metaAt("")->data.get(); };
  CHECK(convolutionIrName(*s.store.current(), data()) == "hall");
  CHECK(meta::convolverSample(data()) == id.value);
  {
    const Rendered r = render(s, 0.1);
    const size_t l = argmaxAbs(r.L), rr = argmaxAbs(r.R);
    MESSAGE("peaks at " << l - kStart << " / " << rr - kStart << " frames (10 / 20 ms at 48 kHz: 480 / 960)");
    CHECK(std::abs(static_cast<long long>(l - kStart) - 480) <= 1);
    CHECK(std::abs(static_cast<long long>(rr - kStart) - 960) <= 1);
    CHECK(r.R[rr] < 0.0f);
  }
  dsp::ConvPrep p = meta::convolverDefaultPrep();
  p.stretch = 2.0;
  s.run(ops::setConvolutionPrep(*s.store.current(), s.conv, p));
  {
    const Rendered r = render(s, 0.1);
    CHECK(std::abs(static_cast<long long>(argmaxAbs(r.L) - kStart) - 960) <= 2);
    CHECK(std::abs(static_cast<long long>(argmaxAbs(r.R) - kStart) - 1920) <= 2);
  }
  // Back to the built-in IR (the module's, the Hall): its name again.
  s.run(ops::setConvolutionIr(*s.store.current(), s.conv, SampleId{}));
  CHECK(convolutionIrName(*s.store.current(), data()) == "Hall");
}

TEST_CASE("OPT F4 convolution: an IR's file has no reduced copies in memory until a Sampler plays it too") {
  Song s(Source::Impulse);
  std::vector<std::vector<float>> ch(2, std::vector<float>(4800, 0.0f));
  ch[0][480] = 1.0f;
  ch[1][960] = -1.0f;
  const SampleId id = s.addIr(ch, 48000, "pq_f4_ir");
  s.run(ops::setConvolutionIr(*s.store.current(), s.conv, id));
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = false;
  c.sampleRate = kRate;
  auto l = app::ProjectLink::create(c, s.store.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  std::unique_ptr<app::ProjectLink> link = std::move(*l);
  [[maybe_unused]] const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  REQUIRE(link->waitForSamples(30.0));
  const std::shared_ptr<dsp::SampleSlot> reverb = link->metaSampleSlot(s.roles.convolver, "", 0);
  REQUIRE(reverb != nullptr);
  CHECK(reverb->acquire()->level[0].length == 4800);
  CHECK(reverb->acquire()->levels == 0);
  CHECK(link->samplePool().stats().residentBytes > 0);
  CHECK(link->samplePool().stats().mipBytes == 0);
  // A Sampler on the same file.
  auto t = ops::createTrack(*s.store.current(), s.store.ids(), TrackKind::Midi);
  REQUIRE(t.ok());
  REQUIRE(s.store.dispatch(t->command).ok());
  auto d = ops::addMetaDevice(*s.store.current(), s.store.ids(), t->tracks.at(0), "sampler");
  REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
  REQUIRE(s.store.dispatch(d->command).ok());
  const DeviceId sampler = d->devices.at(0);
  s.run(ops::setMetaData(*s.store.current(), sampler, "", "sampler", meta::samplerData(id.value)));
  link->flush();
  REQUIRE(link->waitForSamples(30.0));
  const std::shared_ptr<dsp::SampleSlot> slot = link->metaSampleSlot(sampler, "", 0);
  REQUIRE(slot != nullptr);
  CHECK(slot->acquire()->level[0].length == 4800);
  CHECK(slot->acquire()->levels == dsp::kMaxMipLevels);
  CHECK(link->samplePool().stats().mipBytes > 0);
  CHECK(link->lastError().empty());
  s.store.unsubscribe(sub);
}

TEST_CASE("CV.1 convolution: the JIT plays the interpreter's samples") {
  Song s(Source::Noise);
  s.set(s.roles.predelay, 0.02);
  s.set(s.roles.width, 1.5);
  s.set(s.roles.mix, 0.5);
  const Rendered a = render(s, 0.5), b = render(s, 0.5, true, 256);
  REQUIRE(a.L.size() <= b.L.size());
  const double p = peak(a.L);
  REQUIRE(p > 1e-2);
  double worst = 0.0;
  for (size_t i = 0; i < a.L.size(); ++i)
    worst = std::max({worst, static_cast<double>(std::fabs(a.L[i] - b.L[i])), static_cast<double>(std::fabs(a.R[i] - b.R[i]))});
  MESSAGE("interpreter (64-frame blocks) − JIT (256), worst " << worst / p << " of the peak");
  CHECK(worst < 1e-4 * p);
}

TEST_CASE("CV.1 convolution: a prep change while noise plays crossfades to the new IR — no step beyond the signal's own") {
  Song s(Source::Noise);
  s.set(s.roles.mix, 1.0);
  const int64_t swapAt = static_cast<int64_t>(kStart) + static_cast<int64_t>(1.0 * kRate) / 64 * 64;
  bool swapped = false;
  const Rendered r = renderWith(s, 1.5, false, 64, [&](int64_t t) {
    if (t == swapAt) {
      dsp::ConvPrep p = meta::convolverDefaultPrep();
      p.decay = 0.2;  // a much shorter tail: the new engine sounds different
      s.run(ops::setConvolutionPrep(*s.store.current(), s.conv, p));
      swapped = true;
    }
  });
  REQUIRE(swapped);
  const Rendered plain = render(s, 1.5);  // (the new prep from the start, for the after-check)
  auto maxStep = [&](size_t from, size_t to) {
    double m = 0.0;
    for (size_t i = from + 1; i < to; ++i)
      m = std::max({m, static_cast<double>(std::fabs(r.L[i] - r.L[i - 1])), static_cast<double>(std::fabs(r.R[i] - r.R[i - 1]))});
    return m;
  };
  const auto sw = static_cast<size_t>(swapAt);
  const double before = maxStep(sw - static_cast<size_t>(0.5 * kRate), sw);
  const double across = maxStep(sw - 64, sw + dsp::kConvFadeFrames + 64);
  MESSAGE("largest step: " << before << " in the 0.5 s before, " << across << " across the swap's fade");
  CHECK(across <= 1.25 * before);
  for (float v : r.L) REQUIRE(std::isfinite(v));
  // From 2 · the new IR's length after the swap it plays the new IR alone: the same as a render with it from the start
  // (its tail: 1 s · 1.2 cut by a 0.2 s decay; the old engine's fade is long over).
  double worst = 0.0, ref = 0.0;
  for (size_t i = sw + static_cast<size_t>(0.45 * kRate); i < r.L.size(); ++i) {
    worst = std::max(worst, static_cast<double>(std::fabs(r.L[i] - plain.L[i])));
    ref = std::max(ref, static_cast<double>(std::fabs(plain.L[i])));
  }
  MESSAGE("after the swap vs the new IR from the start: " << worst / ref << " of the peak");
  CHECK(worst < 1e-3 * ref);
}

TEST_CASE("CV.1 convolution: behind an instrument the tail ends in exact silence, every unit asleep, idle or not the same samples") {
  namespace dyn = dynamics_fixture;
  dyn::NoteRig r("convolution", {{0, kPpq / 4}, {14 * kPpq, kPpq / 4}});
  r.set("Mix", 1.0);
  const double asleep = dyn::checkSleeps(r.store.current(), 14.0, 5.0);
  MESSAGE("the Hall's IR (" << dsp::builtinIr(dsp::ConvBuiltin::Hall, kRate).frames() / kRate << " s) asleep at " << asleep << " s");
}

TEST_CASE("CV.1 oracle: two tracks of Convolution Reverb render bit for bit the same at 1, 2 and every-core threads") {
  Song s(Source::Noise, true, 2);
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

TEST_CASE("CV.2 convolution presets: each built-in's impulse response through the module — measured RT60 within 10 % of its target; the link's IR summary") {
  for (uint32_t k = 1; k <= dsp::kConvBuiltinCount; ++k) {
    const auto b = static_cast<dsp::ConvBuiltin>(k);
    const dsp::ConvBuiltinInfo& info = dsp::convBuiltinInfo(b);
    CAPTURE(info.name);
    Song s(Source::Impulse);
    s.run(ops::setConvolutionPreset(*s.store.current(), s.conv, b));
    {
      const std::optional<ConvolutionInfo> ci = convolutionInfo(*s.store.current(), s.conv);
      REQUIRE(ci.has_value());
      CHECK(ci->builtin == b);
      CHECK(ci->sample == 0);
      const ConvPresetValues& pv = convPreset(b);
      const Device* hc = findDevice(*s.store.current(), s.roles.highCut).device;
      CHECK(valueBlockUnits(*hc) == doctest::Approx(pv.highCut).epsilon(1e-6));
    }
    s.open();  // (the preset's filters would colour the decay: the IR itself is measured)
    const uint32_t frames = dsp::builtinIr(b, kRate).frames();
    const Rendered r = render(s, static_cast<double>(frames) / kRate + 0.1);
    dsp::ConvIr out;
    out.rate = kRate;
    out.channels = 2;
    out.ch[0].assign(r.L.begin() + kStart, r.L.end());
    out.ch[1].assign(r.R.begin() + kStart, r.R.end());
    const double rt = dsp::measureRt60(out);
    MESSAGE(info.name << ": target " << info.rt60 << " s, measured through the module " << rt << " s");
    CHECK(std::fabs(rt / info.rt60 - 1.0) < 0.10);
  }
  // The link's summary of the IR it prepared: the data's key, the source's envelope and length, the same RT60.
  Song s(Source::Silence);
  s.run(ops::setConvolutionPreset(*s.store.current(), s.conv, dsp::ConvBuiltin::Chamber));
  app::LinkConfig c;
  c.compileThread = false;
  c.sampleRate = kRate;
  auto l = app::ProjectLink::create(c, s.store.current());
  REQUIRE(l.ok());
  REQUIRE((*l)->waitForSamples(30.0));
  const auto sum = (*l)->convolverIr(s.roles.convolver);
  REQUIRE(sum != nullptr);
  const meta::DataValue* data = findDevice(*s.store.current(), s.roles.convolver).device->metaAt("")->data.get();
  CHECK(sum->key == meta::convolverIrKey(data));
  CHECK(sum->seconds == doctest::Approx(dsp::builtinIr(dsp::ConvBuiltin::Chamber, kRate).frames() / kRate));
  CHECK(sum->peak[0] > 0.1f);
  CHECK(std::fabs(sum->rt60 / dsp::convBuiltinInfo(dsp::ConvBuiltin::Chamber).rt60 - 1.0) < 0.10);
}

TEST_CASE("BR.X convolution: IR prep runs off the caller's thread — a run of prep edits returns at once and prepares once (latest wins)") {
  Song s(Source::Silence);
  app::LinkConfig c;  // compileThread on: the app's configuration
  c.sampleRate = kRate;
  auto l = app::ProjectLink::create(c, s.store.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  app::ProjectLink& link = **l;
  [[maybe_unused]] const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { link.onDocumentChange(e); });
  link.flush();
  REQUIRE(link.waitForSamples(30.0));
  auto keyNow = [&] {
    const MetaInstance* m = findDevice(*s.store.current(), s.roles.convolver).device->metaAt("");
    return meta::convolverIrKey(m != nullptr ? m->data.get() : nullptr);  // (no instance yet: the type's default)
  };
  const auto first = link.convolverIr(s.roles.convolver);
  REQUIRE(first != nullptr);
  CHECK(first->key == keyNow());
  // Held: the edits only queue (a refresh that prepared on this thread would have replaced the summary already).
  link.holdIrPrep(true);
  const uint64_t runs = link.irPrepsRun();
  for (int i = 1; i <= 5; ++i) {
    dsp::ConvPrep p = meta::convolverDefaultPrep();
    p.decay = 0.1 * i;
    s.run(ops::setConvolutionPrep(*s.store.current(), s.conv, p));
  }
  CHECK(link.convolverIr(s.roles.convolver) == first);
  CHECK(link.irPrepsRun() == runs);
  link.holdIrPrep(false);
  REQUIRE(link.waitForSamples(30.0));
  CHECK(link.irPrepsRun() == runs + 1);  // five edits, one preparation: the newest
  const auto last = link.convolverIr(s.roles.convolver);
  REQUIRE(last != nullptr);
  CHECK(last->key == keyNow());
  CHECK(last->seconds == doctest::Approx(first->seconds));  // (the source's envelope: the cached one)
  CHECK(last->peak == first->peak);
  s.store.unsubscribe(sub);
}

// BR22.M (audit lifetimes-2): while a hot swap crossfades, both images call the slot's one engine: each of those blocks
// went into its history twice, a click at every structural edit of the track.
TEST_CASE("BR22.M convolution: a structural edit of its track while it plays changes nothing in its sound") {
  for (const bool conv : {false, true}) {  // (without it: the edit alone is transparent)
    CAPTURE(conv);
    auto edited = [&](bool edit) {
      Song s(Source::Noise, conv);
      bool done = false;
      const Rendered r = renderWith(s, 1.0, false, 256, [&](int64_t t) {
        if (!edit || done || t < static_cast<int64_t>(kStart) + 24000) return;
        (void)test_blocks::addModule(s.store, s.track, "utility");
        done = true;
      });
      REQUIRE(done == edit);
      return r;
    };
    const Rendered plain = edited(false), with = edited(true);
    REQUIRE(peak(plain.L) > 0.01);
    double worst = 0.0;
    for (size_t i = 0; i < plain.L.size(); ++i)
      worst = std::max({worst, static_cast<double>(std::fabs(with.L[i] - plain.L[i])),
                        static_cast<double>(std::fabs(with.R[i] - plain.R[i]))});
    MESSAGE("largest difference: " << worst / peak(plain.L) << " of the peak");
    CHECK(worst < 1e-4 * peak(plain.L));
  }
}
