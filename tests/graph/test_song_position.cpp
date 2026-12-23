// AF.1: whether an output depends on the song position only (pq/graph/song_position.h). Both answers for every kind of
// source and state, the partial evaluation that decides which of them count, and the proof that a feedback loop fades.

#include <doctest/doctest.h>

#include "doctest_string_view.h"

#include <cmath>
#include <map>
#include <string>
#include <vector>

#include "../../src/graph/src/song_state.h"
#include "pq/graph/infer.h"
#include "pq/graph/optimise.h"
#include "pq/graph/parse.h"
#include "pq/graph/song_position.h"

using namespace pq::graph;

namespace {

using Params = std::map<std::string, float, std::less<>>;  // the known ones; the others move
struct Ask {
  TypedPatch typed;
  SongPosition r;
  std::string found;  // the obstacles' kinds, sorted by appearance, "voice " in front of a voice's
};

Ask ask(const std::string& body, const Params& known = {}, const char* out = "y") {
  const std::string text = "patch P {\n  in x : audio\n" + body + "}\n";
  ParseResult pr = parseDetailed(text, "t.pqp");
  REQUIRE_MESSAGE(pr.ok(), (pr.diagnostics.empty() ? text : formatDiagnostic(text, pr.diagnostics.front())));
  PatchLibrary lib;
  lib.add(pr.file);
  InferOptions io;
  io.library = &lib;
  InferResult inf = inferDetailed(pr.file.patches.back(), io);
  REQUIRE_MESSAGE(inf.ok(), (inf.diagnostics.empty() ? text : formatDiagnostic(text, inf.diagnostics.front())));
  OptimiseOptions oo;
  oo.sampleRate = 48000.0;
  auto opt = optimise(std::move(inf.typed), oo);
  REQUIRE(opt.ok());
  Ask a;
  a.typed = std::move(opt.value());
  const Patch& p = a.typed.patch;
  std::vector<NodeIndex> ends;
  for (NodeIndex n = 0; n < p.nodeCount(); ++n)
    if (p.node(n).kind == NodeKind::Output && p.nodeName(n) == out) ends.push_back(n);
  REQUIRE(ends.size() == 1);
  SongPositionOptions so;
  so.param = [&](NodeIndex n) -> std::optional<float> {
    const auto it = known.find(p.nodeName(n));
    return it == known.end() ? std::nullopt : std::optional<float>(it->second);
  };
  a.r = songPosition(a.typed, ends, so);
  for (const SongObstacle& o : a.r.obstacles)
    a.found += (a.found.empty() ? "" : ", ") + std::string(o.voice ? "voice " : "") + std::string(toText(o.kind));
  return a;
}

const std::string kOut = "  out y : audio\n";

}  // namespace

TEST_CASE("AF.1 song position: every stateful atom has a rule") {
  for (const AtomSignature& s : AtomRegistry::builtin().all()) {
    INFO(s.name);
    CHECK(detail::songStateOf(atomId(s.name)) != detail::SongState::Missing);
  }
}

TEST_CASE("AF.1 song position: inputs, notes, the transport and what forgets are the song") {
  Ask a = ask(kOut + "  param g = 0.5\n  y = svf(delay(x, 200ms, 1s), 800, 0.7) * g + follow(x) * sine(transport.beat)\n");
  CHECK(a.found == "");
  CHECK(a.r.inputs.size() == 1);
  CHECK_FALSE(a.r.needsNote);
  a = ask("  out y : audio voice\n  y = sine(phasor(voice.hz)) * voice.velocity\n");
  CHECK(a.found == "");
  a = ask("  out y : audio voice\n  e = samplehold(phasor(0.3Hz), voice.gate)\n  y = sine(phasor(voice.hz)) * e\n");
  CHECK(a.found == "");  // a voice's state restarts with its note
}

TEST_CASE("AF.1 song position: random sources, per voice too") {
  CHECK(ask(kOut + "  y = x + noise() * 0.1\n").found == "noise");
  CHECK(ask("  out y : audio voice\n  y = noise() * voice.velocity\n").found == "voice noise");
  CHECK(ask(kOut + "  y = x * noise_step(beat: transport.beat, grid: 0.25, rate: 0)\n").found == "noise");
  // Behind a level of 0 it does not count; behind an unknown one it does.
  const std::string mixed = kOut + "  param level = 0\n  y = x + noise() * level\n";
  CHECK(ask(mixed, {{"level", 0.0f}}).found == "");
  CHECK(ask(mixed, {{"level", 0.1f}}).found == "noise");
  CHECK(ask(mixed).found == "noise");
}

TEST_CASE("AF.1 song position: a free oscillator, and one that a note or a bar line resets") {
  CHECK(ask(kOut + "  y = x * sine(phasor(0.5Hz))\n").found == "free phase");
  CHECK(ask(kOut + "  y = x * sine_hz(0.5Hz)\n").found == "free phase");
  Ask a = ask(kOut + "  y = x * sine(phasor(0.5Hz, voice_sum(voice.trigger)))\n");
  CHECK(a.found == "");
  CHECK(a.r.needsNote);
  CHECK_FALSE(a.r.needsBar);
  a = ask(kOut + "  y = x * sine(phasor(0.5Hz, rise(transport.barPhase < 0.5)))\n");
  CHECK(a.found == "");
  CHECK(a.r.needsBar);
  CHECK_FALSE(a.r.needsNote);
  // A level crossing a threshold, and a threshold the bar phase never crosses, prove nothing.
  CHECK(ask(kOut + "  y = x * sine(phasor(0.5Hz, rise(x > 0.5)))\n").found == "free phase");
  CHECK(ask(kOut + "  y = x * sine(phasor(0.5Hz, rise(transport.barPhase < 1.5)))\n").found == "free phase");
  // A synced LFO: its free phasor is shut out by a known switch only.
  const std::string lfo = kOut + "  param sync = 1\n  y = x * sine(sync > 0.5 ? frac(transport.beat) : phasor(0.5Hz))\n";
  CHECK(ask(lfo, {{"sync", 1.0f}}).found == "");
  CHECK(ask(lfo, {{"sync", 0.0f}}).found == "free phase");
  CHECK(ask(lfo).found == "free phase");
  // The retrigger switch.
  const std::string re = kOut + "  param r = 1\n  y = x * sine(phasor(0.5Hz, voice_sum(voice.trigger) && r > 0.5))\n";
  CHECK(ask(re).found == "free phase");
}

TEST_CASE("AF.1 song position: what keeps a value until an event") {
  CHECK(ask(kOut + "  y = samplehold(x, x > 0.5)\n").found == "held state");
  Ask a = ask(kOut + "  y = samplehold(x, voice_sum(voice.trigger))\n");
  CHECK(a.found == "");
  CHECK(a.r.needsNote);
  CHECK(ask(kOut + "  y = latch(x, x > 0.5)\n").found == "held state");
  const std::string open = kOut + "  param on = 1\n  y = latch(x, on > 0.5)\n";
  CHECK(ask(open, {{"on", 1.0f}}).found == "");
  CHECK(ask(open, {{"on", 0.0f}}).found == "held state");
  CHECK(ask(kOut + "  y = counter(x > 0.5)\n").found == "held state");
  CHECK(ask(kOut + "  y = counter(x > 0.5, false, voice_sum(voice.trigger))\n").found == "");
  // These two count on for ever, whatever clocks them.
  CHECK(ask(kOut + "  y = x * tff(true, voice_sum(voice.trigger))\n").found == "held state");
  CHECK(ask(kOut + "  y = x * clockdiv(voice_sum(voice.trigger), 3)\n").found == "held state");
}

TEST_CASE("AF.1 song position: a feedback loop counts unless it provably fades") {
  const std::string echo = kOut + "  param fb = 0.5\n  e = x + delay(e, 250ms, 1s) * fb\n  y = e\n";
  Ask a = ask(echo, {{"fb", 0.5f}});
  CHECK(a.found == "");
  CHECK(a.r.settle >= 10 * 0.25);  // 0.5^10 = −60 dB
  CHECK(a.r.settle < 5.0);
  CHECK(ask(echo, {{"fb", 1.0f}}).found == "feedback");
  CHECK(ask(echo).found == "feedback");                                             // an automated knob without a range
  CHECK(ask(kOut + "  param fb = 0.5 [0..0.9]\n  e = x + delay(e, 250ms, 1s) * fb\n  y = e\n").found == "");  // with one
  // A two-pole filter written with one-sample delays: its coefficients exceed 1, it still fades.
  a = ask(kOut + "  e = x * 0.1 + z1(e) * 1.6 - z1(z1(e)) * 0.8\n  y = e\n");
  CHECK(a.found == "");
  CHECK(a.r.settle > 0.0005);
  CHECK(ask(kOut + "  e = x * 0.1 + z1(e) * 1.6 - z1(z1(e)) * 1.0\n  y = e\n").found == "feedback");
  CHECK(ask(kOut + "  e = x + z1(e)\n  y = e\n").found == "feedback");  // an integrator
  // A filter and a saturator in the loop; a resonant one that amplifies; a loop that multiplies itself.
  CHECK(ask(kOut + "  e = x + tanh(svf(delay(e, 250ms, 1s), 2000, 0.7)) * 0.7\n  y = e\n").found == "");
  CHECK(ask(kOut + "  e = x + svf(delay(e, 250ms, 1s), 2000, 8) * 0.7\n  y = e\n").found == "feedback");
  CHECK(ask(kOut + "  e = x + z1(e) * follow(e) * 0.1\n  y = e\n").found == "feedback");
  // A delay whose time moves may gather energy at a filter's peak: not proven; without the filter, by its samples, it is.
  CHECK(ask(kOut + "  e = x + delay(e, 100ms + x * 10ms, 1s) * 0.6\n  y = e\n").found == "");
  CHECK(ask(kOut + "  e = x + svf(delay(e, 100ms + x * 10ms, 1s), 2000, 0.7) * 0.6\n  y = e\n").found == "feedback");
  // Two memories in one loop, whichever is met first.
  CHECK(ask(kOut + "  e = (x + delay(z1(e) * 0.5, 100ms, 1s) * 1.5) * 1.0\n  y = e\n").found == "");
  // A delay network: a matrix that only turns (rows whose absolute sums exceed 1), times a feedback below 1; at 1 not.
  const auto fdn = [&](const char* fb) {
    return kOut + "  param g = 0.8\n  da = delay(a, 100ms, 1s)\n  db = delay(b, 130ms, 1s)\n  a = x + (da * 0.7071 + db * 0.7071) * " + fb +
           "\n  b = x + (da * 0.7071 - db * 0.7071) * " + fb + "\n  y = a + b\n";
  };
  CHECK(ask(fdn("0.9")).found == "");
  CHECK(ask(fdn("1.01")).found == "feedback");
  CHECK(ask(fdn("g")).found == "feedback");
  CHECK(ask(fdn("g"), {{"g", 0.8f}}).found == "");
  // The same with a value per lane, and a soft clip in the loop.
  CHECK(ask(kOut + "  d = delay(x + d * (0.9, 0.5, 0.2), (30ms, 12ms, 15ms), 1s)\n  y = channel(d, 0) + channel(d, 2)\n").found == "");
  CHECK(ask(kOut + "  d = delay(x + d * (0.9, 1.1, 0.2), (30ms, 12ms, 15ms), 1s)\n  y = channel(d, 1)\n").found == "feedback");
  const std::string clip = "  c = clip(e, -1, 1)\n  o = e - c\n  s = c + o / (abs(o) + 1)\n  e = x + delay(s, 100ms, 1s) * ";
  CHECK(ask(kOut + clip + "0.9\n  y = s\n").found == "");
  CHECK(ask(kOut + clip + "1.1\n  y = s\n").found == "feedback");
  // … between the matrix and the delays, as in a Delay Tap's feedback: the matrix still only turns.
  const auto soft = [&](const char* fb) {
    return kOut + "  da = delay(a, 100ms, 1s)\n  db = delay(b, 130ms, 1s)\n  a = x + tanh((da * 0.7071 + db * 0.7071) * " + fb +
           ")\n  b = x + tanh((da * 0.7071 - db * 0.7071) * " + fb + ")\n  y = a + b\n";
  };
  CHECK(ask(soft("0.9")).found == "");
  CHECK(ask(soft("1.02")).found == "feedback");
  // Outside the path to the output a loop does not matter.
  CHECK(ask(kOut + "  out z : audio\n  y = x\n  e = x + z1(e)\n  z = e\n").found == "");
}

TEST_CASE("AF.1 song position: every obstacle is told, not the first") {
  const Ask a = ask(kOut + "  y = (x + noise()) * sine_hz(1Hz) + samplehold(x, x > 0)\n");
  CHECK(a.r.obstacles.size() == 3);
}
