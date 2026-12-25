// VS.46 (pq/graph/linear_rule.h): which atoms are linear in a sound, and a circuit made of them.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "pq/graph/linear_rule.h"

using namespace pq::graph;

namespace {
const LinearRule* rule(std::string_view atom) { return linearRule(atomId(atom)); }
bool takes(std::string_view atom, std::string_view input) {
  const AtomSignature& s = atomSignature(atomId(atom));
  const auto i = std::find_if(s.inputs.begin(), s.inputs.end(), [&](const PortSpec& p) { return p.name == input; });
  const std::string name = std::string(atom) + "." + std::string(input);
  REQUIRE_MESSAGE(i != s.inputs.end(), name);
  return rule(atom) != nullptr && rule(atom)->takes(s, static_cast<uint32_t>(i - s.inputs.begin()));
}
constexpr PortType kReal = portType(Kind::Real);
}  // namespace

TEST_CASE("VS.46 linear atoms: every one with a response rule is in the table, or known not to be linear") {
  // Not linear, though they have a slope at 0; and the delay lines, which keep a sound.
  constexpr std::string_view kNot[] = {"clip", "tanh", "fast_tanh", "sin", "fast_sin", "delay", "delay_allpass", "delay_whole", "delay_cubic", "delay_fade"};
  const AtomRegistry& all = AtomRegistry::builtin();
  for (uint32_t i = 0; i < all.size(); ++i) {
    const AtomSignature& s = all.get(static_cast<AtomId>(i));
    CAPTURE(std::string(s.name));
    const bool known = linearRule(static_cast<AtomId>(i)) != nullptr;
    if (s.response != nullptr) CHECK(known == (std::find(std::begin(kNot), std::end(kNot), s.name) == std::end(kNot)));
    // … and these are linear without one.
    if (s.response == nullptr && known) CHECK((s.name == "widen" || s.name == "side_band" || s.name == "crossover" || s.name == "convolve" || s.name == "voice_sum"));
  }
  CHECK(linearRule(static_cast<AtomId>(all.size())) == nullptr);
}

TEST_CASE("VS.46 linear atoms: in which input") {
  CHECK(takes("gain", "x"));
  CHECK_FALSE(takes("gain", "g"));
  CHECK(takes("gain_add", "acc"));
  CHECK(takes("svf", "x"));
  CHECK_FALSE(takes("svf", "cutoff"));
  CHECK(takes("div", "a"));
  CHECK_FALSE(takes("div", "b"));
  CHECK(takes("mux", "in"));
  CHECK_FALSE(takes("mux", "index"));
  CHECK(rule("mux")->takes(atomSignature(atomId("mux")), 5));  // (in4)
  CHECK(takes("lerp", "b"));
  CHECK_FALSE(takes("lerp", "t"));
  CHECK(takes("convolve", "right"));
  CHECK_FALSE(takes("convolve", "pos"));
  CHECK(rule("convolve")->response);
  CHECK(rule("mul")->sums == 0);
  CHECK(rule("mul")->product == 3);
  CHECK(rule("muladd")->sums == 4);
  for (const std::string_view none : {"abs", "min", "max", "shaper", "curve", "follow", "window", "samplehold", "latch", "band_dynamics", "level_gain", "transient", "plugin", "noise", "sample_read_linear", "phasor"})
    CHECK_MESSAGE(rule(none) == nullptr, std::string(none));
}

TEST_CASE("VS.46 linear path: how late it is, the same on every way") {
  const double none = std::numeric_limits<double>::quiet_NaN();
  const AtomSignature& latency = atomSignature(atomId("latency"));
  CHECK(lateFrames(latency, std::array{none, 480.0, 0.01}) == 960.0);  // frames, and a time in seconds
  CHECK(std::isnan(lateFrames(latency, std::array{none, none, 0.0})));
  CHECK(lateFrames(atomSignature(atomId("svf")), std::array{none, none, none}) == 0.0);
  Patch p("t");
  const NodeIndex in = p.addInput("in", kReal), sum = p.addAtom(atomId("add")), out = p.addOutput("out", kReal);
  const auto late = [&](double frames, double time, uint16_t port) {
    const NodeIndex n = p.addAtom(atomId("latency"));
    p.connect(in, n, 0);
    p.connect(p.addConst(Constant::real(frames)), n, 1);
    p.connect(p.addConst(Constant::real(time)), n, 2);
    p.connect(n, sum, port);
  };
  p.connect(sum, out, 0);
  late(480.0, 0.0, 0);
  SUBCASE("as late") {
    late(0.0, 0.01, 1);
    CHECK(soundPath(p, in, out).linear);
    CHECK(soundPath(p, in, out).late == 480.0);
  }
  SUBCASE("an echo") {
    p.connect(in, sum, 1);
    CHECK_FALSE(soundPath(p, in, out).linear);
  }
}

TEST_CASE("VS.46 linear path: a filter in parallel with its input, turned by a param") {
  Patch p("t");
  const NodeIndex in = p.addInput("in", kReal), side = p.addInput("side", kReal), out = p.addOutput("out", kReal);
  const NodeIndex cut = p.addConst(Constant::real(1000.0));
  const NodeIndex svf = p.addAtom(atomId("svf")), gain = p.addAtom(atomId("mul")), sum = p.addAtom(atomId("add"));
  p.connect(in, svf, 0);
  p.connect(cut, svf, 1);
  p.connect(svf, gain, 0);
  p.connect(side, gain, 1);
  p.connect(gain, sum, 0);
  p.connect(in, sum, 1);
  p.connect(sum, out, 0);
  CHECK(soundPath(p, in, out).linear);
  CHECK_FALSE(soundPath(p, in, out).response);
  CHECK(soundPath(p, side, out).linear);  // (the other factor, the filtered sound being a control)

  SUBCASE("times itself") {
    const NodeIndex sq = p.addAtom(atomId("mul"));
    p.connect(in, sq, 0);
    p.connect(svf, sq, 1);
    const NodeIndex o = p.addOutput("sq", kReal);
    p.connect(sq, o, 0);
    CHECK_FALSE(soundPath(p, in, o).linear);
    CHECK(soundPath(p, in, out).linear);  // (that one does not hear it)
  }
  SUBCASE("through something else, too") {
    const NodeIndex t = p.addAtom(atomId("tanh")), more = p.addAtom(atomId("add")), o = p.addOutput("o", kReal);
    p.connect(in, t, 0);
    p.connect(sum, more, 0);
    p.connect(t, more, 1);
    p.connect(more, o, 0);
    CHECK_FALSE(soundPath(p, in, o).linear);
  }
  SUBCASE("turned by an oscillator") {
    const NodeIndex lfo = p.addAtom(atomId("sine_hz")), hz = p.addConst(Constant::real(3.0)), am = p.addAtom(atomId("mul")), o = p.addOutput("o", kReal);
    p.connect(hz, lfo, 0);
    p.connect(sum, am, 0);
    p.connect(lfo, am, 1);
    p.connect(am, o, 0);
    CHECK_FALSE(soundPath(p, in, o).linear);
  }
  SUBCASE("round and round") {
    const NodeIndex z = p.addAtom(atomId("z1")), o = p.addOutput("o", kReal), back = p.addAtom(atomId("add"));
    p.connect(in, back, 0);
    p.connect(back, z, 0);
    p.connect(z, back, 1);
    p.connect(back, o, 0);
    CHECK_FALSE(soundPath(p, in, o).linear);
  }
  SUBCASE("no way there") {
    const NodeIndex o = p.addOutput("o", kReal);
    p.connect(cut, o, 0);
    CHECK_FALSE(soundPath(p, in, o).linear);
  }
}
