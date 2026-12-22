// MX.7a (docs/plans/MX.md "MX.7a"; pq/document/panel.h "Trace taps"): a panel's scope elements bound to MORE THAN
// THREE signals — a group of generic blocks (one phasor, n products of it), every scope bound to the same n signals
// and showing one slot:
//   lowering   one trace_tap (no signal_tap), one SignalTap resource of 1 + n channels under traceTapPath
//   playback   through the link on the interpreter and the JIT, under RtScope: ring channel 1 + i is signal i, every
//              channel the same samples (slot i = slot 0 · (i + 1) frame by frame); unwatched nothing is written
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/core/tap_ring.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/lower.h"
#include "pq/document/panel.h"
#include "pq/dsp/curve.h"
#include "pq/graph/atoms.h"
#include "playback_fixture.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kRate = 48000.0;

const DeviceLibrary& library() { return playback_fixture::unitsLibrary(); }

struct Doc {
  DocumentStore store;
  TrackId track;
  DeviceId group;
  std::vector<DeviceId> signals;  // signal i: phasor · (i + 1), output "out"
  Doc() {
    store.setDeviceLibrary(&library());
    track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "T")).tracks.at(0);
    group = edit(ops::addDevice(doc(), store.ids(), track, std::string(kGroupDevice), DeviceKind::AudioEffect)).devices.at(0);
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
  void cmd(Command c) {
    const Status st = store.dispatch(std::move(c));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  DeviceId block(std::string patch) {
    const DeviceId b =
        edit(ops::addDevice(doc(), store.ids(), track, std::move(patch), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
    cmd(SetDeviceGroup{b, group});
    return b;
  }
  DeviceId atom(std::string name) { return block(std::string(kAtomDevicePrefix) + name); }
  DeviceId constant(double v) {
    const DeviceId d = block(std::string(kValueDevice));
    cmd(SetParamCurve{d, std::string(kValueParam), dsp::curvePreset(dsp::CurvePreset::Linear, v, v), true});
    return d;
  }
  void wire(DeviceId from, std::string port, DeviceId to, std::string param) {
    edit(ops::connectWire(doc(), store.ids(), from, std::move(port), to, std::move(param)));
  }
  // n signals and the panel: one scope per signal, each bound to all n (the same order) and drawing its own slot.
  void build(uint32_t n) {
    const DeviceId ph = atom("phasor");
    wire(constant(750.0), std::string(kValueOutput), ph, "hz");  // one cycle per block
    for (uint32_t i = 0; i < n; ++i) {
      const DeviceId m = atom("mul");
      wire(ph, "out", m, "a");
      wire(constant(static_cast<double>(i + 1)), std::string(kValueOutput), m, "b");
      signals.push_back(m);
    }
    Panel p;
    p.width = 200.0f;
    p.height = 20.0f * static_cast<float>(n);
    for (uint32_t i = 0; i < n; ++i) {
      PanelElement e;
      e.id = i + 1;
      e.kind = "scope";
      e.x = 0.0f;
      e.y = 20.0f * static_cast<float>(i);
      e.w = 200.0f;
      e.h = 20.0f;
      for (const DeviceId s : signals) e.bindings.push_back(signalBinding(s, "out"));
      e.setField(styleNumber("slot", static_cast<double>(i)));
      p.elements.push_back(std::move(e));
    }
    cmd(SetGroupPanel{group, std::make_shared<const Panel>(std::move(p))});
  }
  const Panel& panel() const { return *findDevice(doc(), group).device->panel; }
};

std::unique_ptr<app::ProjectLink> makeLink(const Snapshot& s, bool jit) {
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = jit;
  c.idleUnits = false;
  c.sampleRate = kRate;
  auto l = app::ProjectLink::create(c, s);
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  REQUIRE((*l)->waitForMetaTables());
  if (jit) REQUIRE((*l)->waitForJit(180.0));
  return std::move(*l);
}

void process(app::ProjectLink& link, uint32_t blocks, int64_t& t) {
  std::vector<float> L(kBlock), R(kBlock);
  for (uint32_t b = 0; b < blocks; ++b) {
    float* ch[2] = {L.data(), R.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
    }
    t += kBlock;
  }
}

size_t atomsNamed(const LoweredProject& low, std::string_view name) {
  size_t k = 0;
  for (const auto& lp : low.patches)
    for (graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
      if (lp->patch.node(n).kind == graph::NodeKind::Atom && graph::atomSignature(lp->patch.node(n).atom).name == name) ++k;
  return k;
}

}  // namespace

TEST_CASE("MX.7a trace tap: scopes bound to 4, 8, 27 signals share one trace_tap; ring channel 1 + i is slot i, the same "
          "samples (interp + JIT, RtScope); unwatched nothing is written") {
  for (const uint32_t n : {4u, 8u, 27u}) {
    CAPTURE(n);
    Doc d;
    d.build(n);
    // One tap for the n scopes: its traces are slots 1 … n − 1.
    const std::vector<PanelTap> taps = panelTaps(d.panel());
    REQUIRE(taps.size() == 1);
    CHECK(taps[0].device == d.signals[0]);
    REQUIRE(taps[0].traces.size() == n - 1);
    for (uint32_t i = 1; i < n; ++i) CHECK(taps[0].traces[i - 1].first == d.signals[i]);
    const std::string path = traceTapPath(taps[0]);
    for (const PanelElement& e : d.panel().elements) CHECK(traceTapPath(e) == path);
    // The lowering: one trace_tap, no signal_tap; one resource of 1 + n channels.
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.slotOf = [](TrackId) { return 0u; };
    lo.clipSlotOf = [](TrackId) { return 0u; };
    lo.metaSlotOf = [](DeviceId, std::string_view, uint32_t) { return 1u; };
    auto low = lower(d.doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    CHECK(atomsNamed(*low, "trace_tap") == 1);
    CHECK(atomsNamed(*low, "signal_tap") == 0);
    REQUIRE(low->metaResources.size() == 1);
    CHECK(low->metaResources[0].device == d.signals[0]);
    CHECK(low->metaResources[0].path == path);
    CHECK(low->metaResources[0].request.kind == meta::ResourceKind::SignalTap);
    CHECK(low->metaResources[0].request.channels == n + 1);
    for (const bool jit : {false, true}) {
      CAPTURE(jit);
      auto link = makeLink(d.store.current(), jit);
      const std::shared_ptr<TapRing> ring = link->metaSignalTap(d.signals[0], path, 0);
      REQUIRE(ring != nullptr);
      CHECK(ring->channels() == n + 1);
      int64_t t = 0;
      process(*link, 4, t);  // unwatched
      CHECK(link->lastError().empty());
      CHECK(ring->written() == 0);
      ring->addReader();
      process(*link, 8, t);
      CHECK(link->lastError().empty());
      const uint64_t w = ring->written();
      REQUIRE(w == 8 * kBlock);
      std::vector<float> first(w), x(w);
      REQUIRE(ring->read(1, 0, static_cast<uint32_t>(w), first.data()) == w);
      float lo0 = first[0], hi0 = first[0];
      for (const float v : first) lo0 = std::min(lo0, v), hi0 = std::max(hi0, v);
      CHECK(lo0 >= 0.0f);
      CHECK(hi0 - lo0 > 0.9f);  // the phasor's ramp (a cycle per block)
      for (uint32_t i = 1; i < n; ++i) {
        CAPTURE(i);
        REQUIRE(ring->read(1 + i, 0, static_cast<uint32_t>(w), x.data()) == w);
        uint32_t wrong = 0;
        for (uint64_t f = 0; f < w; ++f) wrong += x[f] != first[f] * static_cast<float>(i + 1);  // the same frame's phasor
        CHECK(wrong == 0);
      }
      REQUIRE(ring->read(0, 0, static_cast<uint32_t>(w), x.data()) == w);  // the clock: transport.beat
      for (const float v : x) REQUIRE(std::isfinite(v));
      ring->removeReader();
    }
  }
}
