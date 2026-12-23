// CP.4 (pq/dsp/atoms.h "KernelFramePair"; ticket 2026-12-17_23-52-58): the default instrument's Wavetable fed back into
// its own phase distortion and the Phase Accumulator's Frequency (a Depth cable from its output: the ticket's loop shape,
// BR.B runs it inside the Wavetable's region one inner frame a step). Rendered through the real lowering and link on
// the test main's 2-thread chaos pool (MT.5): the JIT, whose per-sample loop calls the live Wavetable's and the value
// curve's per-frame pairs, plays the interpreter's samples (the kernels), and the loop is heard — OS.1: at each
// feedback-loop oversampling (Off … ×16).
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

#include "dynamics_fixture.h"
#include "pq/app/face_voices.h"
#include "pq/document/edit_devices.h"
#include "pq/dsp/fft.h"
#include "pq/document/store.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

// AQ.2: the same loop with the Wavetable's panel opened while it plays (app::FaceVoiceHub registers the panel's reader
// on the voice tap, and keeps it) and closed again (the hub gone): not one sample differs from the render nobody looks
// at — the loop's frames do not ask for a reader any more, which used to send each of them through the whole kernel for
// the rest of the session (5 – 12 % of a core) — and the panel sees the voice, whose dots never came before.
TEST_CASE("AQ.2: a Wavetable in a feedback loop plays the same bits with its panel open, and the panel sees its voice") {
  NoteRig r("utility", {{0, 8 * kPpq}}, ops::kOffPath);
  DeviceId wavetable;
  for (const DevicePtr& d : findTrackPtr(*r.store.current(), r.track)->devices)
    if (isMetaDevice(*d) && metaDeviceType(*d) == "wavetable") wavetable = d->id;
  REQUIRE(wavetable.valid());
  const auto e = ops::connectDepthWire(*r.store.current(), r.store.ids(), wavetable, "", wavetable, "pd", 0.6);
  REQUIRE(e.ok());
  REQUIRE(r.store.dispatch(e->command).ok());
  constexpr uint32_t kBlocks = 300, kOpen = 60, kClose = 220;
  auto play = [&](bool panel) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = true;
    c.sampleRate = kRate;
    auto l = app::ProjectLink::create(c, r.store.current());
    REQUIRE(l.ok());
    app::ProjectLink& link = **l;
    REQUIRE(link.waitForMetaTables());
    REQUIRE(link.waitForJit(180.0));
    link.play(0);
    std::optional<app::FaceVoiceHub> hub;
    views::VoiceTapReader* reader = nullptr;
    std::array<views::FaceVoice, 64> v{};
    uint32_t reads = 0, seen = 0;
    std::vector<float> out, L(kBlock), R(kBlock);
    for (uint32_t b = 0; b < kBlocks; ++b) {
      if (panel && b == kOpen) {
        hub.emplace(link);
        reader = hub->voices(wavetable, "");
        REQUIRE(reader != nullptr);
        (void)reader->read(v);
        REQUIRE(link.metaVoiceTap(wavetable, "", 0)->wanted());
      }
      if (panel && b == kClose) {
        reader = nullptr;
        hub.reset();
        REQUIRE_FALSE(link.metaVoiceTap(wavetable, "", 0)->wanted());
      }
      float* ch[2] = {L.data(), R.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, static_cast<int64_t>(b) * kBlock});
      }
      out.insert(out.end(), L.begin(), L.end());
      out.insert(out.end(), R.begin(), R.end());
      if (reader != nullptr && b % 16 == 15) {
        ++reads;
        if (reader->read(v) == 0) continue;
        ++seen;
        CHECK(v[0].phase >= 0.0f);
        CHECK(v[0].phase < 1.0f);
        CHECK(v[0].sampleCount > 0);
      }
    }
    CHECK(link.lastError().empty());
    if (panel) CHECK(reads == (kClose - kOpen) / 16);
    if (panel) CHECK(seen == reads);
    return out;
  };
  const std::vector<float> alone = play(false), watched = play(true);
  REQUIRE(alone.size() == watched.size());
  CHECK(std::memcmp(alone.data(), watched.data(), alone.size() * sizeof(float)) == 0);
  double peak = 0.0;
  for (const float x : alone) peak = std::max(peak, std::fabs(static_cast<double>(x)));
  CHECK(peak > 0.01);
}

TEST_CASE("CP.4: a feedback loop through the Wavetable's region — JIT (per-frame pairs) == interpreter, the loop heard") {
  NoteRig r("utility", {{0, 2 * kPpq}, {3 * kPpq, kPpq}}, ops::kOffPath);
  const Snapshot plain = r.store.current();
  // The default instrument's Wavetable engine and the Phase Accumulator's Frequency control.
  DeviceId wavetable, frequency;
  for (const DevicePtr& d : findTrackPtr(*plain, r.track)->devices) {
    if (isMetaDevice(*d) && metaDeviceType(*d) == "wavetable") wavetable = d->id;
    if (isValueDevice(*d) && d->name == "Frequency") frequency = d->id;
  }
  REQUIRE(wavetable.valid());
  auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(r.store.dispatch(e->command).ok());
  };
  run(ops::connectDepthWire(*r.store.current(), r.store.ids(), wavetable, "", wavetable, "pd", 0.6));
  if (frequency.valid()) run(ops::connectDepthWire(*r.store.current(), r.store.ids(), wavetable, "", frequency, std::string(kValueParam), 0.05));
  const uint32_t frames = static_cast<uint32_t>(5 * kBeat);
  const golden::Channels without = render(plain, frames, true);
  // OS.1: at every feedback-loop oversampling (the project setting caps the Wavetable's automatic ×16 inside the loop).
  for (const uint8_t f : kLoopOversampleChoices) {
    CAPTURE(static_cast<int>(f));
    REQUIRE(r.store.dispatch(SetLoopOversample{f}).ok());
    const golden::Channels interp = render(r.store.current(), frames, false);
    const golden::Channels jit = render(r.store.current(), frames, true);
    double most = 0.0, peak = 0.0, apart = 0.0;
    for (size_t c = 0; c < interp.size(); ++c)
      for (size_t n = 0; n < interp[c].size(); ++n) {
        most = std::max(most, std::fabs(static_cast<double>(interp[c][n]) - jit[c][n]));
        peak = std::max(peak, std::fabs(static_cast<double>(jit[c][n])));
        apart = std::max(apart, std::fabs(static_cast<double>(jit[c][n]) - without[c][n]));
        REQUIRE(std::isfinite(jit[c][n]));
        REQUIRE(std::isfinite(interp[c][n]));
      }
    MESSAGE("loop x" << static_cast<int>(f) << ": |interpreter - JIT| <= " << most << ", peak " << peak
                     << ", the loop moves it by up to " << apart);
    CHECK(most < 1e-5);
    CHECK(peak > 0.01);
    CHECK(apart > 0.01);  // the loop plays
  }
}

// OS.1: the loop's alias products at the DEFAULT feedback-loop oversampling (doc::kDefaultLoopOversample). The default
// instrument's Wavetable fed back into its own pd at full depth (1.0) is exactly periodic at the note's pitch (a phase-
// driven loop locks to its oscillator), so every inharmonic bin below 20 kHz of a held note is aliasing (or the loop
// leaving its limit cycle). 65536 samples of the sustain, 4-term Blackman-Harris window (sidelobes −92 dB), harmonics
// ±6 bins: the strongest inharmonic bin stays 60 dB under the fundamental's peak at C4 … C7. Measured (bench/RESULTS.md
// OS.1, worst over the four pitches, depth 1.0 / 0.6): Off −41.6 / −50.2, ×2 −53.4 / −57.7, ×4 −39.8 / −70.5,
// ×8 −66.0 / −93.6, ×16 −69.7 / −93.6 dB; ×8 is the lowest factor that passes both depths at every pitch.
TEST_CASE("OS.1: a Wavetable fed back into its own pd at full depth — alias products >= 60 dB down at the default" *
          doctest::test_suite("slow")) {
  constexpr uint32_t kN = 1u << 16;
  constexpr uint32_t kStart = 40000;  // past the attack and decay
  dsp::RealFft fft(kN);
  std::vector<float> win(kN), x(kN), re(kN / 2 + 1), im(kN / 2 + 1);
  for (uint32_t i = 0; i < kN; ++i) {
    const double t = 2.0 * 3.14159265358979323846 * i / kN;
    win[i] = static_cast<float>(0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2 * t) - 0.01168 * std::cos(3 * t));
  }
  for (const int32_t equave : {0, 1, 2, 3}) {
    CAPTURE(equave);
    NoteRig r("utility", {{0, 8 * kPpq}}, ops::kOffPath);
    REQUIRE(r.store.current()->loopOversample == kDefaultLoopOversample);
    const ClipId first = findTrackPtr(*r.store.current(), r.track)->clips.at(0).id;
    REQUIRE(r.store.dispatch(RemoveClip{ClipRef{r.track, first}}).ok());
    std::vector<Note> ns{playback_fixture::note(r.store.ids(), 0, 8 * kPpq, 0, equave)};
    REQUIRE(r.store.dispatch(AddClip{r.track, playback_fixture::clip(r.store.ids(), 0, 9 * kPpq, ns, "Held")}).ok());
    DeviceId wavetable;
    for (const DevicePtr& d : findTrackPtr(*r.store.current(), r.track)->devices)
      if (isMetaDevice(*d) && metaDeviceType(*d) == "wavetable") wavetable = d->id;
    REQUIRE(wavetable.valid());
    auto e = ops::connectDepthWire(*r.store.current(), r.store.ids(), wavetable, "", wavetable, "pd", 1.0);
    REQUIRE(e.ok());
    REQUIRE(r.store.dispatch(e->command).ok());
    const golden::Channels out = render(r.store.current(), kStart + kN, true);
    for (uint32_t i = 0; i < kN; ++i) x[i] = out[0][kStart + i] * win[i];
    fft.forward(x.data(), re.data(), im.data());
    const double binHz = 48000.0 / kN;
    const double f0 = 261.6255653 * std::exp2(equave);  // C4 · 2^equave (the default 12-EDO tuning)
    std::vector<uint8_t> harmonic(kN / 2 + 1, 0);
    for (double h = f0; h < 20000.0; h += f0)
      for (int32_t b = static_cast<int32_t>(h / binHz) - 6; b <= static_cast<int32_t>(h / binHz) + 7; ++b)
        if (b >= 0 && b <= static_cast<int32_t>(kN / 2)) harmonic[static_cast<size_t>(b)] = 1;
    auto power = [&](uint32_t b) { return static_cast<double>(re[b]) * re[b] + static_cast<double>(im[b]) * im[b]; };
    double fund = 0.0, worst = 0.0, worstHz = 0.0;
    const auto c0 = static_cast<uint32_t>(std::lround(f0 / binHz));
    for (uint32_t b = c0 - 6; b <= c0 + 6; ++b) fund = std::max(fund, power(b));
    for (uint32_t b = static_cast<uint32_t>(20.0 / binHz); b * binHz <= 20000.0; ++b)
      if (harmonic[b] == 0 && power(b) > worst) {
        worst = power(b);
        worstHz = b * binHz;
      }
    REQUIRE(fund > 0.0);
    const double db = 10.0 * std::log10(std::max(worst, 1e-300) / fund);
    MESSAGE("C" << 4 + equave << " (" << f0 << " Hz), loop x" << static_cast<int>(kDefaultLoopOversample)
                << ": strongest inharmonic bin " << db << " dB re the fundamental at " << worstHz << " Hz");
    CHECK(db < -60.0);
  }
}
