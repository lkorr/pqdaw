#pragma once

// FD.2 / FD.3: what the lane-cable render tests share (tests/app/test_lanes.cpp, test_spread.cpp) — a case is a group on
// an audio track built from a block set (Circuit), pasted and put on the track's main path (Song), played through the
// link block by block inside RtScope (Player, render), measured against an undelayed impulse (base).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/lanes.h"
#include "pq/document/store.h"
#include "pq/dsp/curve.h"


namespace lanes_fixture {

using namespace pq;
using namespace pq::doc;

inline constexpr uint32_t kBlock = 64;
inline constexpr double kRate = 48000.0;

struct Circuit {
  IdSource& ids;
  BlockSet set;
  DeviceId group;
  explicit Circuit(IdSource& i) : ids(i) {
    group = ids.device();
    auto g = std::make_shared<Device>(*makeGroup(group));
    g->name = "case";
    set.devices.push_back(std::move(g));
  }
  DeviceId atom(const char* name) {
    const DeviceId id = ids.device();
    auto d = std::make_shared<Device>(*makeDevice(id, std::string(kAtomDevicePrefix) + name, DeviceKind::AudioEffect));
    d->name = name;
    d->group = group;
    set.devices.push_back(std::move(d));
    return id;
  }
  // A value block on `curve` at knob position `position`.
  DeviceId value(const dsp::Curve& curve, double position, const char* name = "v") {
    const DeviceId id = ids.device();
    auto d = std::make_shared<Device>(*makeDevice(id, std::string(kValueDevice), DeviceKind::AudioEffect));
    d->name = name;
    d->group = group;
    d->params = {DeviceValue{std::string(kValueParam), position}};
    d->curves = {ControlCurve{std::string(kValueParam), curve}};
    set.devices.push_back(std::move(d));
    return id;
  }
  DeviceId konst(double v) { return value(dsp::curvePreset(dsp::CurvePreset::Linear, v, v), 1.0, "k"); }
  WireId wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param, WireLaw law = WireLaw::Raw,
              double amount = 1.0) {
    Wire w;
    w.id = ids.wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    w.law = law;
    w.amount = amount;
    w.bipolar = law == WireLaw::Depth;  // MD.1: from a source declared ±1 (the default) the identity: n = s
    set.wires.push_back(std::move(w));
    return set.wires.back().id;
  }
  // MD.1 (the Units law is gone): `from`.`port` added to what value block `value` gives, after its curve, in its units —
  // a Raw cable into every input its output feeds (an input sums its cables). The first such cable.
  WireId addAfter(DeviceId from, std::string_view port, DeviceId value) {
    std::vector<std::pair<DeviceId, std::string>> readers;
    for (const Wire& w : set.wires)
      if (w.from == value && w.port == kValueOutput) readers.emplace_back(w.to, w.param);
    REQUIRE(!readers.empty());
    WireId first;
    for (const auto& [to, param] : readers) {
      const WireId id = wire(from, port, to, param);
      if (!first.valid()) first = id;
    }
    return first;
  }
  void take(BlockSet s) {
    for (DevicePtr& d : s.devices) set.devices.push_back(std::move(d));
    for (Wire& w : s.wires) set.wires.push_back(std::move(w));
  }
  // A one-sample impulse at sample 4096 (tests/app/test_delay_tap.cpp: the phasor's phase is n / 65536 exactly).
  DeviceId impulse() {
    const DeviceId ph = atom("phasor"), off = atom("sub"), mag = atom("abs"), scaled = atom("mul"), lim = atom("min"), r = atom("sub");
    const DeviceId one = konst(1.0);
    wire(konst(65536.0 * 48000.0 / 4294967296.0), kValueOutput, ph, "hz");
    wire(ph, "out", off, "a");
    wire(konst(1.0 / 16.0), kValueOutput, off, "b");
    wire(off, "out", mag, "x");
    wire(mag, "out", scaled, "a");
    wire(konst(1.0e6), kValueOutput, scaled, "b");
    wire(scaled, "out", lim, "a");
    wire(one, kValueOutput, lim, "b");
    wire(one, kValueOutput, r, "a");
    wire(lim, "out", r, "b");
    return r;
  }
  // (a, a · right) as a stereo signal.
  DeviceId stereo(DeviceId a, double right) {
    const DeviceId r = atom("mul"), p = atom("pack");
    wire(a, "out", r, "a");
    wire(konst(right), kValueOutput, r, "b");
    wire(a, "out", p, "in0");
    wire(r, "out", p, "in1");
    return p;
  }
  // A lane module nested in the case, its main input fed from (`in`, `port`) when `in` is valid.
  LaneModuleRoles lanes(LaneModule kind, uint32_t n, DeviceId in = {}, std::string_view port = "out") {
    LaneModuleOptions o;
    o.inGroup = group;
    o.lanes = n;
    LaneModuleRoles r;
    take(laneModuleBlocks(ids, kind, o, &r));
    if (in.valid()) wire(in, port, r.group, kMainPort);
    return r;
  }
  // A lane cable of the constants `values` (a Pack with a constant on every input): the Pack group.
  DeviceId laneValues(const std::vector<double>& values) {
    const LaneModuleRoles p = lanes(LaneModule::Pack, static_cast<uint32_t>(values.size()));
    for (size_t i = 0; i < values.size(); ++i) wire(konst(values[i]), kValueOutput, p.lane[i], "x");
    return p.group;
  }
  DelayTapRoles delayTap(DeviceId in, std::string_view port, double timeSeconds) {
    DelayTapOptions o;
    o.inGroup = group;
    o.time = dsp::curvePosition(delayTimeCurve(), timeSeconds, 0.0);
    DelayTapRoles r;
    take(delayTapBlocks(ids, o, &r));
    wire(in, port, r.group, kMainPort);
    return r;
  }
  WireId out(DeviceId from, std::string_view port) { return wire(from, port, group, kGroupOutPort); }
};

struct Song {
  DocumentStore store;
  TrackId track;
  DeviceId group;
  Song() {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "Audio");
    REQUIRE(t.ok());
    REQUIRE(store.dispatch(t->command).ok());
    track = t->tracks.at(0);
  }
  // Pastes `set` (fresh ids: `was` → the pasted id through idOf) and puts its group on the track's main path.
  std::vector<DeviceId> pasted;
  std::vector<DeviceId> source;
  std::vector<std::pair<WireId, WireId>> wires;  // (the set's, the pasted)
  void place(const BlockSet& set) {
    std::vector<WireId> before;
    for (const Wire& w : wiresOf(*store.current())) before.push_back(w.id);
    auto e = ops::pasteBlocks(*store.current(), store.ids(), track, set);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    group = e->devices.at(0);
    pasted = e->devices;
    for (const DevicePtr& d : set.devices) source.push_back(d->id);
    // The pasted wires in the set's order (pasteBlocks keeps it: ids ascend alike).
    std::vector<WireId> now;
    for (const Wire& w : wiresOf(*store.current()))
      if (std::find(before.begin(), before.end(), w.id) == before.end()) now.push_back(w.id);
    REQUIRE(now.size() == set.wires.size());
    std::vector<WireId> was;
    for (const Wire& w : set.wires) was.push_back(w.id);
    std::sort(was.begin(), was.end());
    for (size_t i = 0; i < was.size(); ++i) wires.emplace_back(was[i], now[i]);
    auto p = ops::insertOnPath(*store.current(), store.ids(), group, 0);
    REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
    REQUIRE(store.dispatch(p->command).ok());
  }
  DeviceId idOf(DeviceId was) const {
    for (size_t i = 0; i < source.size() && i < pasted.size(); ++i)
      if (source[i] == was) return pasted[i];
    FAIL("not a pasted block");
    return {};
  }
  WireId idOf(WireId was) const {
    for (const auto& [a, b] : wires)
      if (a == was) return b;
    FAIL("not a pasted wire");
    return {};
  }
  // The main-path link out of the case group (into the mixer).
  WireId mixerLink() const {
    for (const Wire& w : wiresOf(*store.current()))
      if (w.toMixer() && w.from == group) return w.id;
    FAIL("no link into the mixer");
    return {};
  }
};

struct Player {
  std::unique_ptr<app::ProjectLink> link;
  int64_t t = 0;
  explicit Player(const Snapshot& s, bool jit = false) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = jit;
    c.idleUnits = false;
    c.sampleRate = kRate;
    auto l = app::ProjectLink::create(c, s);
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(*l);
    link->play(0);
  }
  void run(uint32_t blocks, std::vector<float>& L, std::vector<float>& R) {
    std::vector<float> l(kBlock), r(kBlock);
    for (uint32_t b = 0; b < blocks; ++b) {
      float* ch[2] = {l.data(), r.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
      }
      t += kBlock;
      L.insert(L.end(), l.begin(), l.end());
      R.insert(R.end(), r.begin(), r.end());
    }
  }
};

struct Rendered {
  std::vector<float> L, R;
  std::string error;                       // the link's last error
  std::vector<std::string> cut;            // per asked wire: its refusal ("" = not cut)
};
inline Rendered render(Song& s, uint32_t blocks, std::vector<WireId> ask = {}, bool jit = false) {
  Player p(s.store.current(), jit);
  Rendered out;
  p.run(blocks, out.L, out.R);
  out.error = p.link->lastError();
  for (const WireId w : ask) out.cut.push_back(p.link->wireError(w));
  return out;
}

inline double peak(const std::vector<float>& x) {
  double m = 0.0;
  for (const float v : x) m = std::max(m, static_cast<double>(std::fabs(v)));
  return m;
}

// Where an undelayed impulse lands, and the stereo track's gain on a centred signal (the pan law: measured, so the
// cases compare what the lanes do, not the mixer).
struct Base {
  size_t index = 0;
  double gain = 1.0;
};
inline Base base() {
  Song s;
  IdSource ids;
  Circuit c(ids);
  c.out(c.impulse(), "out");
  s.place(c.set);
  const Rendered r = render(s, 80);
  REQUIRE(r.error.empty());
  Base b;
  for (size_t i = 0; i < r.L.size(); ++i)
    if (r.L[i] > 0.5f) {
      b.index = i;
      b.gain = r.L[i];
      return b;
    }
  FAIL("no impulse");
  return b;
}

}  // namespace lanes_fixture
