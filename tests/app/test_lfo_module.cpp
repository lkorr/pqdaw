// LF.1: the LFO module (pq/document/modules.h "LFO") through the real lowering and the link, every block under RtScope
// (dynamics_fixture.h render; the chaos pool of the test main). The LFO sits off the path of a MIDI track; its output
// is cabled (Raw) into a probe group on the path whose Out is that value on both channels.
//   shapes     the five periodic shapes (free, 1.5 Hz, Depth 0.5, Offset 0.25, Phase 1/8) against their formulas
//   random     Random holds one value per cycle, changing only at the wraps; Wander glides (no step) between draws
//   sync       a synced sine at 1/4, 1/8T and 1/8D has the period of the note value at 120 BPM (song-locked phase)
//   jitter     a bounded, gliding deviation of at most Jitter · Depth; at 0 nothing of it is compiled
//   smooth     a square through Smooth 50 % at 2 Hz: a one-pole of 0.05 s (63 % after 2400 frames); at 0 not compiled
//   hold       Hold (automated on at beat 1) freezes the output where it was, free and synced
//   retrigger  Bar restarts the phase at the bar (free and synced); Note at each note-on
//   CPU        what each control costs: the atoms of the optimised program (structural switches compile nothing)
//   audio      LF.3: Range Audio — a 1 kHz sine's period; 5 kHz Saw / Square aliases > 10 dB under a naive wave's
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include "../golden/golden_audio.h"
#include "../support/blocks.h"
#include "../support/knob_positions.h"
#include "dynamics_fixture.h"
#include "playback_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/modules_effects.h"
#include "pq/document/store.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

namespace {

constexpr double kTwoPi = 6.283185307179586;

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
  return *e;
}

// A group whose Out is 0 + (what is cabled into its `add` block, input b) on both channels.
BlockSet probeBlocks(IdSource& ids) {
  SourceKit k(ids);
  const SourceKit::Ref x = k.op("add", {{"a", k.V(0.0)}});
  return k.finish(x, x);
}

// The LFO off the path of a MIDI track (notes at `notes`), its output cabled into the probe on the path.
struct Rig : NoteRig {
  explicit Rig(const std::vector<std::pair<Ticks, Ticks>>& notes = {}) : NoteRig("lfo", notes, ops::kOffPath) {
    const DeviceId probe = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, probeBlocks(store.ids()))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), probe, 1));
    DeviceId add;
    for (const Device* d : groupMembers(findTrackPtr(*store.current(), track)->devices, probe))
      if (d->patch == std::string(kAtomDevicePrefix) + "add") add = d->id;
    REQUIRE(add.valid());
    run(store, ops::connectWire(*store.current(), store.ids(), mod, "y", add, "b"));
  }
  std::vector<float> out(uint32_t frames, bool jit = false) {
    const golden::Channels c = render(store.current(), frames, jit);
    CHECK(c[0] == c[1]);
    return c[0];
  }
  // An automation lane on value block `name`: `points` (tick, value in its units).
  void automate(std::string_view name, std::vector<std::pair<Ticks, double>> points) {
    const DeviceId v = test_blocks::member(*store.current(), mod, name);
    REQUIRE(v.valid());
    auto l = std::make_shared<AutomationLane>();
    l->id = store.ids().lane();
    l->param = ParamRef::device(v, kValueParam);
    l->paramName = std::string(kValueParam);
    for (const auto& [tick, value] : points) l->points.push_back(Breakpoint{tick, static_cast<float>(value), 0.0f, store.ids().breakpoint()});
    knob_positions::lanePositions(*store.current(), l->param, l->paramName, l->points, library());
    REQUIRE(store.dispatch(AddAutomationLane{track, l}).ok());
  }
};

double frac(double x) { return x - std::floor(x); }

// The unit shapes at phase p (the module's formulas).
double shapeAt(int shape, double p) {
  switch (shape) {
    case 0: return std::sin(kTwoPi * frac(p));
    case 1: return 4.0 * std::fabs(frac(p + 0.75) - 0.5) - 1.0;
    case 2: return 2.0 * frac(p + 0.5) - 1.0;
    case 3: return 1.0 - 2.0 * frac(p + 0.5);
    default: return 1.0 - 2.0 * std::floor(2.0 * frac(p));
  }
}
// Whether phase p is within `eps` of one of the shape's jumps (Saw: 1/2; Square: 0 and 1/2).
bool nearJump(int shape, double p, double eps) {
  const double u = frac(p);
  auto near = [&](double at) { return std::fabs(u - at) < eps || std::fabs(u - at - 1.0) < eps || std::fabs(u - at + 1.0) < eps; };
  if (shape == 2 || shape == 3) return near(0.5);
  if (shape == 4) return near(0.0) || near(0.5);
  return false;
}

// The largest |out[n] − want(n + k)| over [from, to), at the best lag k in −2 … 2 (the phasor's and the trigger's frame
// conventions), skipping the frames `skip` names. (Checks start at kSettle: the track's output fades in over its first
// ~1000 frames when the render starts.)
template <class Want, class Skip>
double bestError(const std::vector<float>& out, size_t from, size_t to, Want want, Skip skip, int* lag = nullptr, int range = 2) {
  double best = 1e30;
  for (int k = -range; k <= range; ++k) {
    double e = 0.0;
    for (size_t n = from; n < std::min(to, out.size()); ++n) {
      const double at = static_cast<double>(n) + k;
      if (skip(at)) continue;
      e = std::max(e, std::fabs(static_cast<double>(out[n]) - want(at)));
    }
    if (e < best) {
      best = e;
      if (lag != nullptr) *lag = k;
    }
  }
  return best;
}

constexpr size_t kSettle = 4800;

int countOf(const Snapshot& s, const char* atom) {
  const std::map<std::string, int> m = atomsOf(s);
  const auto it = m.find(atom);
  return it == m.end() ? 0 : it->second;
}

}  // namespace

TEST_CASE("LF.1 shapes: Sine, Triangle, Saw Up, Saw Down, Square (free 1.5 Hz, Depth 0.5, Offset 0.25, Phase 1/8)") {
  Rig r;
  r.set("Rate", 1.5);
  r.set("Depth", 0.5);
  r.set("Offset", 0.25);
  r.set("Phase", 0.125);
  for (int shape = 0; shape < 5; ++shape) {
    CAPTURE(shape);
    r.set("Shape", shape);
    const std::vector<float> out = r.out(48000);
    const double hz = 1.5 / kRate;
    int lag = 0;
    const double e = bestError(
        out, kSettle, out.size(), [&](double n) { return 0.25 + 0.5 * shapeAt(shape, n * hz + 0.125); },
        [&](double n) { return nearJump(shape, n * hz + 0.125, 3.0 * hz); }, &lag);
    MESSAGE("shape " << shape << ": max error " << e << " at lag " << lag);
    CHECK(e < 2e-4);
    if (shape != 4) CHECK(std::abs(lag) <= 1);  // (a square matches at any lag away from its jumps)
    const auto [lo, hi] = std::minmax_element(out.begin(), out.end());
    CHECK(*lo >= -0.25f - 1e-4f);
    CHECK(*hi <= 0.75f + 1e-4f);
  }
}

TEST_CASE("LF.1 Random holds one value per cycle (changing only at the wraps); Wander glides between its draws") {
  Rig r;
  r.set("Rate", 8.0);  // a cycle is 6000 frames
  r.set("Depth", 0.5);
  r.set("Shape", 5.0);
  const std::vector<float> s = r.out(48000);
  int jumps = 0;
  for (size_t n = kSettle; n < s.size(); ++n) {
    REQUIRE((s[n] >= -0.5f && s[n] <= 0.5f));
    if (s[n] == s[n - 1]) continue;
    ++jumps;
    const size_t m = n % 6000;
    CAPTURE(n);
    CHECK((m <= 2 || m >= 5998));  // only at a wrap
  }
  MESSAGE("Random: " << jumps << " new values in 8 cycles");
  CHECK(jumps >= 5);
  r.set("Shape", 6.0);
  const std::vector<float> w = r.out(48000);
  double step = 0.0;
  for (size_t n = 6010; n < w.size(); ++n) step = std::max(step, std::fabs(static_cast<double>(w[n]) - w[n - 1]));
  const auto [lo, hi] = std::minmax_element(w.begin() + 6010, w.end());
  MESSAGE("Wander: largest step " << step << ", range " << *lo << " … " << *hi);
  CHECK(step < 3.0 * 1.0 / 6000.0);  // smoothstep over a cycle: ≤ 1.5 · (a 1.0 swing) / 6000 per frame
  CHECK(*hi - *lo > 0.1f);
  CHECK((*lo >= -0.5f && *hi <= 0.5f));
}

TEST_CASE("LF.1 synced rates: 1/4, 1/8T and 1/8D at 120 BPM (song-locked)") {
  Rig r;
  r.set("Sync", 1.0);
  const struct {
    const char* name;
    double frames;
  } rates[] = {{"1/4", 24000.0}, {"1/8T", 8000.0}, {"1/8D", 18000.0}};
  for (const auto& rate : rates) {
    const std::string name = rate.name;
    CAPTURE(name);
    size_t index = kLfoSyncRateCount;
    for (size_t i = 0; i < kLfoSyncRateCount; ++i)
      if (lfoSyncRateName(i) == rate.name) index = i;
    REQUIRE(index < kLfoSyncRateCount);
    CHECK(lfoSyncRateBeats(index) * kBeat == doctest::Approx(rate.frames));
    r.set("Sync Rate", static_cast<double>(index));
    const std::vector<float> out = r.out(48000);
    int lag = 0;
    const double e = bestError(out, kSettle, out.size(), [&](double n) { return std::sin(kTwoPi * frac(n / rate.frames)); },
                               [](double) { return false; }, &lag);
    MESSAGE(name << ": max error " << e << " at lag " << lag);
    CHECK(e < 1e-3);
  }
}

// The song position reaches the LFO as float32: as transport.beat it moved in steps of 2^-11 beat at bar 1300 (-50 dB).
TEST_CASE("LFO synced far into a song: a 1/16 sine at bar 1300 is the one at bar 2 (below -80 dB)") {
  Rig r;
  r.set("Sync", 1.0);
  size_t index = kLfoSyncRateCount;
  for (size_t i = 0; i < kLfoSyncRateCount; ++i)
    if (lfoSyncRateName(i) == "1/16") index = i;
  REQUIRE(index < kLfoSyncRateCount);
  r.set("Sync Rate", static_cast<double>(index));
  auto at = [&](int beat) { return render(r.store.current(), 48000, false, nullptr, static_cast<Ticks>(beat) * kPpq)[0]; };
  const std::vector<float> near = at(4);
  for (const int beat : {95, 5196}) {  // over the edge of the wrapped beat (beat 96) in the middle; bar 1300
    CAPTURE(beat);
    const std::vector<float> far = at(beat);
    double sum = 0.0, diff = 0.0;
    for (size_t n = kSettle; n < near.size(); ++n) {
      const double d = static_cast<double>(far[n]) - near[n];
      sum += static_cast<double>(near[n]) * near[n];
      diff += d * d;
    }
    REQUIRE(sum > 0.1 * static_cast<double>(near.size()));  // it swings
    const double db = 10.0 * std::log10(std::max(diff, 1e-30) / sum);
    MESSAGE("beat " << beat << ": " << db << " dB");
    CHECK(db < -80.0);
  }
}

TEST_CASE("LF.1 Jitter: a bounded gliding deviation of at most Jitter x Depth; at 0 none is compiled") {
  Rig r;
  r.set("Depth", 0.5);
  const std::vector<float> plain = r.out(48000);
  const int noise0 = countOf(r.store.current(), "noise_step");
  r.set("Jitter", 0.4);
  CHECK(countOf(r.store.current(), "noise_step") == noise0 + 1);
  const std::vector<float> j = r.out(48000);
  double most = 0.0, step = 0.0, sum = 0.0;
  for (size_t n = 0; n < j.size(); ++n) {
    const double d = static_cast<double>(j[n]) - plain[n];
    most = std::max(most, std::fabs(d));
    sum += d;
    if (n > 0) step = std::max(step, std::fabs(d - (static_cast<double>(j[n - 1]) - plain[n - 1])));
  }
  MESSAGE("Jitter 40 %: largest deviation " << most << ", largest step " << step << ", mean " << sum / j.size());
  CHECK(most <= 0.4 * 0.5 + 1e-4);
  CHECK(most > 0.02);
  CHECK(step < 0.01);  // it glides (16 steps per cycle, smoothstep)
  r.set("Jitter", 0.0);
  CHECK(r.out(48000) == plain);
}

TEST_CASE("LF.1 Smooth: a square through a one-pole of Smooth x 0.2 cycles; at 0 none is compiled") {
  Rig r;
  r.set("Rate", 2.0);  // half a cycle: 12000 frames
  r.set("Shape", 4.0);
  const std::vector<float> plain = r.out(48000);
  const int follow0 = countOf(r.store.current(), "follow");
  r.set("Smooth", 0.5);  // T = 0.5 · 0.2 / 2 Hz = 0.05 s = 2400 frames
  CHECK(countOf(r.store.current(), "follow") == follow0 + 1);
  const std::vector<float> s = r.out(48000);
  double step = 0.0;
  for (size_t n = 1; n < s.size(); ++n) step = std::max(step, std::fabs(static_cast<double>(s[n]) - s[n - 1]));
  MESSAGE("Smooth 50 %: largest step " << step << " (the square jumps by 2)");
  CHECK(step < 2.0 / 2400.0 * 1.05);
  // The jump down at frame 12000 (+1 → −1): 63 % of the way after T.
  size_t jump = 1;
  while (jump < plain.size() && !(plain[jump - 1] > 0.0f && plain[jump] < 0.0f)) ++jump;
  REQUIRE(jump < plain.size());
  const double at = static_cast<double>(s[jump + 2400]);
  MESSAGE("2400 frames after the jump: " << at << " (want " << -1.0 + 2.0 * std::exp(-1.0) << ")");
  CHECK(at == doctest::Approx(-1.0 + 2.0 * std::exp(-1.0)).epsilon(0.03));
}

TEST_CASE("LF.1 Hold freezes the output where it was (free and synced)") {
  for (const bool synced : {false, true}) {
    CAPTURE(synced);
    Rig r;
    if (synced) {
      r.set("Sync", 1.0);
      r.set("Sync Rate", 13.0);  // 1/4D: 1.5 beats (at beat 1 the phase is 2/3)
      CHECK(lfoSyncRateName(13) == "1/4D");
    } else {
      r.set("Rate", 0.8);
    }
    const std::vector<float> plain = r.out(48000);
    r.automate("Hold", {{0, 0.0}, {kPpq, 0.0}, {kPpq, 1.0}});
    const std::vector<float> held = r.out(48000);
    const size_t on = static_cast<size_t>(kBeat);
    for (size_t n = 0; n + 64 < on; ++n) REQUIRE(held[n] == plain[n]);
    // (Hold is a param: its rate · (1 − Hold) reaches the phasor through the param's ramp, frozen within 100 ms)
    const size_t settled = on + 4800;
    const float v = held[settled];
    for (size_t n = settled; n < held.size(); ++n) REQUIRE(held[n] == v);
    const auto [lo, hi] = std::minmax_element(plain.begin() + on - 128, plain.begin() + settled);
    MESSAGE("held at " << v << " (the output around beat 1: " << *lo << " … " << *hi << ")");
    CHECK((v >= *lo && v <= *hi));
    CHECK(std::fabs(v) > 0.1f);  // (not a reset to 0)
  }
}

TEST_CASE("LF.1 Retrigger Bar restarts the phase at the bar, free and synced") {
  Rig r;
  r.set("Retrigger", 2.0);
  r.set("Rate", 0.3);
  const size_t bar = static_cast<size_t>(4 * kBeat);
  const std::vector<float> free = r.out(static_cast<uint32_t>(bar + 24000));
  const double hz = 0.3 / kRate;
  int lagB = 0, lagA = 0;
  const double before = bestError(free, kSettle, bar - 4, [&](double n) { return std::sin(kTwoPi * n * hz); }, [](double) { return false; }, &lagB);
  const double after = bestError(free, bar + 4, free.size(), [&](double n) { return std::sin(kTwoPi * (n - bar) * hz); }, [](double) { return false; }, &lagA);
  MESSAGE("free, Bar: error before the bar " << before << " (lag " << lagB << "), after " << after << " (lag " << lagA << ")");
  CHECK(before < 1e-3);
  CHECK(after < 1e-3);
  // Synced 1/1T (8/3 beats = 64000 frames): from the bar on the count restarts (without it, frame bar + 32000 is phase 0).
  r.set("Sync", 1.0);
  size_t index = 0;
  for (size_t i = 0; i < kLfoSyncRateCount; ++i)
    if (lfoSyncRateName(i) == "1/1T") index = i;
  r.set("Sync Rate", static_cast<double>(index));
  const std::vector<float> synced = r.out(static_cast<uint32_t>(bar + 48000));
  const double e = bestError(synced, bar + 4, synced.size(), [&](double n) { return std::sin(kTwoPi * frac((n - bar) / 64000.0)); },
                             [](double) { return false; });
  MESSAGE("synced 1/1T, Bar: error after the bar " << e);
  CHECK(e < 1e-3);
  CHECK(synced[bar + 16000] == doctest::Approx(1.0).epsilon(1e-3));  // a quarter cycle after the bar: the peak
}

TEST_CASE("LF.1 Retrigger Note restarts the phase at each note-on (a global LFO: the track's note gate into its Trig jack)") {
  const Ticks first = kPpq / 2, second = 2 * kPpq + kPpq / 4;  // frames 12000 and 54000
  Rig r({{first, kPpq / 4}, {second, kPpq / 4}});
  r.set("Retrigger", 1.0);
  // The track's note gate into the Trig jack (the Trigger block's b), as a cable from the note source.
  run(r.store, ops::connectNoteWire(*r.store.current(), r.store.ids(), r.track, "gate", test_blocks::member(*r.store.current(), r.mod, "Trigger"), "b"));
  r.set("Rate", 0.7);
  const std::vector<float> out = r.out(80000);
  const double hz = 0.7 / kRate;
  for (const size_t at : {size_t{12000}, size_t{54000}}) {
    CAPTURE(at);
    const size_t end = at == 12000 ? 54000 - 4 : out.size();
    int lag = 0;
    const double e = bestError(out, at + 4, end, [&](double n) { return std::sin(kTwoPi * (n - at) * hz); }, [](double) { return false; }, &lag);
    MESSAGE("after the note at " << at << ": error " << e << " at lag " << lag);
    CHECK(e < 1e-3);
  }
}

TEST_CASE("LF.1 CPU: the default is a phasor (no noise, follow, latch, sample-hold); each switch adds only its own atoms") {
  Rig r;
  const Snapshot base = r.store.current();
  const std::map<std::string, int> a = atomsOf(base);
  auto count = [](const std::map<std::string, int>& m, const char* atom) {
    const auto it = m.find(atom);
    return it == m.end() ? 0 : it->second;
  };
  const int phasors = count(a, "phasor");
  CHECK(count(a, "noise_step") == 0);
  CHECK(count(a, "follow") == 0);
  CHECK(count(a, "latch") == 0);
  CHECK(count(a, "samplehold") == 0);
  r.set("Sync", 1.0);
  const std::map<std::string, int> s = atomsOf(r.store.current());
  // The free phasor is gone; BR21.A: the stopped run-on's phasor and its start phase's sample-hold come in.
  CHECK(count(s, "phasor") == phasors);
  CHECK(count(s, "latch") == 1);  // Hold (a runtime switch)
  CHECK(count(s, "samplehold") == 1);
  r.set("Retrigger", 1.0);
  CHECK(countOf(r.store.current(), "samplehold") == 2);
  r.set("Shape", 6.0);
  CHECK(countOf(r.store.current(), "noise_step") == 1);
}

TEST_CASE("LF.1 interpreter == JIT (Wander, Jitter, Smooth, synced, retriggered by the bar)") {
  Rig r;
  r.set("Shape", 6.0);
  r.set("Jitter", 0.3);
  r.set("Smooth", 0.2);
  r.set("Sync", 1.0);
  r.set("Retrigger", 2.0);
  const uint32_t frames = static_cast<uint32_t>(5 * kBeat);
  const std::vector<float> interp = r.out(frames), jit = r.out(frames, true);
  double most = 0.0;
  for (size_t n = 0; n < interp.size(); ++n) most = std::max(most, std::fabs(static_cast<double>(interp[n]) - jit[n]));
  MESSAGE("|interpreter - JIT| ≤ " << most);
  CHECK(most < 1e-5);
}

namespace {

// |DFT of x at f Hz|² over x's frames (f a whole number of cycles over them: an exact bin).
double powerAt(const std::vector<double>& x, double f) {
  double re = 0.0, im = 0.0;
  for (size_t n = 0; n < x.size(); ++n) {
    const double a = kTwoPi * f * static_cast<double>(n) / kRate;
    re += x[n] * std::cos(a);
    im -= x[n] * std::sin(a);
  }
  return re * re + im * im;
}
// The power of a 5 kHz wave's aliases (harmonics 5 … 14 folded about 24 kHz) relative to its fundamental, in dB.
double aliasDb(const std::vector<double>& x) {
  double alias = 0.0;
  for (int h = 5; h <= 14; ++h) {
    double f = std::fmod(5000.0 * h, kRate);
    if (f > kRate / 2) f = kRate - f;
    alias += powerAt(x, f);
  }
  return 10.0 * std::log10(alias / powerAt(x, 5000.0));
}

}  // namespace

TEST_CASE("LF.3 Range Audio: Rate up to 20 kHz (an oscillator); Saw and Square band-limited; at LFO none of it compiled") {
  Rig r;
  const int atoms0 = [&] {
    int n = 0;
    for (const auto& [name, c] : atomsOf(r.store.current())) n += c;
    return n;
  }();
  r.set("Range", 1.0);
  r.set("Audio Rate", 1000.0);
  int atoms1 = 0;
  for (const auto& [name, c] : atomsOf(r.store.current())) atoms1 += c;
  MESSAGE("atoms: LFO range " << atoms0 << ", Audio range " << atoms1);
  CHECK(atoms1 > atoms0);  // the band-limiting, only at the Audio range
  // A 1 kHz sine: 1000 rising zero crossings a second.
  {
    const std::vector<float> out = r.out(static_cast<uint32_t>(kSettle + kRate));
    int rises = 0;
    for (size_t n = kSettle + 1; n < out.size(); ++n) rises += out[n - 1] < 0.0f && out[n] >= 0.0f ? 1 : 0;
    MESSAGE("1 kHz sine: " << rises << " rising zero crossings in 1 s");
    CHECK(std::abs(rises - 1000) <= 1);
  }
  // A 5 kHz Saw Up and Square: their aliases (relative to the fundamental) well under a naive wave's.
  r.set("Audio Rate", 5000.0);
  const size_t frames = 9600;  // 1000 cycles: every frequency below an exact bin
  for (const int shape : {2, 3, 4}) {
    CAPTURE(shape);
    r.set("Shape", shape);
    const std::vector<float> out = r.out(static_cast<uint32_t>(kSettle + frames));
    std::vector<double> x(out.begin() + static_cast<std::ptrdiff_t>(kSettle), out.end()), naive(frames);
    for (size_t n = 0; n < frames; ++n) naive[n] = shapeAt(shape, 5000.0 * static_cast<double>(n) / kRate + 0.1);
    const double limited = aliasDb(x), plain = aliasDb(naive);
    MESSAGE("shape " << shape << ": aliases " << limited << " dB under the fundamental (naive " << plain << " dB)");
    CHECK(limited < plain - 10.0);
    CHECK(powerAt(x, 5000.0) > 0.5 * powerAt(naive, 5000.0));  // (the fundamental kept: within 3 dB)
  }
  r.set("Range", 0.0);
  r.set("Shape", 0.0);  // (as atoms0 was counted: the shape is a literal the optimiser folds)
  int atoms2 = 0;
  for (const auto& [name, c] : atomsOf(r.store.current())) atoms2 += c;
  CHECK(atoms2 == atoms0);
}
