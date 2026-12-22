// PF.9: the hand-built band-pass of bug 2026-12-08_20-53-17 as ONE Math module on a track's path, against the native
// filter in the same place — through the playback path (doc::lower → ProjectLink → Engine, JIT images).
// One MIDI track: the default instrument holding a 3-note chord → [the module]. Cost of a module = its row − "none".
//   math, constants     cutoff and Q typed as numbers into the program (the coefficients fold at compile time)
//   math, knobs         cutoff and Q from two value blocks (param rate: knobs at rest)
//   math, knobs moving  the same with the cutoff knob written every block (a drag / automation: the ramps run)
//   math, audio rate    the cutoff from a 3 Hz sine (a cable: the coefficients are audio-rate signals)
//   svf …               the `svf` atom (mode band-pass, one stage) in the same place, fed the same ways
// Registered by pq_bench_math_drag's main (bench_math_drag.cpp).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/core/time.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_math.h"
#include "pq/document/math_expr.h"
#include "pq/document/store.h"
#include "pq/dsp/curve.h"
#include "pq_bench.h"

using namespace pq;
using namespace pq::doc;

engine::UnitBackend benchDumpBackend();  // bench_math_drag.cpp: PQ_BENCH_DUMP (fn null: off)

namespace {

constexpr double kRate = 48000.0;
constexpr uint32_t kBlock = 64;

enum class Feed { Constants, Knobs, KnobsMoving, Audio };
enum class Module { None, Math, Svf };

struct Band {
  DocumentStore store;
  ListenerId sub{};
  std::unique_ptr<app::ProjectLink> link;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  int64_t time = 0;
  TrackId track;
  DeviceId cutoffKnob;
  uint32_t moves = 0;

  ops::Edit edit(const ops::EditResult& e) {
    if (!e.ok()) {
      std::fprintf(stderr, "edit: %s\n", e.error().message.c_str());
      std::exit(5);
    }
    if (!store.dispatch(e->command).ok()) std::exit(5);
    return *e;
  }
  const Project& doc() const { return *store.current(); }
  DeviceId off(std::string patch) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::move(patch), DeviceKind::AudioEffect, ops::kOffPath)).devices.at(0);
  }
  DeviceId on(std::string patch) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::move(patch), DeviceKind::AudioEffect)).devices.at(0);
  }
  void wire(DeviceId from, std::string port, DeviceId to, std::string param) {
    (void)edit(ops::connectWire(doc(), store.ids(), from, std::move(port), to, std::move(param)));
  }
  // A value block over [lo, hi] at `v`.
  DeviceId knob(double lo, double hi, double v) {
    const DeviceId d = off(std::string(kValueDevice));
    if (!store.dispatch(SetParamCurve{d, std::string(kValueParam), dsp::curvePreset(dsp::CurvePreset::Linear, lo, hi), true}).ok())
      std::exit(5);
    (void)edit(ops::setDeviceParam(doc(), d, std::string(kValueParam), (v - lo) / (hi - lo)));
    return d;
  }
  // The cutoff's source: a knob, or (Audio) 1200 + 800 · a 3 Hz sine.
  std::pair<DeviceId, std::string> cutoffSource(Feed feed) {
    if (feed != Feed::Audio) {
      cutoffKnob = knob(20.0, 20000.0, 1000.0);
      return {cutoffKnob, std::string(kValueOutput)};
    }
    const DeviceId sine = off(std::string(kAtomDevicePrefix) + "sine_hz");
    wire(knob(0.0, 10.0, 3.0), std::string(kValueOutput), sine, "hz");
    const DeviceId m = off(std::string(kModuleItemPrefix) + "math");
    (void)edit(ops::setMathEquation(doc(), store.ids(), m, "1200 + 800 * A"));
    wire(sine, "out", m, std::string(kMainPort));
    return {m, std::string(kMainPort)};
  }

  Band(Module module, Feed feed) {
    track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Midi)).tracks.at(0);
    NoteClip c;
    c.id = store.ids().clip();
    c.start = 0;
    c.length = 1000 * kPpq;
    std::vector<Note> notes;
    for (uint32_t v = 0; v < 3; ++v) {
      Note n;
      n.id = store.ids().note();
      n.start = 0;
      n.length = 1000 * kPpq;
      n.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>(v * 5) - 12, 0);
      n.velocity = 90.0f;
      notes.push_back(n);
    }
    c.notes = NoteSeq::fromNotes(std::move(notes)).value();
    if (!store.dispatch(AddClip{track, std::make_shared<const NoteClip>(std::move(c))}).ok()) std::exit(6);
    if (module == Module::Math) {
      const DeviceId g = on(std::string(kModuleItemPrefix) + "math");
      const char* cut = feed == Feed::Constants ? "1000" : "C";
      const char* q = feed == Feed::Constants ? "2" : "B";
      const std::string text = std::string("W = 2 * pi * ") + cut + " / sr\nm2 = sin(W) / (2 * " + q +
                               ")\nm3 = (1 - m2) / (1 + m2)\nm4 = -2 * cos(W) / (1 + m2)\n"
                               "m5 = m3 * A + m4 * A[-1] + A[-2] - m4 * m5[-1] - m3 * m5[-2]\n(A - m5) / 2";
      (void)edit(ops::setMathEquation(doc(), store.ids(), g, text));
      if (feed != Feed::Constants) {
        const std::optional<MathInfo> mi = mathInfo(doc(), g);
        if (!mi || !mi->roles.sides[1].valid() || !mi->roles.sides[2].valid()) {
          std::fprintf(stderr, "the Math module has no B / C side\n");
          std::exit(7);
        }
        const auto src = cutoffSource(feed);
        wire(src.first, src.second, mi->roles.sides[2].in, std::string(kMainPort));
        wire(knob(0.1, 20.0, 2.0), std::string(kValueOutput), mi->roles.sides[1].in, std::string(kMainPort));
      }
    } else if (module == Module::Svf) {
      const DeviceId f = on(std::string(kAtomDevicePrefix) + "svf");
      (void)edit(ops::setDeviceSetting(doc(), f, "mode", 2.0));
      const auto src = cutoffSource(feed == Feed::Constants ? Feed::Knobs : feed);  // (a knob at rest: the kernel's constant path)
      wire(src.first, src.second, f, "cutoff");
      wire(knob(0.1, 20.0, 2.0), std::string(kValueOutput), f, "q");
    }
    app::LinkConfig cfg;
    cfg.compileThread = false;
    cfg.sleepAfterMs = 0.0f;
    cfg.blockFrames = kBlock;
    cfg.jit = true;
    if (const engine::UnitBackend dump = benchDumpBackend(); dump.fn != nullptr) cfg.jitBackend = dump;
    auto made = app::ProjectLink::create(cfg, store.current());
    if (!made.ok()) {
      std::fprintf(stderr, "%s\n", made.error().message.c_str());
      std::exit(3);
    }
    link = std::move(made.value());
    sub = store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    link->setLoop(views::TransportLoop{0, 60 * kPpq, true});
    link->play(0);
    for (int i = 0; i < 400000; ++i) {
      const app::JitStats js = link->jitStats();
      if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages) break;
      run();
    }
    const app::LinkStats& st = link->stats();
    if (link->jitStats().errors != 0) std::fprintf(stderr, "  (JIT errors: interpreted)\n");
    if (st.refusedWires != 0 || st.invalidWires != 0 || st.typeCutWires != 0)
      std::fprintf(stderr, "  (wires refused / invalid / cut: %u / %u / %u)\n", st.refusedWires, st.invalidWires, st.typeCutWires);
    link->collect();
    for (uint32_t i = 0; i < 48000 / kBlock; ++i) run();
  }
  ~Band() { store.unsubscribe(sub); }
  void run() {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
    time += kBlock;
  }
  void move() {  // the cutoff knob, a new position (≈ 400 … 1200 Hz)
    ++moves;
    (void)store.dispatch(SetDeviceParam{cutoffKnob, std::string(kValueParam), 0.04 + 0.02 * std::sin(moves * 0.01)});
  }
};

void band(bench::Runner& runner, const char* name, Module module, Feed feed) {
  runner.add(std::string("bandpass/") + name, [=, n = std::string(name)](bench::Context& c) {
    Band b(module, feed);
    float peak = 0.0f;
    const bool moving = feed == Feed::KnobsMoving;
    double moveNs = 0.0;
    if (moving) {  // this thread plays the UI too: the dispatch alone is measured on a second rig and taken off
      Band probe(module, Feed::Knobs);
      moveNs = c.measure([&] { probe.move(); }, 1, "ns/dispatch", "(the edit alone)").medianNs;
    }
    const bench::Stats s = c.measure([&] {
      if (moving) b.move();
      b.run();
      for (uint32_t i = 0; i < kBlock; ++i) peak = std::max(peak, std::fabs(b.l[i]));
    }, 1, "ns/block");
    std::printf("  bandpass/%-22s %8.3f ns/frame  %6.3f %% of a core  (out peak %.3f)\n", n.c_str(), (s.medianNs - moveNs) / kBlock,
                100.0 * (s.medianNs - moveNs) / (1e9 * kBlock / kRate), static_cast<double>(peak));
  });
}

}  // namespace

void addBandRows(bench::Runner& runner) {
  band(runner, "none", Module::None, Feed::Constants);
  band(runner, "math, constants", Module::Math, Feed::Constants);
  band(runner, "math, knobs", Module::Math, Feed::Knobs);
  band(runner, "math, knobs moving", Module::Math, Feed::KnobsMoving);
  band(runner, "math, audio rate", Module::Math, Feed::Audio);
  band(runner, "svf, knobs", Module::Svf, Feed::Knobs);
  band(runner, "svf, knobs moving", Module::Svf, Feed::KnobsMoving);
  band(runner, "svf, audio rate", Module::Svf, Feed::Audio);
}
