// DT.1 (docs/plans/DT.md): the Delay Tap module's document side — the time law (62.5 ms · (e^(k·x) − 1), k = 2·ln 9),
// the note values and their seconds at a tempo, the group it builds (roles, the delay atom's 5 s ring, its panel).
#include <doctest/doctest.h>

#include <cmath>
#include <numeric>
#include <ostream>
#include <string>

#include "pq/core/time.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"

using namespace pq;
using namespace pq::doc;

TEST_CASE("delay tap: the time law — 0 at 0, 500 ms at 0.5, 5 s at 1, monotonic, the inverse round-trips") {
  const dsp::Curve c = delayTimeCurve();
  CHECK(c.unit == dsp::CurveUnit::Seconds);
  CHECK(dsp::evalCurve(c, 0.0) == 0.0);
  CHECK(dsp::evalCurve(c, 0.5) == doctest::Approx(0.5).epsilon(1e-12));
  CHECK(dsp::evalCurve(c, 1.0) == doctest::Approx(5.0).epsilon(1e-12));
  const double k = 2.0 * std::log(9.0);
  double last = -1.0;
  for (int i = 0; i <= 1000; ++i) {
    const double x = i / 1000.0, v = dsp::evalCurve(c, x);
    CHECK(v == doctest::Approx(0.0625 * std::expm1(k * x)).epsilon(1e-12));
    CHECK(v > last);
    last = v;
    if (i > 0) CHECK(dsp::curvePosition(c, v, 0.3) == doctest::Approx(x).epsilon(1e-9));
  }
}

TEST_CASE("delay tap: note values 1/96 … 3/2 ascending, named as reduced whole-note fractions; seconds at 120 and 90 BPM; "
          "the 5 s clamp") {
  const auto v = noteValues();
  REQUIRE(v.size() == 21);
  for (size_t i = 1; i < v.size(); ++i) CHECK(v[i].beats > v[i - 1].beats);
  CHECK(v[kNoteValueQuarter].label == "1/4");
  CHECK(v[kNoteValueQuarter].beats == 1.0);
  CHECK(v[kNoteValueQuarter].beats * kPpq == kPpq);
  uint32_t straight = 0, dotted = 0, triplet = 0;
  for (const NoteValue& n : v) {
    // DT.3: the label is the value's reduced fraction of a whole note ("1/12", not "1/8T"; "3/16", not "1/8.").
    const std::string l(n.label);
    const size_t slash = l.find('/');
    REQUIRE(slash != std::string::npos);
    const int num = std::stoi(l.substr(0, slash)), den = std::stoi(l.substr(slash + 1));
    CHECK(std::gcd(num, den) == 1);
    CHECK(static_cast<double>(num) / den == doctest::Approx(n.beats / 4.0).epsilon(1e-12));
    // Dotted values have numerator 3, triplets a denominator divisible by 3, straight ones 1/2^k.
    if (n.kind == NoteValueKind::Dotted) CHECK(num == 3);
    if (n.kind == NoteValueKind::Triplet) CHECK(den % 3 == 0);
    if (n.kind == NoteValueKind::Straight) CHECK((num == 1 && (den & (den - 1)) == 0));
    straight += n.kind == NoteValueKind::Straight ? 1 : 0;
    dotted += n.kind == NoteValueKind::Dotted ? 1 : 0;
    triplet += n.kind == NoteValueKind::Triplet ? 1 : 0;
  }
  CHECK(straight == 7);
  CHECK(dotted == 7);
  CHECK(triplet == 7);
  // 3/16 = 0.75 beats: 375 ms at 120, 500 ms at 90; 1/6 = 2/3 beat: 333 ms at 120.
  CHECK(noteValueSeconds(12, 120.0) == doctest::Approx(0.375));
  CHECK(noteValueSeconds(12, 90.0) == doctest::Approx(0.5));
  CHECK(noteValueSeconds(11, 120.0) == doctest::Approx(1.0 / 3.0));
  CHECK(noteValueSeconds(20, 120.0) == doctest::Approx(3.0));  // 1/1. = 6 beats
  CHECK(noteValueSeconds(20, 60.0) == kDelayTapMaxSeconds);    // 6 s → 5
  CHECK(noteValueSeconds(19, 48.0) == kDelayTapMaxSeconds);    // 1/1 at 48 BPM = 5 s exactly
  CHECK(noteValueSeconds(99, 120.0) == noteValueSeconds(20, 120.0));  // clamped index
}

TEST_CASE("delay tap: the group — roles, In → delay_fade (max 5 s, fade 30 ms) → Out, the tempo slider bound to Time, Sync, Mode") {
  IdSource ids;
  DelayTapRoles r;
  const BlockSet set = delayTapBlocks(ids, {}, &r);
  REQUIRE_FALSE(set.devices.empty());
  CHECK(set.devices.front()->id == r.group);
  CHECK(set.devices.front()->name == "Delay Tap");
  const Device* time = nullptr;
  const Device* delay = nullptr;
  for (const DevicePtr& d : set.devices) {
    if (d->id == r.time) time = d.get();
    if (d->id == r.delay) delay = d.get();
    if (d->id == r.time) CHECK(delayRole(*d) == DelayRole::Time);
    if (d->id == r.sync) CHECK(delayRole(*d) == DelayRole::Sync);
    if (d->id == r.mode) CHECK(delayRole(*d) == DelayRole::Mode);
    if (d->id == r.glide) CHECK(delayRole(*d) == DelayRole::Glide);
  }
  REQUIRE(time != nullptr);
  REQUIRE(delay != nullptr);
  CHECK(delay->patch == std::string(kAtomDevicePrefix) + "delay_fade");
  REQUIRE(delay->setting("fade") != nullptr);
  CHECK(delay->setting("fade")->value == kDelayTapFadeSeconds);
  REQUIRE(delay->setting("max") != nullptr);
  CHECK(delay->setting("max")->value == kDelayTapMaxSeconds);
  CHECK(*time->curve(kValueParam) == delayTimeCurve());
  CHECK(dsp::evalCurve(*time->curve(kValueParam), time->param(kValueParam)->value) == doctest::Approx(0.5));  // default 500 ms
  bool in = false, out = false, glide = false;
  for (const Wire& w : set.wires) {
    glide = glide || (w.from == r.glide && w.to == r.delay && w.param == "crossfade");  // DT.4: Repitch / Crossfade
    in = in || (w.from == r.group && w.port == kGroupInPort && w.to == r.delay && w.param == "x");
    out = out || (w.from == r.delay && w.to == r.group && w.param == kGroupOutPort);
  }
  CHECK(in);
  CHECK(out);
  CHECK(glide);
  const Panel& p = *set.devices.front()->panel;
  REQUIRE(p.elements.size() == 2);
  const PanelElement& s = p.elements[1];
  CHECK(s.kind == "temposlider");
  REQUIRE(s.bindings.size() == 4);
  CHECK(s.bindings[0] == controlBinding(r.time, std::string(kValueParam)));
  CHECK(s.bindings[1] == controlBinding(r.sync, std::string(kValueParam)));
  CHECK(s.bindings[2] == controlBinding(r.mode, std::string(kValueParam)));
  CHECK(s.bindings[3] == controlBinding(r.glide, std::string(kValueParam)));
  CHECK(findModule("delay_tap") != nullptr);
  CHECK(findModule("Delay Tap")->kind == ModuleKind::DelayTap);
}
