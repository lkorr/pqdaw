// DR.1 (docs/plans/DR.md "DR.1": "a silent pad must cost ~nothing"): what the Drum Sampler costs through the whole
// playback path (doc::lower → ProjectLink → Engine), per 64-frame engine block at 48 kHz, JIT images, the transport
// playing a 1-bar loop at 120 BPM. One MIDI track; every pad's sample a 0.25 s decaying noise burst (the crash 1.5 s).
//   drums/16 pads idle            16 loaded pads, no notes: the unit sleeps (ProjectConfig::idleUnits, as the app runs)
//   drums/16 pads idle awake      the same with the idle-unit skip off: what the kit costs when its unit must run
//                                 without a voice (the 16 chain mixers; no voice group runs)
//   drums/16 pads pattern         a busy bar over 6 pads: hat on every 16th (an open hat on the last of each beat,
//                                 choked by the next closed one), kick on 1 and 3 + a pickup, snare on 2 and 4, a tom
//                                 and a perc twice each — 28 notes a bar
//   drums/6 pads pattern          the same bar on a kit cut down to those 6 pads (how the cost scales with pads:
//                                 every voice runs every pad's Sampler, drum_kit.h)
//   drums/1 sampler pattern       the same 28 notes on ONE stock Sampler (One-Shot, its sample the hat's): what the
//                                 voices cost without the rack
//   drums/1 sampler pattern pitch env 0 / pitch env   DS.1: that Sampler with its Pitch Envelope switched on, at Amount
//                                 0 and at +1200 cents (the off row above is every Sampler as made: no envelope work)
//   drums/empty track             a MIDI track without an instrument (the floor: the mixer path)
// DR.3 (the Drum Sequencer note stage, pq/engine/drum_seq.h): the same 16-pad kit with six pads tagged (Kick, Snare,
// Hat, Open Hat, Tom, Perc) —
//   drums/16 pads sequencer       a Drum Sequencer before the kit, a gate note held over the looped bar: the stage
//                                 builds the bar (drumBar, once per bar) and plays it
//   drums/16 pads sequencer flat  the same notes from a clip: that track Flattened (the device off). The difference
//                                 of the two rows is the stage.
// The rows are ns per block; "% of a core" = ns / 1 333 333 (one block period).
// Release / ship build. Usage: pq_bench_drum_sampler [runner options]. DQ.1a: PQ_BENCH_SAMPLE=<file> adds a sampling
// profile per row (symbolize_samples.py with the linker map), PQ_BENCH_INTERP=1 runs the interpreter (kernels by name).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "pq/app/note_stage_render.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/time.h"
#include "pq/document/commands.h"
#include "pq/document/drum_kit.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_instruments.h"
#include "pq/document/main_path.h"
#include "pq/document/note_devices.h"
#include "pq/document/note_flatten.h"
#include "pq/document/store.h"
#include "pq/engine/wav_file.h"
#include "pq/meta/sampler.h"
#include "pq_bench.h"
#include "pq_bench_sampler.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kRate = 48000.0;

void must(bool ok, const char* what) {
  if (ok) return;
  std::fprintf(stderr, "bench_drum_sampler: %s\n", what);
  std::exit(2);
}

// A decaying noise burst of `seconds` (mono, 48 kHz), written once per length to the temp directory.
std::string burst(double seconds) {
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "pq_bench_drum_sampler";
  std::error_code ec;
  fs::create_directories(dir, ec);
  const fs::path p = dir / ("burst_" + std::to_string(static_cast<int>(seconds * 1000.0)) + ".wav");
  if (!fs::exists(p)) {
    std::vector<float> x(static_cast<size_t>(seconds * kRate));
    uint32_t s = 0x1234567u;
    for (size_t i = 0; i < x.size(); ++i) {
      s = s * 1664525u + 1013904223u;
      const double n = static_cast<double>(s >> 8) / 8388608.0 - 1.0;
      x[i] = static_cast<float>(0.5 * n * std::exp(-6.0 * static_cast<double>(i) / static_cast<double>(x.size())));
    }
    must(engine::writeWav(p, {x}, static_cast<uint32_t>(kRate)).ok(), "cannot write the sample");
  }
  const std::u8string u = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(u.data()), u.size());
}

enum class Kind { Kit16, Kit6, OneSampler, OneSamplerPitch0, OneSamplerPitch, Empty };
enum class Notes { None, Clip, Sequencer, Flattened };  // the drawn bar; DR.3: a gate note through a Drum Sequencer, that flattened

struct Hit {
  int32_t pad;     // 0 kick, 1 snare, 2 hat, 3 open hat, 4 tom, 5 perc
  double beat;     // in the bar (4 beats)
  float velocity;
};
std::vector<Hit> bar() {
  std::vector<Hit> h;
  for (int s = 0; s < 16; ++s) h.push_back({s % 4 == 3 ? 3 : 2, s * 0.25, s % 2 == 0 ? 100.0f : 70.0f});
  for (const double b : {0.0, 2.0, 3.75}) h.push_back({0, b, 120.0f});
  for (const double b : {1.0, 3.0}) h.push_back({1, b, 115.0f});
  for (const double b : {1.5, 3.5}) h.push_back({4, b, 90.0f});
  for (const double b : {0.75, 2.75}) h.push_back({5, b, 80.0f});
  return h;
}

struct Rig {
  DocumentStore store;
  std::unique_ptr<app::ProjectLink> link;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  int64_t time = 0;

  void run(const ops::EditResult& e) {
    must(e.ok(), e.ok() ? "" : e.error().message.c_str());
    must(store.dispatch(e->command).ok(), "dispatch refused");
  }
  SampleId sample(double seconds) {
    const std::string path = burst(seconds);
    SampleRef s;
    s.id = store.ids().sample();
    s.path = path;
    s.size = std::filesystem::file_size(std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(path.data()), path.size())));
    s.frames = static_cast<int64_t>(seconds * kRate);
    s.rate = kRate;
    s.channels = 1;
    s.displayName = "burst";
    must(store.dispatch(Command{AddSample{s}}).ok(), "AddSample refused");
    return s.id;
  }

  Rig(Kind kind, Notes what, bool idle) {
    const bool notes = what != Notes::None;
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "Drums");
    run(t);
    const TrackId track = t->tracks.at(0);
    {
      std::vector<DeviceId> heads;
      for (const Device* d : mainPath(*store.current(), *findTrackPtr(*store.current(), track)).blocks) heads.push_back(d->id);
      if (!heads.empty()) run(ops::deleteDevices(*store.current(), heads));
    }
    const SampleId shortS = sample(0.25), longS = sample(1.5);
    if (kind == Kind::Kit16 || kind == Kind::Kit6) {
      const ops::EditResult add = ops::addDevice(*store.current(), store.ids(), track, std::string(kModuleItemPrefix) + "drum_sampler",
                                                 DeviceKind::Instrument, 0);
      run(add);
      const DeviceId drums = add->devices.at(0);
      std::optional<DrumKit> kit = drumKitOf(*store.current(), drums);
      must(kit.has_value() && kit->pads.size() == kDrumPads, "no kit");
      if (kind == Kind::Kit6) {
        std::vector<DeviceId> gone;
        for (uint32_t k = 6; k < kDrumPads; ++k) gone.push_back(kit->pads[k].chain);
        run(ops::deleteChains(*store.current(), store.ids(), gone));
        kit = drumKitOf(*store.current(), drums);
        must(kit.has_value() && kit->pads.size() == 6, "the kit was not cut to 6 pads");
      }
      for (size_t k = 0; k < kit->pads.size(); ++k)
        run(ops::setSamplerSample(*store.current(), kit->pads[k].sampler, k == 12 ? longS : shortS, std::nullopt, {}));
      run(ops::setDrumRole(*store.current(), kit->pads[2].chain, DrumRole::Hat));
      run(ops::setDrumRole(*store.current(), kit->pads[3].chain, DrumRole::OpenHat));
      if (what == Notes::Sequencer || what == Notes::Flattened) {  // DR.3: the roles the sequencer plays
        run(ops::setDrumRole(*store.current(), kit->pads[0].chain, DrumRole::Kick));
        run(ops::setDrumRole(*store.current(), kit->pads[1].chain, DrumRole::Snare));
        run(ops::setDrumRole(*store.current(), kit->pads[4].chain, DrumRole::Tom));
        run(ops::setDrumRole(*store.current(), kit->pads[5].chain, DrumRole::Perc));
        run(ops::addDevice(*store.current(), store.ids(), track, noteDevicePatch("drum_sequencer"), DeviceKind::AudioEffect));
      }
    } else if (kind == Kind::OneSampler || kind == Kind::OneSamplerPitch0 || kind == Kind::OneSamplerPitch) {
      IdSource local;
      SamplerOptions so;
      so.sample = shortS.value;
      so.mode = static_cast<uint32_t>(meta::SamplerMode::OneShot);
      const ops::EditResult pasted = ops::pasteBlocksAtNotes(*store.current(), store.ids(), track, samplerBlocks(local, so));
      run(pasted);
      if (kind != Kind::OneSampler) {  // DS.1: its Pitch Envelope on, at Amount 0 or +1200 cents
        const DeviceId group = pasted->devices.at(0);
        DeviceId env, amount;
        forEachDevice(*store.current(), [&](const Device& d, const Track&) {
          if (d.group == group && d.name == "Pitch Envelope") env = d.id;
          if (d.group == group && d.name == "Pitch Amount") amount = d.id;
        });
        must(env.valid() && amount.valid(), "no Pitch Envelope");
        const DeviceId one[] = {env};
        run(ops::setDevicesActive(*store.current(), one, true));
        if (kind == Kind::OneSamplerPitch)
          run(ops::setDeviceParam(*store.current(), amount, std::string(kValueParam), (1200.0 + kPitchEnvMaxCents) / (2.0 * kPitchEnvMaxCents)));
      }
    }
    if (what == Notes::Sequencer || what == Notes::Flattened) {
      NoteClip c;
      c.id = store.ids().clip();
      c.start = 0;
      c.length = 4 * kPpq;
      Note n;
      n.id = store.ids().note();
      n.start = 0;
      n.length = 4 * kPpq;
      n.pitch = tuning::PitchId::fromDegree(0, 0);
      c.notes = NoteSeq::fromNotes({n}).value();
      must(store.dispatch(AddClip{track, std::make_shared<const NoteClip>(std::move(c))}).ok(), "AddClip refused");
      if (what == Notes::Flattened) {
        app::NoteStageRenderOptions o;
        o.sampleRate = kRate;
        auto gen = app::renderTrackNoteStages(*store.current(), track, o);
        must(gen.ok() && gen->any && !gen->clips.empty() && gen->clips[0].notes.size() > 8, "the sequencer generated nothing");
        run(ops::flattenNoteStages(*store.current(), store.ids(), track, gen->clips));
      }
    } else if (notes) {
      NoteClip c;
      c.id = store.ids().clip();
      c.start = 0;
      c.length = 4 * kPpq;
      std::vector<Note> ns;
      for (const Hit& h : bar()) {
        Note n;
        n.id = store.ids().note();
        n.start = static_cast<Ticks>(std::llround(h.beat * static_cast<double>(kPpq)));
        n.length = kPpq / 8;
        n.pitch = tuning::PitchId::fromDegree(kDrumFirstKey + h.pad - 60, 0);
        n.velocity = h.velocity;
        ns.push_back(n);
      }
      c.notes = NoteSeq::fromNotes(std::move(ns)).value();
      must(store.dispatch(AddClip{track, std::make_shared<const NoteClip>(std::move(c))}).ok(), "AddClip refused");
    }
    LoopRegion loop;
    loop.start = 0;
    loop.end = 4 * kPpq;
    loop.enabled = true;
    must(store.dispatch(Command{SetLoop{loop}}).ok(), "SetLoop refused");
    app::LinkConfig cfg;
    cfg.compileThread = false;
    cfg.sleepAfterMs = 0.0f;
    cfg.jit = std::getenv("PQ_BENCH_INTERP") == nullptr;  // DQ.1a: PQ_BENCH_INTERP=1 profiles the interpreter (per kernel)
    cfg.idleUnits = idle;
    cfg.voiceCones = std::getenv("PQ_BENCH_NO_CONES") == nullptr;  // DQ.1a: A/B of the voice cones
    cfg.sampleRate = kRate;
    auto made = app::ProjectLink::create(cfg, store.current());
    must(made.ok(), made.ok() ? "" : made.error().message.c_str());
    link = std::move(made.value());
    must(link->waitForSamples(30.0), "samples not resident");
    link->flush();
    link->setLoop(views::TransportLoop{0, 4 * kPpq, true});  // the transport's loop is the link's, not the document's
    link->play(0);
    for (int i = 0; i < 200000; ++i) {
      const app::JitStats js = link->jitStats();
      if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages) break;
      block();
    }
    link->collect();
    for (int i = 0; i < 3000; ++i) block();  // two bars: the voices of a looping bar in steady state
    // A row that should play must play (and a silent one be silent): one bar's peak.
    float peak = 0.0f;
    for (int i = 0; i < 1500; ++i) {
      block();
      for (uint32_t f = 0; f < kBlock; ++f) peak = std::max(peak, std::max(std::fabs(l[f]), std::fabs(r[f])));
    }
    const std::string err = link->lastError();
    must(err.empty(), err.c_str());
    const bool sounds = notes && kind != Kind::Empty;
    must(sounds ? peak > 1e-3f : peak == 0.0f, sounds ? "the pattern row is silent" : "an idle row makes sound");
  }
  void block() {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
    time += kBlock;
  }
};

void row(pq::bench::Runner& runner, const char* name, Kind kind, Notes notes, bool idle) {
  runner.add(name, [name, kind, notes, idle](pq::bench::Context& ctx) {
    Rig rig(kind, notes, idle);
    // One measured call = one bar (1500 blocks), so every block of the pattern is in every sample.
    constexpr uint32_t kBar = 1500;
    const pq::bench::Stats s = ctx.measure(
        [&] {
          for (uint32_t i = 0; i < kBar; ++i) rig.block();
          pq::bench::doNotOptimize(rig.l[0]);
        },
        kBar, "ns/block");
    std::printf("  %s: %.3f %% of a core (median)\n", name, 100.0 * s.medianNs / (1e9 * kBlock / kRate));
    // DQ.1a: PQ_BENCH_SAMPLE=<file> — a sampling profile of 8 more bars (pq_bench_sampler.h; resolve with
    // tools/bench/symbolize_samples.py and this executable's linker map).
    if (const char* out = std::getenv("PQ_BENCH_SAMPLE"); out != nullptr && *out != '\0') {
      pq::bench::Sampler sampler;
      for (uint32_t i = 0; i < 8 * kBar; ++i) rig.block();
      sampler.write(out, name);
    }
  });
}

}  // namespace

int main(int argc, char** argv) {
  DenormalGuard dg;
  pq::bench::Runner runner("pq_bench_drum_sampler");
  row(runner, "drums/empty track", Kind::Empty, Notes::None, true);
  row(runner, "drums/16 pads idle", Kind::Kit16, Notes::None, true);
  row(runner, "drums/16 pads idle awake", Kind::Kit16, Notes::None, false);
  row(runner, "drums/16 pads pattern", Kind::Kit16, Notes::Clip, true);
  row(runner, "drums/6 pads pattern", Kind::Kit6, Notes::Clip, true);
  row(runner, "drums/1 sampler pattern", Kind::OneSampler, Notes::Clip, true);
  row(runner, "drums/1 sampler pattern pitch env 0", Kind::OneSamplerPitch0, Notes::Clip, true);  // DS.1
  row(runner, "drums/1 sampler pattern pitch env", Kind::OneSamplerPitch, Notes::Clip, true);    // DS.1
  if (std::getenv("PQ_BENCH_SHELVED") != nullptr) {  // OPT K: the Drum Sequencer is shelved (pq/views/shelved.h)
    row(runner, "drums/16 pads sequencer", Kind::Kit16, Notes::Sequencer, true);
    row(runner, "drums/16 pads sequencer flat", Kind::Kit16, Notes::Flattened, true);
  }
  return runner.main(argc, argv);
}
