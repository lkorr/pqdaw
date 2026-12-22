// MX.19 (docs/plans/MX.md "MX.19"; pq/engine/project_program.h "State reset"; pq/app/project_link.h resetDeviceState):
// Reset — a block's running state back to a fresh compile's, live, without a compile. (Per voice and the parallel
// oracle at engine level: tests/engine/test_parallel.cpp "MX.19 oracle".)
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/core/tap_ring.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_math.h"
#include "pq/document/math_expr.h"
#include "pq/document/panel.h"
#include "pq/dsp/curve.h"
#include "pq/engine/project_program.h"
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
  Doc() {
    store.setDeviceLibrary(&library());
    track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "T")).tracks.at(0);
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
    return edit(ops::addDevice(doc(), store.ids(), track, std::move(patch), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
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
  void toMixer(DeviceId from) {
    Wire w;
    w.from = from;
    w.port = std::string(kMainPort);
    w.mixer = track;
    edit(ops::connect(doc(), store.ids(), w));
  }
  DeviceId math(std::string_view text) {
    const DeviceId g = edit(ops::addDevice(doc(), store.ids(), track, std::string(kModuleItemPrefix) + "math",
                                           DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
    edit(ops::setMathEquation(doc(), store.ids(), g, text));
    return g;
  }
  void type(DeviceId value, double units) {
    const dsp::Curve& c = *findDevice(doc(), value).device->curve(kValueParam);
    edit(ops::setDeviceParam(doc(), value, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, units), 0.5)));
  }
  MathInfo info(DeviceId g) const {
    const std::optional<MathInfo> m = mathInfo(doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  const Device& dev(DeviceId d) const { return *findDevice(doc(), d).device; }
};

const PanelElement& traceElement(const Device& g) {
  REQUIRE(g.hasPanel());
  for (const PanelElement& e : g.panel->elements)
    if (!elementTraces(e).empty()) return e;
  FAIL("no trace scope");
  return g.panel->elements.front();
}

// A Math module's Out as its trace tap records it (channel 1 + its letters).
struct OutTap {
  std::shared_ptr<TapRing> ring;
  uint32_t channel = 0;
  OutTap(app::ProjectLink& link, const Doc& d, DeviceId g) {
    const PanelElement& e = traceElement(d.dev(g));
    ring = link.metaSignalTap(e.binding(0)->device, traceTapPath(e), 0);
    REQUIRE(ring != nullptr);
    ring->addReader();
    uint32_t letters = 0;
    for (const MathSide& s : d.info(g).roles.sides) letters += s.valid() ? 1 : 0;
    channel = 1 + letters;
  }
  ~OutTap() { ring->removeReader(); }
  std::vector<float> read(uint64_t from, uint32_t n, uint32_t ch) const {
    std::vector<float> v(n);
    REQUIRE(ring->read(ch, from, n, v.data()) == n);
    return v;
  }
  std::vector<float> out(uint64_t from, uint32_t n) const { return read(from, n, channel); }
};

struct Rig {
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub{};
  DocumentStore* store = nullptr;
  int64_t t = 0;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock), outL;
  Rig(Doc& d, bool jit) : store(&d.store) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = jit;
    c.sampleRate = kRate;
    auto made = app::ProjectLink::create(c, d.store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(*made);
    sub = d.store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    REQUIRE(link->waitForMetaTables());
    if (jit) REQUIRE(link->waitForJit(180.0));
  }
  ~Rig() { store->unsubscribe(sub); }
  void run(uint32_t blocks) {
    for (uint32_t b = 0; b < blocks; ++b) {
      float* ch[2] = {l.data(), r.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
      }
      t += kBlock;
      outL.insert(outL.end(), l.begin(), l.end());
    }
  }
  engine::ProjectProgram& program() { return *link->engine().program(); }
};

bool finite(const std::vector<float>& v, size_t from = 0) {
  for (size_t i = from; i < v.size(); ++i)
    if (!std::isfinite(v[i])) return false;
  return true;
}

// Diagnostics: the layout entries of `keys` in unit `u`'s current image holding a non-finite float word (any group).
uint32_t nonFiniteEntries(engine::ProjectProgram& prog, uint32_t u, const std::vector<uint64_t>& keys) {
  auto* image = const_cast<engine::ProgramImage*>(prog.current(u));
  if (image == nullptr) return 0;
  const engine::StateArena a = image->stateArena();
  uint32_t n = 0;
  for (const graph::StateEntry& e : image->stateLayout().entries) {
    if (e.side || !std::binary_search(keys.begin(), keys.end(), e.key)) continue;
    const uint32_t groups = e.arena == graph::Poly::Voice ? a.voiceGroups : 1u;
    bool bad = false;
    for (uint32_t g = 0; g < groups && !bad; ++g) {
      const std::byte* p = e.arena == graph::Poly::Voice ? a.voice + static_cast<size_t>(g) * a.voiceStride + e.offset : a.global + e.offset;
      for (uint32_t w = 0; w + 4 <= e.size && !bad; w += 4) {
        uint32_t bits;
        std::memcpy(&bits, p + w, 4);
        bad = (bits & 0x7F800000u) == 0x7F800000u && bits != 0xFFFFFFFFu;  // (an all-ones word is a bool mask)
      }
    }
    n += bad ? 1u : 0u;
  }
  return n;
}

// The scene: M1 = A + B · y[−1] (A typed 1, B typed 1.5: it blows up to inf within ~220 samples) → M2, a one-pole
// (latches M1's inf) → the mixer; M3, a comb A + 0.5 · y[−100] on a pulse, beside them → the mixer (a sibling with a tail
// of its own); on the master's path MM, a one-pole of its own (latches what the track sends). Two links on the same
// document: one gets the reset, the other never does (the reference for what the reset must not touch).
struct Scene {
  Doc d;
  DeviceId m1, m2, m3, mm;
  Scene() {
    m1 = d.math("A + B * y[-1]");
    d.type(d.info(m1).roles.sides[0].value, 1.0);
    d.type(d.info(m1).roles.sides[1].value, 1.5);
    m2 = d.math("0.5 * A + 0.5 * y[-1]");
    d.wire(m1, std::string(kMainPort), m2, std::string(kMainPort));
    d.toMixer(m2);
    const DeviceId pulse = d.atom("pulse");
    d.wire(d.constant(2048.0 / kRate), std::string(kValueOutput), pulse, "period");
    m3 = d.math("A + 0.5 * y[-100]");
    d.wire(pulse, "out", m3, std::string(kMainPort));
    d.toMixer(m3);
    const TrackId master = d.doc().master->id;
    mm = d.edit(ops::addDevice(d.doc(), d.store.ids(), master, std::string(kModuleItemPrefix) + "math", DeviceKind::AudioEffect,
                               kAppend)).devices.at(0);
    d.edit(ops::setMathEquation(d.doc(), d.store.ids(), mm, "0.5 * A + 0.5 * y[-1]"));
  }
};

uint32_t unitOfTrack(app::ProjectLink& link, DeviceId dev) {
  for (const app::ProjectLink::ResetKeys& k : link.resetKeys(dev.value))
    if (!k.own.empty()) return k.unit;
  FAIL("no unit runs the block");
  return 0;
}

}  // namespace

TEST_CASE("MX.19 Reset: a Math feedback loop blew up (inf latched in it, in the one-pole it feeds and in the master's) — "
          "Reset on it plays it again from rest at the next block, exactly its equation from zero state; what it fed is "
          "cleared (it was non-finite), the sibling comb keeps its tail bit for bit; no compile, no JIT image; interpreter "
          "and JIT, every block under RtScope on the test pool") {
  for (const bool jit : {false, true}) {
    CAPTURE(jit);
    Scene s;
    Doc& d = s.d;
    Rig r(d, jit), ref(d, jit);
    OutTap t1(*r.link, d, s.m1), t2(*r.link, d, s.m2), t3(*r.link, d, s.m3), tm(*r.link, d, s.mm), t3ref(*ref.link, d, s.m3);
    r.run(32);
    ref.run(32);
    const uint32_t track = unitOfTrack(*r.link, s.m1), master = unitOfTrack(*r.link, s.mm);
    CHECK(track != master);
    // What the explosion left: inf in M1's y[−1], in M2's, in the master's one-pole.
    const auto keysOf = [&](DeviceId dev, uint32_t unit) {
      for (const app::ProjectLink::ResetKeys& k : r.link->resetKeys(dev.value))
        if (k.unit == unit) return k.own;
      return std::vector<uint64_t>{};
    };
    CHECK(nonFiniteEntries(r.program(), track, keysOf(s.m1, track)) >= 1);
    CHECK(nonFiniteEntries(r.program(), track, keysOf(s.m2, track)) >= 1);
    CHECK(nonFiniteEntries(r.program(), master, keysOf(s.mm, master)) >= 1);
    CHECK(nonFiniteEntries(r.program(), track, keysOf(s.m3, track)) == 0);
    // SW.B3: the device never gets the inf: the engine writes 0 where the master is non-finite and counts the block.
    CHECK(finite(r.outL, r.outL.size() - kBlock));
    CHECK(r.link->engine().stats().nonFiniteBlocks > 0);
    CHECK(r.link->engine().nonFiniteBlocks() == r.link->engine().stats().nonFiniteBlocks);
    // SW.B4: the status line names the track (its meter bus went non-finite) before the master it reached, and Reset
    // State; once per 5 s at most.
    {
      const std::string note = r.link->reportNonFinite();
      MESSAGE(note);
      const size_t atTrack = note.find("from '"), atMaster = note.find("the master"), reset = note.find("Reset State");
      CHECK(atTrack != std::string::npos);
      CHECK(atMaster != std::string::npos);
      CHECK(atTrack < atMaster);
      CHECK(reset != std::string::npos);
      CHECK(r.link->lastError() == note);
      r.run(1);
      ref.run(1);  // (the two links stay block for block together: the sibling comb is compared below)
      CHECK(r.link->reportNonFinite().empty());  // (rate-limited)
    }
    // B back to 0.5 (a param write): the loop stays at inf — the state holds it.
    d.type(d.info(s.m1).roles.sides[1].value, 0.5);
    r.link->flush();
    ref.link->flush();
    r.run(8);
    ref.run(8);
    CHECK_FALSE(finite(t1.out(t1.ring->written() - kBlock, kBlock)));
    const uint64_t compiles = r.link->stats().compiles, published = r.link->compilesPublished();
    const uint64_t jitWanted = r.link->jitStats().wanted;
    const uint64_t at = t1.ring->written(), at3 = t3.ring->written(), at3ref = t3ref.ring->written();
    CHECK(r.link->resetDeviceState(s.m1.value));
    constexpr uint32_t kAfter = 24;
    const uint64_t badBefore = r.link->engine().stats().nonFiniteBlocks;
    const uint64_t refBadBefore = ref.link->engine().stats().nonFiniteBlocks;
    r.run(kAfter);
    ref.run(kAfter);
    r.link->flush();
    CHECK(r.link->stats().compiles == compiles);
    CHECK(r.link->compilesPublished() == published);
    CHECK(r.link->jitStats().wanted == jitWanted);
    CHECK(r.program().unitStats(track).resets == 1);
    CHECK(r.program().unitStats(track).downstreamResets == 1);
    CHECK(r.program().unitStats(master).downstreamResets == 1);
    // M1 from the block after the request: its equation from zero state, fed the A and B it read.
    const uint32_t n = kAfter * kBlock;
    const std::vector<float> a = t1.read(at, n, 1), b = t1.read(at, n, 2), y = t1.out(at, n);
    CHECK(y[0] == a[0]);  // (y[−1] = 0)
    MathExprSimulator sim(*parseMathExpr("A + B * y[-1]"));
    std::array<double, kMathLetters> v{};
    uint32_t off = 0;
    for (uint32_t f = 0; f < n; ++f) {
      v[0] = a[f], v[1] = b[f];
      const double want = sim.step(v, kMathDefaultTolerance);
      if (!(std::fabs(static_cast<double>(y[f]) - want) <= 1e-5 * std::max(1.0, std::fabs(want))) && off++ == 0)
        MESSAGE("first frame off " << f << ": " << y[f] << " want " << want);
    }
    CHECK(off == 0);
    CHECK(finite(t2.out(at, n)));
    CHECK(finite(tm.out(tm.ring->written() - n, n)));
    CHECK(finite(r.outL, r.outL.size() - n));
    CHECK(r.link->engine().stats().nonFiniteBlocks == badBefore);  // (nothing was non-finite before the guard either)
    // The sibling comb: the same samples as in the link that was never reset (its tail kept through the reset).
    CHECK(t3.out(at3, n) == t3ref.out(at3ref, n));
    float tail = 0.0f;
    for (float x : t3.out(at3, n)) tail = std::max(tail, std::fabs(x));
    CHECK(tail > 1e-3f);  // (a decaying echo, 0.5^k, carried through the reset)
    // The link that was never reset never recovers (every block non-finite at the master; the device gets 0).
    CHECK(ref.link->engine().stats().nonFiniteBlocks - refBadBefore == kAfter);
    CHECK(finite(ref.outL, ref.outL.size() - kBlock));
  }
}

TEST_CASE("MX.19 Reset on a healthy block: only its own state — what it feeds (a finite output) keeps its state") {
  Scene s;
  Doc& d = s.d;
  d.type(d.info(s.m1).roles.sides[1].value, 0.5);  // (no explosion)
  Rig r(d, false);
  r.run(16);
  const uint32_t track = unitOfTrack(*r.link, s.m1), master = unitOfTrack(*r.link, s.mm);
  CHECK(r.link->resetDeviceState(s.m1.value));
  r.run(4);
  CHECK(r.program().unitStats(track).resets == 1);
  CHECK(r.program().unitStats(track).downstreamResets == 0);
  CHECK(r.program().unitStats(master).resets == 1);  // (taken, with nothing of its own to reset)
  CHECK(r.program().unitStats(master).downstreamResets == 0);
  CHECK(r.program().unitStats(track).resetEntries >= 1);
  // A block that does not exist: nothing sent.
  CHECK_FALSE(r.link->resetDeviceState(999999u));
}
