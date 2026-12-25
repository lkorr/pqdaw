// T1.x-silence (SPEC §7.7): sleeping regions at run time (pq/engine/image_host.h "sleep"), on the image builder of
// the executable (the interpreter in pq_tests_engine; tests/jit/test_jit_silence.cpp compares it with the JIT).
//   - a feed-forward chain (delay line, z1s, a smoothed gain) sleeps once its tail has passed and wakes sample-
//     accurately when its input resumes mid-block: identical to a run that never sleeps;
//   - a feedback chain (combs, a Schroeder allpass, a one-pole) sleeps once its tail is below −120 dBFS: identical to
//     the Shadow run (same decisions, every region still running), within the cut residue of a never-sleeping run;
//   - a param change wakes a sleeping smoother; RtScope clean; the silence reports; AU.dsp (RB-DY M1): a param's ramp
//     keeps awake only the segments that wake on that param;
//   - AQ.23: regions of an oversample factor sleep too; a delay line's history is looked at and cleared a bounded number
//     of frames a block;
//   - CP.7: an LFO sleeps with what it moves, its phase where running would have brought it; a source heard only through
//     closed gains need not be silent;
//   - every patch of the corpus (tests/graph/cases, tests/engine/patches, stdlib): Shadow runs never see a region it
//     would have skipped produce anything but zeros, and sleeping runs equal the Shadow runs.
#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

#include "pq/core/epoch_reclaimer.h"
#include "pq/core/voice_tap.h"
#include "pq/dsp/curve.h"
#include "silence_harness.h"

using namespace silence_test;
namespace fs = std::filesystem;

namespace {

constexpr uint64_t kResume = 64 * 1200 + 17;  // mid-block for 64-frame blocks (and for the irregular pattern)

Input burst() {
  return [](const eng::IoSlot&, bool, bool, uint64_t t) -> float {
    const bool sounding = t < 4800 || (t >= kResume && t < kResume + 3000);
    return sounding ? static_cast<float>(0.7 * std::sin(0.0371 * static_cast<double>(t))) : 0.0f;
  };
}

const char* kFeedForward = R"(
patch FeedForward {
  in    x : audio
  param vol = 0.8 [0..1]
  out   y : audio
  e = delay(x, 30ms, 40ms) * 0.5
  f = x * 0.25 + z1(x) * 0.125 + z1(z1(x)) * 0.0625
  y = gain(e + f, vol, 2ms)
}
)";

const char* kFeedback = R"(
patch Verb {
  in    x : audio
  param fb = 0.7 [0..0.95]
  out   y : audio
  c1 = delay(x + c1 * fb, 7.1ms, 20ms)
  c2 = delay(x + c2 * fb, 9.7ms, 20ms)
  m  = (c1 + c2) * 0.5
  d  = delay(w, 2.3ms, 5ms)
  w  = m + d * 0.5
  a  = d - w * 0.5
  s  = z1(s * 0.9 + a * 0.1)
  y  = x + s
}
)";

uint64_t firstSleepFrame(const Run& r) {
  for (size_t b = 0; b < r.tailsDone.size(); ++b)
    if (r.tailsDone[b]) return r.blockStart[b];
  return ~uint64_t{0};
}

}  // namespace

TEST_CASE("silence: a feed-forward chain sleeps after its tail and wakes sample-accurately (T1.x-silence)") {
  const interp_test::Compiled c = interp_test::compileText(kFeedForward);
  REQUIRE(c.sched.sleep.segments.size() == 1);
  for (const std::vector<uint32_t>& blocks : {std::vector<uint32_t>{64}, std::vector<uint32_t>{64, 37, 1, 100, 13}}) {
    INFO("blocks " << blocks.size());
    const Run on = run(c, eng::SleepMode::On, burst(), 96000, blocks, interp_test::rigImageBuilder());
    const Run off = run(c, eng::SleepMode::Off, burst(), 96000, blocks, interp_test::rigImageBuilder());
    REQUIRE(on.error.empty());
    REQUIRE(off.error.empty());
    CHECK(on.stats.sleeps >= 2);           // after the first burst and after the second
    CHECK(on.stats.wakes >= 1);            // at the resume, mid-block
    CHECK(on.stats.asleepBlocks > 500);
    CHECK(off.stats.sleeps == 0);
    std::string where;
    CHECK_MESSAGE(sameValues(on, off, where), where);  // identical to never sleeping: a feed-forward tail ends exactly
    // The output after the resume is the sound itself (not a block late).
    CHECK(on.out[0][kResume] != 0.0f);
    CHECK(on.out[0][kResume] == off.out[0][kResume]);
    CHECK(on.rtViolations == 0);
    // It sleeps once its tail (the delay line's reach: its 40 ms maximum + 3 frames) has passed after the burst's
    // end, at the next block boundary, not before.
    const uint64_t first = firstSleepFrame(on);
    CHECK(first >= 4800 + 1923);
    CHECK(first <= 4800 + 1923 + 2 * 100);
    // Dormant once asleep with a silent output; never while the tail rings.
    for (size_t b = 0; b < on.dormant.size(); ++b)
      if (on.dormant[b]) CHECK(on.tailsDone[b]);
  }
}

TEST_CASE("silence: a feedback chain sleeps once its tail is below -120 dBFS (T1.x-silence)") {
  const interp_test::Compiled c = interp_test::compileText(kFeedback);
  REQUIRE(c.sched.sleep.segments.size() == 1);
  CHECK(c.sched.sleep.segments[0].feedback);
  const std::vector<uint32_t> blocks{64, 37, 1, 100, 13};
  const Run on = run(c, eng::SleepMode::On, burst(), 130000, blocks, interp_test::rigImageBuilder());
  const Run shadow = run(c, eng::SleepMode::Shadow, burst(), 130000, blocks, interp_test::rigImageBuilder());
  const Run off = run(c, eng::SleepMode::Off, burst(), 130000, blocks, interp_test::rigImageBuilder());
  REQUIRE(on.error.empty());
  REQUIRE(shadow.error.empty());
  CHECK(on.stats.sleeps >= 2);
  CHECK(on.stats.wakes >= 1);
  CHECK(shadow.stats.sleeps == on.stats.sleeps);
  CHECK(shadow.stats.violations == 0);
  std::string where;
  // Skipping is exact: the same decisions and flushes, every region running, give the same samples.
  CHECK_MESSAGE(sameValues(on, shadow, where), where);
  // Against never sleeping: equal until the first cut, then within the cut residue (≤ −120 dBFS).
  const uint64_t first = firstSleepFrame(on);
  REQUIRE(first < kResume);
  for (uint64_t t = 0; t < first; ++t) REQUIRE(on.out[0][t] == off.out[0][t]);
  const double d = maxAbsDiff(on, off);
  MESSAGE("feedback chain: first sleep at frame " << first << ", max |sleeping - never sleeping| " << d);
  CHECK(d <= 4e-6);
  CHECK(on.rtViolations == 0);
}

TEST_CASE("silence: a param change wakes a sleeping smoother; it sleeps again once settled (T1.x-silence)") {
  const interp_test::Compiled c = interp_test::compileText(kFeedForward);
  // vol moves twice while the input is silent and once just before the input resumes.
  auto params = [](uint64_t t, std::vector<float>& p) {
    p[0] = t < 20000 ? 0.8f : t < 40000 ? 0.3f : t < kResume - 100 ? 1.0f : 0.5f;
  };
  const std::vector<uint32_t> blocks{64};
  const Run on = run(c, eng::SleepMode::On, burst(), 96000, blocks, interp_test::rigImageBuilder(), params);
  const Run off = run(c, eng::SleepMode::Off, burst(), 96000, blocks, interp_test::rigImageBuilder(), params);
  REQUIRE(on.error.empty());
  std::string where;
  CHECK_MESSAGE(sameValues(on, off, where), where);
  // Woken by the changes at 20000 and 40000; the one 100 frames before the input resumes wakes it too (the input
  // then finds it awake, its gain still gliding); asleep again after each glide and after the second burst.
  CHECK(on.stats.wakes == 3);
  CHECK(on.stats.sleeps == 4);
}

TEST_CASE("silence: a curve published while everything sleeps wakes what reads it, and the next sound has the new gain") {
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Out {
  in    x : audio
  param vol = 0.5 [0..1]
  out   y : audio
  y = gain(x, curve(vol, 1, 1), 2ms)
}
)");
  REQUIRE(c.sched.sleep.segments.size() == 1);
  auto linear = [](double top) { return pq::dsp::compileCurve(pq::dsp::curvePreset(pq::dsp::CurvePreset::Linear, 0.0, top)); };
  auto render = [&](eng::SleepMode mode, uint64_t publishAt) {
    pq::EpochReclaimer rec{1};
    pq::dsp::CurveSlot slot(linear(1.0));
    const std::vector<const pq::dsp::CurveSlot*> slots{nullptr, &slot};
    eng::Resources res = interp_test::tables().resources;
    res.curves = slots;
    const Before publish = [&](uint64_t t) {
      if (t == publishAt) REQUIRE(slot.publish(linear(0.5), rec));
      return false;
    };
    return run(c, mode, burst(), 90048, {64}, interp_test::rigImageBuilder(), {}, 1024, &res, publish);
  };
  const Run on = render(eng::SleepMode::On, 64 * 600), off = render(eng::SleepMode::Off, 64 * 600);
  const Run never = render(eng::SleepMode::On, ~uint64_t{0});
  REQUIRE(on.error.empty());
  std::string where;
  CHECK_MESSAGE(sameValues(on, off, where), where);
  CHECK(on.stats.wakes == 2);  // the curve, the second burst
  CHECK(never.stats.wakes == 1);
  double worst = 0.0;  // half the gain from the second burst's first sample on: it glided while silent
  for (uint64_t t = kResume; t < kResume + 3000; ++t)
    worst = std::max(worst, std::fabs(static_cast<double>(on.out[0][t]) - 0.5 * never.out[0][t]));
  CHECK(worst < 1e-6);
  CHECK(on.rtViolations == 0);
}

TEST_CASE("silence: corpus — skipped regions would have produced zeros, sleeping equals Shadow (T1.x-silence)") {
  std::vector<fs::path> files = text_util::pqpFiles(text_util::casesDir());
  for (const fs::path& p : text_util::pqpFiles(interp_test::patchesDir())) files.push_back(p);
  const fs::path stdlib = fs::path(PQ_TEST_DATA_DIR).parent_path() / "stdlib";
  for (const auto& e : fs::recursive_directory_iterator(stdlib))
    if (e.path().extension() == ".pqp") files.push_back(e.path());
  std::vector<std::string> skipped;
  uint32_t planned = 0, slept = 0, patches = 0;
  for (const fs::path& path : files)
    for (const interp_test::Compiled& c : interp_test::compileFile(path, 48000.0, skipped)) {
      ++patches;
      if (c.sched.sleep.segments.empty()) continue;
      ++planned;
      INFO(c.file << ":" << c.name);
      const Input in = burstInput(20000 + 17);
      const std::vector<uint32_t> blocks{64, 37, 128};
      const Run shadow = run(c, eng::SleepMode::Shadow, in, 40000, blocks, interp_test::rigImageBuilder());
      const Run on = run(c, eng::SleepMode::On, in, 40000, blocks, interp_test::rigImageBuilder());
      REQUIRE(shadow.error.empty());
      REQUIRE(on.error.empty());
      CHECK(shadow.stats.violations == 0);
      std::string where;
      CHECK_MESSAGE(sameValues(on, shadow, where), where);
      CHECK(on.rtViolations == 0);
      slept += on.stats.sleeps > 0 ? 1u : 0u;
    }
  MESSAGE("corpus: " << patches << " patches, " << planned << " with sleep segments, " << slept << " slept");
  CHECK(planned >= 40);
  CHECK(slept >= 30);
}

TEST_CASE("silence: an svf (EQ.1b) sleeps once its states decay below ε, wakes sample-accurately, a cutoff move while "
          "asleep does not wake it") {
  // A 4-section matched low shelf and a resonant bell in series; the cutoff param moves while the input is silent.
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Eq {
  in    x : audio
  param fc = 800 [20..20000]
  out   y : audio
  s = svf(x, fc, 0.7, 2, 5, 4, 0)
  y = svf(s, 3000, 4, 0.5, 4, 1, 0)
}
)");
  REQUIRE(c.sched.sleep.segments.size() == 1);
  uint32_t decays = 0;
  for (const SleepState& st : c.sched.sleep.states) decays += st.kind == SleepStateKind::Decay ? 1u : 0u;
  CHECK(decays == 2);
  auto params = [](uint64_t t, std::vector<float>& p) { p[0] = t < 30000 ? 800.0f : 2500.0f; };
  const std::vector<uint32_t> blocks{64, 37, 1, 100, 13};
  const Run on = run(c, eng::SleepMode::On, burst(), 130000, blocks, interp_test::rigImageBuilder(), params);
  const Run shadow = run(c, eng::SleepMode::Shadow, burst(), 130000, blocks, interp_test::rigImageBuilder(), params);
  const Run off = run(c, eng::SleepMode::Off, burst(), 130000, blocks, interp_test::rigImageBuilder(), params);
  REQUIRE(on.error.empty());
  REQUIRE(shadow.error.empty());
  CHECK(on.stats.sleeps >= 2);  // after each burst
  CHECK(on.stats.wakes >= 1);   // at the resume, not at the cutoff move (a coefficient)
  CHECK(on.stats.asleepBlocks > 500);
  CHECK(shadow.stats.violations == 0);
  std::string where;
  CHECK_MESSAGE(sameValues(on, shadow, where), where);
  const uint64_t first = firstSleepFrame(on);
  REQUIRE(first < 30000);  // asleep well before the cutoff moves
  for (uint64_t t = 0; t < first; ++t) REQUIRE(on.out[0][t] == off.out[0][t]);
  CHECK(on.out[0][kResume] != 0.0f);
  const double d = maxAbsDiff(on, off);
  MESSAGE("svf chain: first sleep at frame " << first << ", max |sleeping - never sleeping| " << d);
  CHECK(d <= 4e-6);
  CHECK(on.rtViolations == 0);
}

TEST_CASE("silence (AU.dsp, RB-DY M1): a param's ramp keeps awake only the segments that wake on it") {
  // Two segments in one stage: a feedback comb (no waking params) and a smoothed gain (wakes on vol). vol moves while
  // both are silent: the gain's segment wakes for the ramp, the comb's sleeps on (EX.x-fix-settle kept the whole stage
  // awake while any of its ramps moved).
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Two {
  in    a : audio
  in    b : audio
  param fb = 0.5 [0..0.9]
  param vol = 0.5 [0..1]
  out   ya : audio
  out   yb : audio
  d  = delay(a + d * fb, 10ms, 20ms)
  ya = d
  yb = gain(b, vol, 2ms)
}
)");
  REQUIRE(c.sched.sleep.segments.size() == 2);
  REQUIRE(!c.sched.ramps.empty());
  auto params = [](uint64_t t, std::vector<float>& p) {
    p[0] = 0.5f;
    p[1] = t < 30000 ? 0.5f : 0.9f;
  };
  const std::vector<uint32_t> blocks{64};
  const Run on = run(c, eng::SleepMode::On, burst(), 60000, blocks, interp_test::rigImageBuilder(), params);
  const Run shadow = run(c, eng::SleepMode::Shadow, burst(), 60000, blocks, interp_test::rigImageBuilder(), params);
  REQUIRE(on.error.empty());
  std::string where;
  CHECK_MESSAGE(sameValues(on, shadow, where), where);  // a feedback tail: the Shadow run, as the comb tests
  CHECK(on.stats.wakes == 1);   // the gain's segment only
  CHECK(on.stats.sleeps == 3);  // both after the burst, the gain again after its ramp
}

TEST_CASE("silence (CP.4): a delay's segment woken while silent sleeps again without waiting out the delay's reach") {
  // A smoothed gain into a feedback delay of 500 ms reach (≈ 24000 frames): a fresh image's first block (every param
  // changed) and a later vol move wake the segment while its input and its ring are silent. Before CP.4 an awake block
  // counted as loud, so the segment then stayed awake for the ring's whole reach (a project's Delay Tap loop: 5 s at
  // load and after each param move); now what the block wrote is scanned: zeros, asleep again after the ramp.
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Echo {
  in    x : audio
  param vol = 0.5 [0..1]
  out   y : audio
  d = delay(gain(x, vol, 2ms) + d * 0.5, 100ms, 500ms)
  y = d
}
)");
  REQUIRE(c.sched.sleep.segments.size() == 1);
  const Input silent = [](const eng::IoSlot&, bool, bool, uint64_t) { return 0.0f; };
  constexpr uint64_t kMove = 30000;
  auto params = [](uint64_t t, std::vector<float>& p) { p[0] = t < kMove ? 0.5f : 0.9f; };
  const std::vector<uint32_t> blocks{64};
  const Run on = run(c, eng::SleepMode::On, silent, 60000, blocks, interp_test::rigImageBuilder(), params);
  REQUIRE(on.error.empty());
  CHECK(firstSleepFrame(on) <= 2048);  // at load, once the params' ramps (kParamRampSeconds) end: not after the reach
  uint64_t back = ~uint64_t{0};          // woken by the move, asleep again once its ramp ends
  for (size_t b = 0; b < on.tailsDone.size(); ++b)
    if (on.blockStart[b] > kMove && on.tailsDone[b]) {
      back = on.blockStart[b];
      break;
    }
  CHECK(on.stats.wakes == 1);
  CHECK(back <= kMove + 2048);
  // With sound: a burst still rings out (what an awake block writes loud, the scan finds), and sleeping equals the
  // Shadow run.
  const Run loudOn = run(c, eng::SleepMode::On, burst(), 130000, blocks, interp_test::rigImageBuilder(), params);
  const Run loudShadow = run(c, eng::SleepMode::Shadow, burst(), 130000, blocks, interp_test::rigImageBuilder(), params);
  REQUIRE(loudOn.error.empty());
  CHECK(loudShadow.stats.violations == 0);
  std::string where;
  CHECK_MESSAGE(sameValues(loudOn, loudShadow, where), where);
  CHECK(firstSleepFrame(loudOn) > 4800 + 24000);  // the echo decays below ε, then the reach passes
}

TEST_CASE("silence (AQ.8): a filter swept by an LFO and by its input's envelope sleeps with its input, and so does what an "
          "LFO scales") {
  const std::vector<uint32_t> blocks{64, 37, 1, 100, 13};
  for (const SweptPatch& p : kSweptPatches) {
    CAPTURE(std::string(p.name));
    const interp_test::Compiled c = interp_test::compileText(p.text);
    const Run on = run(c, eng::SleepMode::On, burst(), 130000, blocks, interp_test::rigImageBuilder());
    const Run shadow = run(c, eng::SleepMode::Shadow, burst(), 130000, blocks, interp_test::rigImageBuilder());
    const Run off = run(c, eng::SleepMode::Off, burst(), 130000, blocks, interp_test::rigImageBuilder());
    REQUIRE(on.error.empty());
    REQUIRE(shadow.error.empty());
    CHECK(on.stats.sleeps >= 2);  // after each burst
    CHECK(on.stats.wakes >= 1);
    CHECK(on.stats.asleepBlocks > 500);
    CHECK(shadow.stats.violations == 0);
    // (Not bit for bit: a moving filter designs its first frame after a sleep exactly and interpolates from other frames
    // than one that ran on; never at a cutoff of before the sleep.)
    CHECK(maxAbsDiff(on, shadow) <= 1e-6);
    CHECK(on.out[0][kResume + 64] != 0.0f);
    CHECK(maxAbsDiff(on, off) <= 4e-6);
    CHECK(on.rtViolations == 0);
  }
}

TEST_CASE("silence (AQ.23): an oversampled region sleeps with its converters and wakes with its input") {
  const std::vector<uint32_t> blocks{64, 37, 1, 100, 13};
  for (const SweptPatch& p : kOversampledPatches) {
    CAPTURE(std::string(p.name));
    const interp_test::Compiled c = interp_test::compileText(p.text);
    const Run on = run(c, eng::SleepMode::On, burst(), 130000, blocks, interp_test::rigImageBuilder());
    const Run shadow = run(c, eng::SleepMode::Shadow, burst(), 130000, blocks, interp_test::rigImageBuilder());
    const Run off = run(c, eng::SleepMode::Off, burst(), 130000, blocks, interp_test::rigImageBuilder());
    REQUIRE(on.error.empty());
    REQUIRE(shadow.error.empty());
    CHECK(on.stats.sleeps >= 2);  // after each burst
    CHECK(on.stats.wakes >= 1);
    CHECK(on.stats.asleepBlocks > 500);
    CHECK(shadow.stats.sleeps == on.stats.sleeps);
    CHECK(shadow.stats.violations == 0);
    std::string where;
    CHECK_MESSAGE(sameValues(on, shadow, where), where);  // what is skipped would have been silence
    const uint64_t first = firstSleepFrame(on);
    REQUIRE(first < kResume);
    for (uint64_t t = 0; t < first; ++t) REQUIRE(on.out[0][t] == off.out[0][t]);
    float back = 0.0f;  // the second burst, after the loop's delay and the converters'
    for (uint64_t t = kResume; t < kResume + 2400; ++t) back = std::max(back, std::fabs(on.out[0][t]));
    CHECK(back > 0.01f);
    CHECK(maxAbsDiff(on, off) <= 4e-6);
    CHECK(on.rtViolations == 0);
  }
}

TEST_CASE("silence (AQ.23): a long delay line is looked at and cleared over several blocks, never all at once") {
  // Half a second at 8x: 192003 frames of history. Before, the first look of an image, and the first one after a sound
  // that lasted as long as the line, scanned all of it in one block of the audio thread, and the flush cleared it in one
  // (5 s of it: milliseconds).
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Echo {
  in    x : audio
  out   y : audio
  oversample(8) {
    d = delay(x + d * 0.25, 20ms, 500ms)
  }
  y = d
}
)");
  REQUIRE(c.sched.sleep.segments.size() == 1);
  constexpr uint32_t kReach = 192000 + 3, kLook = 8192, kFlush = 32768;
  REQUIRE(c.sched.sleep.segments[0].tailFrames == kReach);
  const std::vector<uint32_t> blocks{64};
  // Silent from the start: asleep once the (empty) history has been looked at.
  const Input silent = [](const eng::IoSlot&, bool, bool, uint64_t) { return 0.0f; };
  const Run empty = run(c, eng::SleepMode::On, silent, 8192, blocks, interp_test::rigImageBuilder());
  REQUIRE(empty.error.empty());
  CHECK(empty.stats.delayWork > 0);
  CHECK(empty.stats.delayWork <= kLook + 2 * 64 * 8);
  CHECK(firstSleepFrame(empty) <= 64 * (kReach / kLook + 2));
  // Sound for longer than the line, then silence: it rings out, the reach passes, and its residue is cleared in parts.
  const uint64_t end = 30000;
  auto until = [end](uint64_t resume) -> Input {
    return [end, resume](const eng::IoSlot&, bool, bool, uint64_t t) {
      return t < end || t >= resume ? static_cast<float>(0.7 * std::sin(0.0371 * static_cast<double>(t))) : 0.0f;
    };
  };
  const Run on = run(c, eng::SleepMode::On, until(~uint64_t{0}), 90000, blocks, interp_test::rigImageBuilder());
  const Run shadow = run(c, eng::SleepMode::Shadow, until(~uint64_t{0}), 90000, blocks, interp_test::rigImageBuilder());
  REQUIRE(on.error.empty());
  CHECK(on.stats.delayWork == kFlush);  // (the flush's part of a block)
  CHECK(on.stats.sleeps == 1);
  CHECK(on.stats.flushes >= 1);
  CHECK(shadow.stats.violations == 0);
  std::string where;
  CHECK_MESSAGE(sameValues(on, shadow, where), where);
  const uint64_t asleep = firstSleepFrame(on);
  CHECK(asleep > end + 24000);  // the line's reach after the last sound > ε
  CHECK(asleep < end + 24000 + 24000);
  // Woken while the clearing is still under way: what is left of the residue is ≤ ε.
  const uint64_t resume = asleep + 3 * 64 + 5;
  const Run woken = run(c, eng::SleepMode::On, until(resume), asleep + 30000, blocks, interp_test::rigImageBuilder());
  const Run off = run(c, eng::SleepMode::Off, until(resume), asleep + 30000, blocks, interp_test::rigImageBuilder());
  REQUIRE(woken.error.empty());
  CHECK(woken.stats.wakes == 1);
  CHECK(maxAbsDiff(woken, off) <= 1e-7);
  CHECK(woken.rtViolations == 0);
}

TEST_CASE("silence (AQ.23): the work on delay lines is bounded per segment, and gets done at any block and factor") {
  // Twelve lines of 100 ms at 8x share the bound of a block; a segment that has to run from its flushed state (a follower
  // on a constant) clears its line while it runs on, here at 16x in blocks of 1024 frames: 16384 ring frames written a block.
  std::string many = "patch Many {\n  in  x : audio\n  out y : audio\n  oversample(8) {\n";
  for (int k = 0; k < 12; ++k)
    many += "    d" + std::to_string(k) + " = delay(x + d" + std::to_string(k) + " * 0.3, " + std::to_string(11 + 7 * k) + "ms, 100ms)\n";
  many += "  }\n  y = d0";
  for (int k = 1; k < 12; ++k) many += " + d" + std::to_string(k);
  many += "\n}\n";
  const char* settle = R"(
patch Settle {
  in    x : audio
  param level = 0.4 [0..1]
  out   y : audio
  oversample(16) {
    d = delay(x + d * 0.25, 20ms, 60ms)
  }
  y = d * follow(level + d, 5ms, 20ms)
}
)";
  const auto ring = [](const eng::IoSlot&, bool, bool, uint64_t t) {
    return t < 12000 ? static_cast<float>(0.7 * std::sin(0.0371 * static_cast<double>(t))) : 0.0f;
  };
  for (const auto& [text, block] : {std::pair{many, 128u}, std::pair{std::string(settle), 1024u}}) {
    CAPTURE(block);
    const interp_test::Compiled c = interp_test::compileText(text);
    REQUIRE(c.sched.sleep.segments.size() >= 1);
    const Run on = run(c, eng::SleepMode::On, ring, 96 * 1024, {block}, interp_test::rigImageBuilder());
    const Run shadow = run(c, eng::SleepMode::Shadow, ring, 96 * 1024, {block}, interp_test::rigImageBuilder());
    REQUIRE(on.error.empty());
    CHECK(on.stats.sleeps >= 1);
    CHECK(on.stats.asleepBlocks > 0);
    CHECK(on.stats.delayWork <= 32768 + 12 * 2 * 1024 * 16);
    if (block == 128) CHECK(on.stats.delayWork <= 32768);  // (asleep: the bound alone; its looks take less)
    CHECK(shadow.stats.violations == 0);
    std::string where;
    CHECK_MESSAGE(sameValues(on, shadow, where), where);
    CHECK(on.rtViolations == 0);
  }
}

TEST_CASE("silence (AQ.8): an effect of two channels keeps running while one of them sounds") {
  // The left input falls silent, the right one is a tone that never does. The plan asked only for the left one: the
  // effect slept, and the right channel with it.
  for (const char* fx : {"d = widen(x, n, 0.5)\n  y = d.right", "d = side_band(x, n, 200, 8000)\n  y = d.right", "y = transient(x, n, 0.5)",
                         "d = level_gain(x, n, above: -30, aboveSlope: -0.5, below: -40, belowSlope: 0.5)\n  y = d.right",
                         "d = crossover(x, n, bands: 2, slope: 12, f1: 1000, f2: 2000, f3: 4000, f4: 8000)\n  y = channel(d, 1)"}) {
    CAPTURE(std::string(fx));
    const interp_test::Compiled c = interp_test::compileText(std::string("patch Two {\n  in  x : audio\n  out y : audio\n"
                                                                         "  n = sine(phasor(440Hz))\n  ") + fx + "\n}\n");
    const Run on = run(c, eng::SleepMode::On, burst(), 60000, {64}, interp_test::rigImageBuilder());
    const Run off = run(c, eng::SleepMode::Off, burst(), 60000, {64}, interp_test::rigImageBuilder());
    REQUIRE(on.error.empty());
    std::string where;
    CHECK_MESSAGE(sameValues(on, off, where), where);
  }
}

namespace {
// The newest `n` frames of a ring.
std::vector<float> newest(const pq::TapRing& r, uint32_t n) {
  std::vector<float> x(n);
  const uint64_t w = r.written();
  if (w < n || r.read(0, w - n, n, x.data()) != n) return {};
  return x;
}
}  // namespace

TEST_CASE("silence (AQ.8): a display keeps nothing awake unless somebody looks; looked at, it goes on at what silence gives, "
          "follows a param, and stays awake while an LFO moves it") {
  // A driven knob's ring: an offset (a param) and the input's envelope move a cutoff. At rest it is offset / 2.
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Knob {
  in    x : audio
  param offset = 0.25 [0..1]
  out   y : audio
  moved = offset * 0.5 + 0.1 * follow(abs(x), 5ms, 20ms)
  t = trace_tap(1, moved)
  y = svf(x, 500 + 1000 * moved, 0.7, 1, mode: 0, stages: 1)
}
)");
  constexpr uint64_t kMove = 60000, kEnd = 70000;
  constexpr uint32_t kCap = 1u << 17;
  auto params = [](uint64_t t, std::vector<float>& p) { p[0] = t < kMove ? 0.25f : 0.75f; };
  auto play = [&](pq::TapRing& ring, uint64_t frames, const Before& before) {
    std::vector<pq::TapRing*> rings = {nullptr, &ring};
    eng::Resources res = interp_test::tables().resources;
    res.signalTaps = rings;
    const Run r = run(c, eng::SleepMode::On, burst(), frames, {64}, interp_test::rigImageBuilder(), params, 1024, &res, before);
    REQUIRE(r.error.empty());
    CHECK(r.rtViolations == 0);
    return r;
  };
  pq::TapRing unseen(1, kCap, 1024), seen(1, kCap, 1024), late(1, kCap, 1024);
  const Run a = play(unseen, kEnd, {});
  CHECK(unseen.written() == 0);
  CHECK(a.stats.sleeps == 1);
  seen.addReader();
  const Run b = play(seen, kEnd, {});
  std::string where;
  CHECK_MESSAGE(sameValues(a, b, where), where);  // looking changes nothing heard
  CHECK(seen.written() == kEnd);
  CHECK(b.stats.sleeps >= 2);  // asleep after the burst and again after the move
  std::vector<float> all(kEnd);
  REQUIRE(seen.read(0, 0, kEnd, all.data()) == kEnd);
  float peak = 0.0f;
  for (uint32_t t = 0; t < 4800; ++t) peak = std::max(peak, all[t]);
  CHECK(peak > 0.15f);                                   // the envelope moved it
  CHECK(all[kMove - 1] == doctest::Approx(0.125));       // silence: the offset alone, not 0
  CHECK(all[kEnd - 1] == doctest::Approx(0.375));        // the param moved while it slept
  // Somebody begins to look while all of it sleeps: its segment runs one block, the ring stands at the offset.
  const Run d = play(late, 50048, [&](uint64_t t) {
    if (t != 49984) return false;
    late.addReader();
    return true;
  });
  CHECK(d.stats.asleepBlocks > 0);
  const std::vector<float> n = newest(late, 32);
  REQUIRE(n.size() == 32);
  CHECK(n.back() == doctest::Approx(0.125));
  // An LFO moves it: while somebody looks the ring shows it in silence too. Alone, it and the ring run outside the filter's
  // segment, which sleeps either way; with the input's envelope added, the sum is the segment's: awake while somebody
  // looks, asleep while nobody does.
  const std::string lfo = "0.5 * sine(phasor(10Hz))";
  for (const bool envelope : {false, true})
    for (const bool looked : {false, true}) {
      CAPTURE(envelope);
      CAPTURE(looked);
      const interp_test::Compiled m = interp_test::compileText(
          "patch Knob {\n  in    x : audio\n  out   y : audio\n  moved = " + lfo +
          (envelope ? " + 0.1 * follow(abs(x), 5ms, 20ms)" : "") +
          "\n  t = trace_tap(1, moved)\n  y = svf(x, 1000 + 500 * moved, 0.7, 1, mode: 0, stages: 1)\n}\n");
      pq::TapRing ring(1, kCap, 1024);
      if (looked) ring.addReader();
      std::vector<pq::TapRing*> rings = {nullptr, &ring};
      eng::Resources res = interp_test::tables().resources;
      res.signalTaps = rings;
      const Run r = run(m, eng::SleepMode::On, burst(), kEnd, {64}, interp_test::rigImageBuilder(), {}, 1024, &res);
      REQUIRE(r.error.empty());
      CAPTURE(r.stats.asleepBlocks);
      CHECK((r.stats.asleepBlocks > 500) == !(looked && envelope));
      const std::vector<float> x = newest(ring, 9600);
      REQUIRE(x.empty() == !looked);
      if (looked) CHECK(*std::max_element(x.begin(), x.end()) - *std::min_element(x.begin(), x.end()) > 0.95f);
    }
}

namespace {
// Slot 0 sounds in two bursts (burst()), every other one always.
Input burstAndTone() {
  return [first = burst()](const eng::IoSlot& sl, bool b, bool p, uint64_t t) -> float {
    return sl.ordinal == 0 ? first(sl, b, p, t) : static_cast<float>(0.5 * std::sin(0.05 * static_cast<double>(t) + 0.3));
  };
}
bool dormantAt(const Run& r, uint64_t t) {
  size_t b = 0;
  while (b + 1 < r.blockStart.size() && r.blockStart[b + 1] <= t) ++b;
  return r.dormant[b] != 0;
}
}  // namespace

TEST_CASE("silence (CP.7): an LFO sleeps with what it moves; its phase goes on, and a new rate takes hold in the same block") {
  // Nothing here has a memory that sleep cuts: the runs are equal sample for sample, over sleeps of irregular blocks and a
  // rate that is turned while everything sleeps.
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Trem {
  in    x : audio
  param rate = 3 [0.1..5000]
  out   y : audio
  a = sine(phasor(rate))
  b = sine_hz(0.77 * rate + 1)
  y = x * (0.5 + 0.3 * a + 0.2 * b * a)
}
)");
  auto params = [](uint64_t t, std::vector<float>& p) { p[0] = t < 30000 ? 3.0f : t < 50000 ? 1234.5f : 7.0f; };
  const std::vector<uint32_t> blocks{64, 37, 1, 100, 13};
  const Run on = run(c, eng::SleepMode::On, burst(), 130000, blocks, interp_test::rigImageBuilder(), params);
  const Run off = run(c, eng::SleepMode::Off, burst(), 130000, blocks, interp_test::rigImageBuilder(), params);
  const Run shadow = run(c, eng::SleepMode::Shadow, burst(), 130000, blocks, interp_test::rigImageBuilder(), params);
  REQUIRE(on.error.empty());
  std::string where;
  CHECK_MESSAGE(sameValues(on, off, where), where);
  CHECK(shadow.stats.violations == 0);
  CHECK(on.rtViolations == 0);
  CHECK(dormantAt(on, 20000));
  CHECK(dormantAt(on, 40000));
  CHECK(dormantAt(on, 70000));
  CHECK(dormantAt(on, 129000));
  CHECK_FALSE(dormantAt(on, 2000));
  CHECK_FALSE(dormantAt(on, kResume + 100));
}

TEST_CASE("silence (CP.7): LFOs whose computed rates lie in reused buffers go on in silence as if they ran") {
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Three {
  in    x : audio
  param rate = 5 [0.1..20]
  out   y : audio
  a = sine_hz(2 + tanh(0.3 * rate))
  b = sine_hz(1 + tanh(0.7 * rate + 1))
  d = sine_hz(3 * tanh(0.9 * rate - 2) + 4)
  t = trace_tap(1, 0.5 * rate)
  y = x * (1 + 0.3 * a + 0.2 * b + 0.1 * d)
}
)");
  bool reused = false;  // (the tap makes the control ops share buffers: tests/graph/test_sleep_plan.cpp)
  for (const auto& st : c.sched.sleep.states) {
    if (st.kind != pq::graph::SleepStateKind::Phase) continue;
    const auto& hz = c.sched.operands[c.sched.ops[st.op].firstOperand];
    uint32_t writes = 0;
    for (const auto& op : c.sched.ops)
      for (const auto& o : c.sched.outputsOf(op)) writes += o.kind == hz.kind && o.index == hz.index ? 1u : 0u;
    reused = reused || writes > 1;
  }
  REQUIRE(reused);
  pq::TapRing ring(1, 4096, 1024);  // (nobody looks)
  std::vector<pq::TapRing*> rings = {nullptr, &ring};
  eng::Resources res = interp_test::tables().resources;
  res.signalTaps = rings;
  auto params = [](uint64_t t, std::vector<float>& p) { p[0] = t < 30000 ? 0.5f : t < 50000 ? 1.5f : 2.5f; };
  const Run on = run(c, eng::SleepMode::On, burst(), 130000, {64, 37, 1, 100}, interp_test::rigImageBuilder(), params, 1024, &res);
  const Run off = run(c, eng::SleepMode::Off, burst(), 130000, {64, 37, 1, 100}, interp_test::rigImageBuilder(), params, 1024, &res);
  REQUIRE(on.error.empty());
  std::string where;
  CHECK_MESSAGE(sameValues(on, off, where), where);
  CHECK(on.rtViolations == 0);
  for (const uint64_t t : {uint64_t{20000}, uint64_t{40000}, uint64_t{70000}, uint64_t{129000}}) CHECK(dormantAt(on, t));
}

TEST_CASE("silence (CP.7): two effects that share an LFO sleep each on its own; it runs while one of them does") {
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Two {
  in    x : audio
  in    n : audio
  out   y : audio
  out   z : audio
  lfo = sine(phasor(3Hz))
  d = delay(x * (0.5 + 0.5 * lfo) + d * 0.3, 5ms, 10ms)
  e = delay(n * (0.5 - 0.5 * lfo) + e * 0.3, 7ms, 10ms)
  y = d
  z = e
}
)");
  const Run on = run(c, eng::SleepMode::On, burstAndTone(), 100000, {64, 37}, interp_test::rigImageBuilder());
  const Run off = run(c, eng::SleepMode::Off, burstAndTone(), 100000, {64, 37}, interp_test::rigImageBuilder());
  REQUIRE(on.error.empty());
  bool same = true;
  for (size_t f = 0; f < on.out[1].size(); ++f) same = same && on.out[1][f] == off.out[1][f];
  CHECK(same);                         // z: the LFO ran on for it
  CHECK(maxAbsDiff(on, off) <= 4e-6);  // y: its tail is cut under the epsilon
  CHECK(on.stats.asleepBlocks > 1000);  // y's
  CHECK_FALSE(dormantAt(on, 70000));
}

TEST_CASE("silence (CP.7): the face of an LFO keeps it running while somebody looks, and only then") {
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Face {
  in    x : audio
  out   y : audio
  p = phasor(3Hz)
  t = voice_tap(p, 0)
  y = x * sine(p)
}
)");
  pq::VoiceTap tap(pq::VoiceTapConfig{1, 64, 8});
  std::vector<pq::VoiceTap*> taps = {&tap};
  eng::Resources res = interp_test::tables().resources;
  res.voiceTaps = taps;
  constexpr uint64_t kLook = 64 * 400, kAway = 64 * 600;
  const Run on = run(c, eng::SleepMode::On, burst(), 64 * 1000, {64}, interp_test::rigImageBuilder(), {}, 1024, &res, [&](uint64_t t) {
    if (t == kLook) tap.addReader();
    if (t == kAway) tap.removeReader();
    return t == kLook;
  });
  REQUIRE(on.error.empty());
  CHECK(dormantAt(on, kLook - 64));
  CHECK_FALSE(dormantAt(on, kLook));
  CHECK_FALSE(dormantAt(on, kAway - 64));
  CHECK(dormantAt(on, kAway + 64 * 8));
  const uint64_t records = tap.written(0);
  CHECK(records >= 199);
  CHECK(records <= 200);
  pq::VoiceTapRecord r;  // the phase is where it would be without the sleep before
  REQUIRE(tap.read(0, records - 1, r));
  double at = 3.0 / 48000.0 * static_cast<double>(kAway - 64 + 56);  // the last block's last sample
  at -= std::floor(at);
  CHECK(static_cast<double>(r.sample[7][0]) == doctest::Approx(at).epsilon(0.002));
}

TEST_CASE("silence (CP.7): what is heard only through closed gains sleeps although it sounds, and wakes as a gain opens") {
  // A Return whose sends are all turned down: two inputs, one through a gain, one mixed in.
  const interp_test::Compiled c = interp_test::compileText(R"(
patch Return {
  in    u : audio
  in    v : audio
  param a = 0 [0..1]
  param b = 0 [0..1]
  out   y : audio
  s = gain(u, a, 5ms) + gain(v, b, 5ms)
  d = delay(s + d * 0.4, 7ms, 20ms)
  y = d + s
}
)");
  constexpr uint64_t kOpen = 64 * 700, kShut = 64 * 800, kEnd = 64 * 2000;
  const Input tones = [](const eng::IoSlot& sl, bool, bool, uint64_t t) {
    return static_cast<float>(0.4 * std::sin(0.05 * static_cast<double>(t) * (1 + sl.ordinal) + 0.3));
  };
  auto params = [](uint64_t t, std::vector<float>& p) {
    p[0] = t >= kOpen && t < kShut ? 0.8f : 0.0f;
    p[1] = 0.0f;
  };
  const Run on = run(c, eng::SleepMode::On, tones, kEnd, {64}, interp_test::rigImageBuilder(), params);
  const Run off = run(c, eng::SleepMode::Off, tones, kEnd, {64}, interp_test::rigImageBuilder(), params);
  const Run shadow = run(c, eng::SleepMode::Shadow, tones, kEnd, {64}, interp_test::rigImageBuilder(), params);
  REQUIRE(on.error.empty());
  CHECK(shadow.stats.violations == 0);
  CHECK(on.rtViolations == 0);
  CHECK(dormantAt(on, kOpen - 64));
  CHECK_FALSE(dormantAt(on, kOpen));
  CHECK_FALSE(dormantAt(on, kShut + 64));
  CHECK(dormantAt(on, kEnd - 64));
  std::string where;
  CHECK_MESSAGE(sameValues(on, shadow, where), where);
  CHECK(maxAbsDiff(on, off) <= 4e-6);  // the tail's cut
  bool same = true;
  for (uint64_t t = 0; t < kShut; ++t) same = same && on.out[0][t] == off.out[0][t];
  CHECK(same);  // the opening gain's first samples included
  CHECK(std::fabs(on.out[0][kOpen + 63]) > 0.001f);
  // Heard in another way as well, the input counts as before.
  const interp_test::Compiled open = interp_test::compileText(R"(
patch Dry {
  in    u : audio
  param a = 0 [0..1]
  out   y : audio
  y = z1(gain(u, a, 5ms) + u * 0.5)
}
)");
  const Run dry = run(open, eng::SleepMode::On, tones, 64 * 300, {64}, interp_test::rigImageBuilder());
  CHECK(dry.stats.asleepBlocks == 0);
}

TEST_CASE("silence (VS.47): a lane that stops while nothing sounds is seen to stop before the image is skipped: its next change is one after a rest") {
  // What only scales the input or sets a coefficient wakes nothing, and a ramp of a lane that moves ends with every call. An image that is
  // dormant right after the last change is not run in the next block, and the ramp would take the next change, whenever it comes, for the
  // lane's next point.
  constexpr uint64_t kMoves = 100, kRests = 200, kAgain = 210, kEnd = 260;  // blocks
  const auto params = [](uint64_t t, std::vector<float>& p) {
    const uint64_t b = t / 64;
    const uint64_t steps = b < kMoves ? 0 : b < kRests ? b - kMoves + 1 : b < kAgain ? kRests - kMoves : b - kAgain + 1 + kRests - kMoves;
    p[0] = 500.0f + 20.0f * static_cast<float>(steps);
  };
  const Input sound = [](const eng::IoSlot&, bool, bool, uint64_t t) {
    return t < 64 * kAgain ? 0.0f : static_cast<float>(0.7 * std::sin(0.31 * static_cast<double>(t - 64 * kAgain) + 1.0));
  };
  const auto once = [](uint64_t t, std::vector<float>& p) { p[0] = t < 1024 * 20 ? 500.0f : 900.0f; };
  const Input silent = [](const eng::IoSlot&, bool, bool, uint64_t) { return 0.0f; };
  for (const bool filter : {false, true}) {
    CAPTURE(filter);
    const interp_test::Compiled c = interp_test::compileText(std::string(R"(
patch Swept {
  in    x : audio
  param v = 500 [20..20000]
  out   y : audio
  y = )") + (filter ? "svf(x, v, 0.7, 1, mode: 0, stages: 1)" : "z1(x * v)") + "\n}\n");
    REQUIRE(!c.sched.ramps.empty());
    const Run on = run(c, eng::SleepMode::On, sound, 64 * kEnd, {64}, interp_test::rigImageBuilder(), params, 1024, nullptr, {}, true);
    const Run off = run(c, eng::SleepMode::Off, sound, 64 * kEnd, {64}, interp_test::rigImageBuilder(), params);
    REQUIRE(on.error.empty());
    REQUIRE(off.error.empty());
    std::string where;
    const double d = maxAbsDiff(on, off);
    MESSAGE(std::string(filter ? "filter" : "level") << ": max |skipped - never skipped| " << d);
    if (!filter) CHECK_MESSAGE(sameValues(on, off, where), where);
    CHECK(d <= 1e-6);  // (a filter that slept takes up its glide anew: 1.2e-7, also with ramps of 20 ms. With the wrong ramp: 0.035)
    CHECK(std::fabs(on.out[0][64 * kAgain + 63]) > 0.001f);
    CHECK(dormantAt(on, 64 * (kMoves - 1)));
    CHECK_FALSE(dormantAt(on, 64 * (kRests - 1)));  // it waits for one more call,
    CHECK(dormantAt(on, 64 * (kRests + 1)));        // and no longer
    CHECK(on.rtViolations == 0);
    // A block as long as a ramp is the last one in which the ramps run: the image falls asleep all the same.
    const Run big = run(c, eng::SleepMode::On, silent, 1024 * 40, {1024}, interp_test::rigImageBuilder(), once);
    REQUIRE(big.error.empty());
    CHECK(dormantAt(big, 1024 * 19));
    CHECK(dormantAt(big, 1024 * 22));
  }
}
