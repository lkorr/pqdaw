// T3.17-fix2 (M3 review H1): the cost of the lowered mixer through the whole playback path (doc::lower →
// ProjectLink → Engine → ProjectProgram + Timeline), per 64-frame engine block at 48 kHz, with the transport playing.
//   mixer/<T>x<R> silent   T MIDI tracks without notes, R returns (every track has its implicit send to every
//                          return, all at −∞): what the mixer, the sends and the summing cost on their own
//   mixer/<T>x<R> notes    the same, every track holding one note (BasicSynth: the instrument dominates)
// Backends: interp (every unit interpreted: the acceptance row, ≤ 3 % of a core for 64 × 8 silent) and jit (every
// unit on its JIT image, what pqdaw plays once the background compiles are done). "busy" rows switch the idle-unit
// skip off (ProjectConfig::idleUnits): what the mixer costs while it has to run (a track whose voices sound, a send
// that carries signal). The rows are ns per block; the "% of a core" line is ns / 1 333 333 (one block period).
// T5.4: audio tracks (each with an empty chain: the clip player, the mixer stages), one 60 s clip each of one resident
// stereo 48 kHz file, JIT images:
//   audio/64 rate 1        every clip at the device rate without transpose: the straight-copy path (plan: ≤ 1 % of a core)
//   audio/64 transposed    every clip +3 semitones: the stretched sinc resampler (plan: ≤ 6 % of a core)
//   audio/64 no clip yet   every clip starts 10 min in: nothing under the playhead (plan: the cost of 64 empty tracks)
//   audio/64 empty         64 audio tracks without clips (the reference for the row above)
//   audio/64 long fades    SW.2 (SW-B-11): rate 1, each clip's fade in (curve 0.5) over the whole 30 s loop and its fade
//                          out (curve −0.5) after it: every frame inside a curved fade (the cost over "rate 1")
// The transport loops over the first 30 s (a wrap every 30 s fades the clips over: negligible).
// T4.18: device automation, 16 MIDI tracks (BasicSynth with a held note -> Auto Filter -> Utility), JIT images:
//   device automation/16x0 moving   no lanes (the reference)
//   device automation/16xN moving   N device params per track automated (filter freq, res, Utility gain, width), a
//                                   breakpoint every half bar: every lane's value changes every block
//   device automation/16x4 held     the same four lanes, each constant: rendered, but no param changes
// (moving − reference) / (16 · N) is the cost of one automated device param per block, devices' reaction included.
// GU.4: the Phase Accumulator / VCA projects of tests/app/fixtures/gu4_modules (meta modules before GU.4, their group
// presets after: the load converts them), one MIDI / audio track each:
//   modules/<case> compile interp   ProjectLink::create (lowering, every unit's interpreter image), ms
//   modules/<case> compile jit      the same with the JIT, until every unit is on its final image, ms
//   modules/<case> play jit         one 64-frame block on the JIT images, ns/block
// TX.group-oversample: eq oversample/<n>x — a held chord → Utility → a 4-band EQ at oversample n (stereo), JIT, ns/block;
// eq oversample/none the same track without the EQ (the EQ's cost is the difference); instrument oversample/<n>x — the
// track without the EQ, its instrument group (3 voices) at n (the region per voice).
// DY.4: compressor/<case> — the same held chord → Utility → a Compressor (module:compressor; no EQ), JIT, ns/block:
// "peak" its defaults (Peak, Log envelope), "rms auto lookahead" RMS + Auto release + 10 ms lookahead. The compressor's
// cost = row − eq oversample/none; ÷ 64 = ns per stereo sample.
// DY.6: limiter/<case> — the same track with a Limiter (module:limiter) instead: "default" its defaults (Stereo link, 3 ms
// lookahead, Auto release), "true peak" with True Peak on. Cost = row − eq oversample/none; ÷ 64 = ns per stereo sample.
// T7.7: ji lowering/100 objects x 8 voices x 32 stops — one MIDI track, one clip, 100 sounding JI objects (8 voices,
// a new proportion every eighth note, 1/32 S-glides): ProjectLink's lowering of the track (LinkStats::lowerMs: the
// voice plans, the per-note curves; not the compile), ms, over 15 links. Target: < 5 ms.
// Release / ship build. Usage: pq_bench_playback [runner options]
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/jit/compiler.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/time.h"
#include "pq/document/commands.h"
#include "pq/document/edit_ops.h"
#include "pq/document/main_path.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/engine/wav_file.h"
#include "pq_bench.h"

using namespace pq;
using namespace pq::doc;

namespace {


constexpr uint32_t kBlock = 64;
constexpr double kRate = 48000.0;

Snapshot project(DocumentStore& store, uint32_t tracks, uint32_t returns, bool notes) {
  IdSource& ids = store.ids();
  Batch b{"bench", {}};
  for (uint32_t r = 0; r < returns; ++r)
    b.commands.push_back(AddTrack{std::make_shared<const Track>(makeTrack(ids.track(), TrackKind::Return, "R")), {}, kAppend});
  for (uint32_t t = 0; t < tracks; ++t) {
    // T4.1 / GU.11: a MIDI track with the default instrument group, wired, as ops::createTrack makes it.
    auto made = ops::createTrack(*store.current(), ids, TrackKind::Midi, {}, "T");
    if (!made.ok()) std::exit(2);
    const TrackId id = made->tracks.at(0);
    b.commands.push_back(made->command);
    if (!notes) continue;
    NoteClip c;
    c.id = ids.clip();
    c.start = 0;
    c.length = 1000 * kPpq;
    Note n;
    n.id = ids.note();
    n.start = 0;
    n.length = 1000 * kPpq;
    n.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>(t % 12), 0);
    n.velocity = 90.0f;
    c.notes = NoteSeq::fromNotes({n}).value();
    b.commands.push_back(AddClip{id, std::make_shared<const NoteClip>(std::move(c))});
  }
  if (!store.dispatch(b).ok()) std::exit(2);
  return store.current();
}

struct Rig {
  DocumentStore store;
  std::unique_ptr<app::ProjectLink> link;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  int64_t time = 0;
  Rig(uint32_t tracks, uint32_t returns, bool notes, bool jit, bool idle) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = jit;
    c.idleUnits = idle;
    auto made = app::ProjectLink::create(c, project(store, tracks, returns, notes));
    if (!made.ok()) {
      std::fprintf(stderr, "%s\n", made.error().message.c_str());
      std::exit(3);
    }
    link = std::move(made.value());
    link->play(0);
    if (jit) {  // room for the JIT publishes comes from blocks being run: drive the engine while it compiles
      for (int i = 0; i < 200000; ++i) {
        const app::JitStats js = link->jitStats();
        // (T1b.x-perf, Q111 C: and every quick first image refined to its final one)
        if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages)
          break;
        block();
      }
      link->collect();
    }
    for (int i = 0; i < 400; ++i) block();  // attacks, smoothers settled
  }
  void block() {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
    time += kBlock;
  }
};

// T5.4: 64 audio tracks over one 60 s resident stereo file (written once to the temp directory).
std::string audioFile() {
  static const std::string path = [] {
    const std::filesystem::path p = std::filesystem::temp_directory_path() / "pq_bench_playback_60s.wav";
    if (!std::filesystem::exists(p)) {
      const size_t n = static_cast<size_t>(60 * kRate);
      std::vector<std::vector<float>> ch(2, std::vector<float>(n));
      for (size_t i = 0; i < n; ++i) {
        ch[0][i] = static_cast<float>(0.3 * std::sin(0.031 * static_cast<double>(i)));
        ch[1][i] = static_cast<float>(0.3 * std::sin(0.017 * static_cast<double>(i)));
      }
      if (!engine::writeWav(p, ch, static_cast<uint32_t>(kRate)).ok()) std::exit(4);
    }
    const std::u8string u = p.generic_u8string();
    return std::string(reinterpret_cast<const char*>(u.data()), u.size());
  }();
  return path;
}

struct AudioRig {
  DocumentStore store;
  std::unique_ptr<app::ProjectLink> link;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  int64_t time = 0;
  // mode: 0 rate 1, 1 transposed, 2 clips 10 min in, 3 no clips, 4 rate 1 with long curved fades
  AudioRig(uint32_t tracks, int mode) {
    IdSource& ids = store.ids();
    SampleRef s;
    s.id = ids.sample();
    s.path = audioFile();
    s.frames = static_cast<int64_t>(60 * kRate);
    s.rate = kRate;
    s.channels = 2;
    s.displayName = "bench";
    std::vector<ops::NewAudioClip> clips;
    for (uint32_t t = 0; t < tracks; ++t) {
      auto tr = ops::createTrack(*store.current(), ids, TrackKind::Audio);
      if (!tr.ok() || !store.dispatch(tr->command).ok()) std::exit(5);
      if (mode != 3) clips.push_back({tr->tracks.at(0), mode == 2 ? 1200 * kPpq : 0, s.id, {}});
    }
    if (!clips.empty()) {
      auto add = ops::addAudioClips(*store.current(), ids, std::span<const SampleRef>(&s, 1), clips);
      if (!add.ok() || !store.dispatch(add->command).ok()) std::exit(6);
      if (mode == 1) {
        auto tp = ops::setAudioClipTranspose(*store.current(), add->clips,
                                             AudioTranspose{TransposeUnit::Cents, 300.0, 0, {1}});
        if (!tp.ok() || !store.dispatch(tp->command).ok()) std::exit(7);
      }
      if (mode == 4)
        for (const ClipRef& cr : add->clips) {
          auto fd = ops::setAudioClipFades(*store.current(), cr, AudioFade{60 * kPpq, 0.5f}, AudioFade{40 * kPpq, -0.5f});
          if (!fd.ok() || !store.dispatch(fd->command).ok()) std::exit(8);
        }
    }
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = true;
    auto made = app::ProjectLink::create(c, store.current());
    if (!made.ok()) {
      std::fprintf(stderr, "%s\n", made.error().message.c_str());
      std::exit(3);
    }
    link = std::move(made.value());
    (void)link->waitForSamples();
    link->setLoop(views::TransportLoop{0, 60 * kPpq, true});  // 30 s at 120 BPM: the clips keep playing while measured
    link->play(0);
    for (int i = 0; i < 200000; ++i) {
      const app::JitStats js = link->jitStats();
      if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages)
        break;
      block();
    }
    link->collect();
    for (int i = 0; i < 400; ++i) block();
  }
  void block() {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
    time += kBlock;
  }
};

// T4.18: T MIDI tracks, each BasicSynth (one held note) -> Auto Filter -> Utility, JIT images. `lanes` per track (0 … 4)
// of {filter freq, filter res, utility gain, utility width} automated: a triangle with a breakpoint every half bar, so
// every lane moves every block; the unautomated params keep their values. `held`: the same lanes, each one constant
// (the automation renders, but no param changes: what a lane costs while it holds a value).
struct DeviceAutoRig {
  DocumentStore store;
  std::unique_ptr<app::ProjectLink> link;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  int64_t time = 0;
  DeviceAutoRig(uint32_t tracks, uint32_t lanes, bool held) {
    IdSource& ids = store.ids();
    const char* params[4][2] = {{"af", "freq"}, {"af", "res"}, {"ut", "gain"}, {"ut", "width"}};
    const float lo[4] = {200.0f, 0.1f, 0.25f, 0.5f}, hi[4] = {8000.0f, 0.9f, 1.0f, 2.0f};
    for (uint32_t t = 0; t < tracks; ++t) {
      auto tr = ops::createTrack(*store.current(), ids, TrackKind::Midi);
      if (!tr.ok() || !store.dispatch(tr->command).ok()) std::exit(5);
      const TrackId id = tr->tracks.at(0);
      auto af = ops::addDevice(*store.current(), ids, id, "module:saturator", DeviceKind::AudioEffect);
      if (!af.ok() || !store.dispatch(af->command).ok()) std::exit(5);
      auto ut = ops::addDevice(*store.current(), ids, id, "module:utility", DeviceKind::AudioEffect);
      if (!ut.ok() || !store.dispatch(ut->command).ok()) std::exit(5);
      Batch b{"bench", {}};
      NoteClip c;
      c.id = ids.clip();
      c.start = 0;
      c.length = 1000 * kPpq;
      Note n;
      n.id = ids.note();
      n.start = 0;
      n.length = 1000 * kPpq;
      n.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>(t % 12), 0);
      n.velocity = 90.0f;
      c.notes = NoteSeq::fromNotes({n}).value();
      b.commands.push_back(AddClip{id, std::make_shared<const NoteClip>(std::move(c))});
      for (uint32_t k = 0; k < lanes; ++k) {
        auto lane = std::make_shared<AutomationLane>();
        lane->id = ids.lane();
        const DeviceId dev = params[k][0][0] == 'a' ? af->devices.at(0) : ut->devices.at(0);
        lane->param = ParamRef::device(dev, params[k][1]);
        lane->paramName = params[k][1];
        const Ticks half = kTicksPerWhole / 2;
        for (int64_t i = 0; i <= 2000; ++i)
          lane->points.push_back({i * half, held ? lo[k] : ((i & 1) != 0 ? hi[k] : lo[k]), 0.0f, ids.breakpoint()});
        b.commands.push_back(AddAutomationLane{id, std::move(lane)});
      }
      if (!store.dispatch(b).ok()) std::exit(6);
    }
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = true;
    auto made = app::ProjectLink::create(c, store.current());
    if (!made.ok()) {
      std::fprintf(stderr, "%s\n", made.error().message.c_str());
      std::exit(3);
    }
    link = std::move(made.value());
    link->play(0);
    for (int i = 0; i < 200000; ++i) {
      const app::JitStats js = link->jitStats();
      if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages)
        break;
      block();
    }
    link->collect();
    for (int i = 0; i < 400; ++i) block();
  }
  void block() {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
    time += kBlock;
  }
};

// TX.cross-track: T MIDI tracks, each BasicSynth (one held note) in a group of its own; `closed`: a cable from each
// group's own signal into its track's mixer closes a loop between the two tracks (its z⁻¹ on the cable): the loop's
// stages (the track's mixer sum and gains, the group's input) run per sample, everything else block-wise.
struct LoopRig {
  DocumentStore store;
  std::unique_ptr<app::ProjectLink> link;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  int64_t time = 0;
  LoopRig(uint32_t tracks, bool closed, bool jit) {
    IdSource& ids = store.ids();
    auto run = [&](const ops::EditResult& e) {
      if (!e.ok() || !store.dispatch(e->command).ok()) std::exit(5);
      return *e;
    };
    for (uint32_t t = 0; t < tracks; ++t) {
      const TrackId id = run(ops::createTrack(*store.current(), ids, TrackKind::Midi)).tracks.at(0);
      NoteClip c;
      c.id = ids.clip();
      c.start = 0;
      c.length = 1000 * kPpq;
      Note n;
      n.id = ids.note();
      n.start = 0;
      n.length = 1000 * kPpq;
      n.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>(t % 12), 0);
      n.velocity = 90.0f;
      c.notes = NoteSeq::fromNotes({n}).value();
      if (!store.dispatch(AddClip{id, std::make_shared<const NoteClip>(std::move(c))}).ok()) std::exit(6);
      const TrackId g = run(ops::groupTracks(*store.current(), ids, std::vector<TrackId>{id})).tracks.at(0);
      if (closed) {
        Wire w;
        w.noteSource = g;
        w.mixer = id;
        (void)run(ops::connect(*store.current(), ids, std::move(w)));
      }
    }
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = jit;
    auto made = app::ProjectLink::create(c, store.current());
    if (!made.ok()) {
      std::fprintf(stderr, "%s\n", made.error().message.c_str());
      std::exit(3);
    }
    link = std::move(made.value());
    link->play(0);
    if (jit) {
      for (int i = 0; i < 200000; ++i) {
        const app::JitStats js = link->jitStats();
        if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages)
          break;
        block();
      }
      link->collect();
    }
    for (int i = 0; i < 400; ++i) block();
  }
  void block() {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
    time += kBlock;
  }
};

// GU.4: a gu4_modules fixture project (loaded once; the load converts what it must).
Snapshot moduleProject(const std::string& name) {
  static const auto lib = app::loadDeviceLibrary();
  if (!lib.ok()) std::exit(7);
  LoadOptions lo;
  lo.devices = lib->get();
  auto r = loadProject((std::filesystem::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / "gu4_modules" / name).string(), lo);
  if (!r.ok()) {
    std::fprintf(stderr, "%s\n", r.error().message.c_str());
    std::exit(8);
  }
  return r->project;
}
// `compiler`: a fresh one per measured compile (no in-memory cache hits), null: the process compiler.
std::unique_ptr<app::ProjectLink> moduleLink(const Snapshot& s, bool jit, jit::Compiler* compiler = nullptr) {
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = jit;
  if (compiler != nullptr) c.jitBackend = compile::jitUnitBackend(compiler, false);
  auto made = app::ProjectLink::create(c, s);
  if (!made.ok()) {
    std::fprintf(stderr, "%s\n", made.error().message.c_str());
    std::exit(3);
  }
  if (!(*made)->waitForMetaTables()) std::exit(9);
  if (jit && !(*made)->waitForJit(180.0)) std::exit(10);
  return std::move(made.value());
}

}  // namespace

// TX.group-oversample: one MIDI track — the default instrument with a held chord → Utility (stereo) → EQ (its 4 default
// bands, gains ±4 … 8 dB) — JIT images; the EQ at oversample 1× / 2× / 4× / 8× (its group's setting), or no EQ at all
// (the reference). EQ cost = row − reference.
struct EqRig {
  DocumentStore store;
  std::unique_ptr<app::ProjectLink> link;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  int64_t time = 0;
  // exponent −1: no EQ; instrument: the instrument group's oversampling; compressor (DY.4) −1: none, 0: its defaults,
  // 1: RMS, Auto, 10 ms lookahead; limiter (DY.6) −1: none, 0: its defaults, 1: True Peak on.
  EqRig(int exponent, int instrument = 0, int compressor = -1, int limiter = -1) {
    IdSource& ids = store.ids();
    auto run = [&](const ops::EditResult& e) {
      if (!e.ok() || !store.dispatch(e->command).ok()) std::exit(5);
      return *e;
    };
    const TrackId id = run(ops::createTrack(*store.current(), ids, TrackKind::Midi)).tracks.at(0);
    if (instrument > 0) {
      const DeviceId inst = mainPath(*store.current(), *findTrackPtr(*store.current(), id)).blocks.front()->id;
      (void)run(ops::setDeviceSetting(*store.current(), inst, std::string(kGroupOversample), instrument));
    }
    (void)run(ops::addDevice(*store.current(), ids, id, "module:utility", DeviceKind::AudioEffect));
    if (exponent >= 0) {
      const DeviceId eq = run(ops::addDevice(*store.current(), ids, id, "module:eq", DeviceKind::AudioEffect)).devices.at(0);
      if (exponent > 0) (void)run(ops::setDeviceSetting(*store.current(), eq, std::string(kGroupOversample), exponent));
    }
    if (compressor >= 0) {
      const DeviceId comp = run(ops::addDevice(*store.current(), ids, id, "module:compressor", DeviceKind::AudioEffect)).devices.at(0);
      auto position = [&](const char* name, double pos) {
        for (const Device* d : groupMembersDeep(findTrackPtr(*store.current(), id)->devices, comp))
          if (d->name == name && isValueDevice(*d) && !store.dispatch(SetDeviceParam{d->id, std::string(kValueParam), pos}).ok())
            std::exit(7);
      };
      if (compressor == 1) {
        position("Mode", 0.5);       // RMS
        position("Auto", 1.0);
        position("Lookahead", 1.0);  // 10 ms
      }
    }
    if (limiter >= 0) {
      const DeviceId lim = run(ops::addDevice(*store.current(), ids, id, "module:limiter", DeviceKind::AudioEffect)).devices.at(0);
      if (limiter == 1)
        for (const Device* d : groupMembersDeep(findTrackPtr(*store.current(), id)->devices, lim))
          if (d->name == "True Peak" && isValueDevice(*d) && !store.dispatch(SetDeviceParam{d->id, std::string(kValueParam), 1.0}).ok())
            std::exit(7);
    }
    Batch b{"bench", {}};
    NoteClip c;
    c.id = ids.clip();
    c.start = 0;
    c.length = 1000 * kPpq;
    std::vector<Note> notes;
    for (const int32_t deg : {0, 4, 7}) {
      Note n;
      n.id = ids.note();
      n.start = 0;
      n.length = 1000 * kPpq;
      n.pitch = tuning::PitchId::fromDegree(deg, 0);
      n.velocity = 90.0f;
      notes.push_back(n);
    }
    c.notes = NoteSeq::fromNotes(std::move(notes)).value();
    b.commands.push_back(AddClip{id, std::make_shared<const NoteClip>(std::move(c))});
    if (!store.dispatch(b).ok()) std::exit(6);
    app::LinkConfig lc;
    lc.compileThread = false;
    lc.sleepAfterMs = 0.0f;
    lc.jit = true;
    auto made = app::ProjectLink::create(lc, store.current());
    if (!made.ok()) {
      std::fprintf(stderr, "%s\n", made.error().message.c_str());
      std::exit(3);
    }
    link = std::move(made.value());
    (void)link->waitForMetaTables();
    link->play(0);
    for (int i = 0; i < 200000; ++i) {
      const app::JitStats js = link->jitStats();
      if (js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages)
        break;
      block();
    }
    link->collect();
    for (int i = 0; i < 400; ++i) block();
  }
  void block() {
    float* ch[2] = {l.data(), r.data()};
    link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
    time += kBlock;
  }
};

int main(int argc, char** argv) {
  DenormalGuard dg;
  bench::Runner runner("pq_bench_playback");
  struct Case {
    uint32_t tracks, returns;
    bool notes, jit, idle;
  };
  const Case cases[] = {{64, 0, false, false, true},  {64, 1, false, false, true},  {64, 8, false, false, true},
                        {64, 12, false, false, true}, {64, 8, false, true, true},   {64, 0, false, false, false},
                        {64, 8, false, false, false}, {64, 8, false, true, false},  {64, 8, true, false, true},
                        {64, 8, true, true, true}};
  for (const Case& k : cases) {
    const std::string name = "mixer/" + std::to_string(k.tracks) + "x" + std::to_string(k.returns) +
                             (k.notes ? " notes" : k.idle ? " silent" : " silent busy") + (k.jit ? " jit" : " interp");
    runner.add(name, [k, name](bench::Context& c) {
      // PF.1: how many LLVM compiles the project's JIT images took, and the time until every unit is on its final image.
      auto jc = compile::jitCompiler();
      const uint64_t compiles0 = k.jit && jc ? (*jc)->counters().compiles : 0;
      const auto t0 = std::chrono::steady_clock::now();
      Rig rig(k.tracks, k.returns, k.notes, k.jit, k.idle);
      const double buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      if (k.jit && jc)
        std::printf("  %s: %llu JIT compiles, on its final images after %.0f ms\n", name.c_str(),
                    static_cast<unsigned long long>((*jc)->counters().compiles - compiles0), buildMs);
      const bench::Stats s = c.measure([&] { rig.block(); }, 1, "ns/block");
      std::printf("  %s: %.2f %% of a core (median)\n", name.c_str(), 100.0 * s.medianNs / (1e9 * kBlock / kRate));
    });
  }
  const char* audioNames[] = {"audio/64 rate 1", "audio/64 transposed", "audio/64 no clip yet", "audio/64 empty",
                              "audio/64 long fades"};
  for (int mode = 0; mode < 5; ++mode) {
    const std::string name = audioNames[mode];
    runner.add(name, [mode, name](bench::Context& c) {
      AudioRig rig(64, mode);
      const bench::Stats s = c.measure([&] { rig.block(); }, 1, "ns/block");
      std::printf("  %s: %.2f %% of a core (median); %llu clip voices started\n", name.c_str(),
                  100.0 * s.medianNs / (1e9 * kBlock / kRate),
                  static_cast<unsigned long long>(rig.link->engine().timeline().clipPlayer().stats().voicesStarted));
    });
  }
  // T4.18: 16 tracks x {0 … 4} automated device params (moving), and 4 held (constant lanes).
  struct DevCase {
    uint32_t lanes;
    bool held;
  };
  for (const DevCase k : {DevCase{0, false}, DevCase{1, false}, DevCase{2, false}, DevCase{3, false}, DevCase{4, false},
                          DevCase{4, true}}) {
    const std::string name = "device automation/16x" + std::to_string(k.lanes) + (k.held ? " held" : " moving") + " jit";
    runner.add(name, [k, name](bench::Context& c) {
      DeviceAutoRig rig(16, k.lanes, k.held);
      const bench::Stats s = c.measure([&] { rig.block(); }, 1, "ns/block");
      std::printf("  %s: %.2f %% of a core (median)\n", name.c_str(), 100.0 * s.medianNs / (1e9 * kBlock / kRate));
    });
  }
  // TX.cross-track: 16 tracks in groups, each loop closed (per sample) or open (the same project without the cables).
  for (const bool jit : {false, true})
    for (const bool closed : {false, true}) {
      const std::string name = std::string("cross-track loop/16 ") + (closed ? "closed" : "open") + (jit ? " jit" : " interp");
      runner.add(name, [jit, closed, name](bench::Context& c) {
        LoopRig rig(16, closed, jit);
        const bench::Stats s = c.measure([&] { rig.block(); }, 1, "ns/block");
        std::printf("  %s: %.2f %% of a core (median)\n", name.c_str(), 100.0 * s.medianNs / (1e9 * kBlock / kRate));
      });
    }
  // TX.group-oversample: a 4-band EQ (stereo) at 1× … 8×, and the track without it.
  for (const int e : {-1, 0, 1, 2, 3}) {
    const std::string name = e < 0 ? std::string("eq oversample/none jit") : "eq oversample/" + std::to_string(1 << e) + "x jit";
    runner.add(name, [e, name](bench::Context& c) {
      EqRig rig(e);
      const bench::Stats s = c.measure([&] { rig.block(); }, 1, "ns/block");
      std::printf("  %s: %.2f %% of a core (median)\n", name.c_str(), 100.0 * s.medianNs / (1e9 * kBlock / kRate));
    });
  }
  // DY.4: a Compressor after the Utility (no EQ): its defaults, and RMS + Auto + 10 ms lookahead.
  for (const int mode : {0, 1}) {
    const std::string name = mode == 0 ? std::string("compressor/peak jit") : std::string("compressor/rms auto lookahead jit");
    runner.add(name, [mode, name](bench::Context& c) {
      EqRig rig(-1, 0, mode);
      const bench::Stats s = c.measure([&] { rig.block(); }, 1, "ns/block");
      std::printf("  %s: %.2f %% of a core (median)\n", name.c_str(), 100.0 * s.medianNs / (1e9 * kBlock / kRate));
    });
  }
  // DY.6: a Limiter after the Utility (no EQ): its defaults, and True Peak on.
  for (const int mode : {0, 1}) {
    const std::string name = mode == 0 ? std::string("limiter/default jit") : std::string("limiter/true peak jit");
    runner.add(name, [mode, name](bench::Context& c) {
      EqRig rig(-1, 0, -1, mode);
      const bench::Stats s = c.measure([&] { rig.block(); }, 1, "ns/block");
      std::printf("  %s: %.2f %% of a core (median)\n", name.c_str(), 100.0 * s.medianNs / (1e9 * kBlock / kRate));
    });
  }
  // TX.group-oversample: the instrument group (3 held voices, its region per voice) at 1× … 4× (no EQ).
  for (const int e : {0, 1, 2}) {
    const std::string name = "instrument oversample/" + std::to_string(1 << e) + "x jit";
    runner.add(name, [e, name](bench::Context& c) {
      EqRig rig(-1, e);
      const bench::Stats s = c.measure([&] { rig.block(); }, 1, "ns/block");
      std::printf("  %s: %.2f %% of a core (median)\n", name.c_str(), 100.0 * s.medianNs / (1e9 * kBlock / kRate));
    });
  }
  // T7.13: 100 JI groups of 8 notes (8:9:…:15 on a 12-EDO anchor), every member written as a degree and warped
  // between the tuning and JI 32 times (S-curve glides) over its 16 beats.
  runner.add("ji lowering/100 groups x 8 notes x 32 warps", [](bench::Context& c) {
    DocumentStore store;
    IdSource& ids = store.ids();
    auto made = ops::createTrack(*store.current(), ids, TrackKind::Midi, {}, "JI");
    if (!made.ok() || !store.dispatch(made->command).ok()) std::exit(12);
    const TrackId track = made->tracks.at(0);
    NoteClip clip;
    clip.id = ids.clip();
    clip.start = 0;
    clip.length = 100 * 16 * kPpq;
    const ClipRef ref{track, clip.id};
    if (!store.dispatch(AddClip{track, std::make_shared<const NoteClip>(std::move(clip))}).ok()) std::exit(12);
    const int32_t written[8] = {0, 2, 4, 5, 7, 8, 10, 11};  // the nearest 12-EDO degrees of 8:9:…:15
    AddNotes add{ref, {}};
    SetJiGroups groups{ref, {}};
    SetNotesWritten was{ref, {}};
    for (int i = 0; i < 100; ++i) {
      const NoteId anchor = ids.note();
      for (int k = 0; k < 8; ++k) {
        Note n;
        n.id = k == 0 ? anchor : ids.note();
        n.start = static_cast<Ticks>(i) * 16 * kPpq;
        n.length = 16 * kPpq;
        n.pitch = k == 0 ? tuning::PitchId::fromDegree(i % 12)
                         : tuning::PitchId::fromRatio(tuning::Rational(8 + k, 8), tuning::AnchorKind::Note, anchor.value);
        if (k > 0) was.written.push_back({n.id, tuning::PitchId::fromDegree(i % 12 + written[k])});
        add.notes.push_back(n);
      }
      JiGroup g;
      g.id = ids.jiGroup();
      g.anchor = anchor;
      g.index = 8;
      for (int s = 0; s < 32; ++s) g.warps.push_back(JiWarp{static_cast<Ticks>(s) * kPpq / 2, kPpq / 8, GlideShape{}, s % 2 == 0});
      groups.groups.push_back(std::move(g));
    }
    Batch all{"groups", {}};
    all.commands.push_back(std::move(add));
    all.commands.push_back(std::move(groups));
    all.commands.push_back(std::move(was));
    if (!store.dispatch(all).ok()) std::exit(12);
    std::vector<double> ms;
    for (int round = 0; round < 15; ++round) {
      app::LinkConfig lc;
      lc.compileThread = false;
      lc.sleepAfterMs = 0.0f;
      auto link = app::ProjectLink::create(lc, store.current());
      if (!link.ok()) std::exit(12);
      ms.push_back(link.value()->stats().lowerMs);
    }
    c.record(bench::summarize(std::move(ms)), "ms/lowering");
  });
  // GU.4: compile and play the Phase Accumulator / VCA projects.
  for (const char* m : {"pa_voice", "pa_free", "vca_law", "vca_driven"}) {
    const std::string mod = m;
    runner.add("modules/" + mod + " compile interp", [mod](bench::Context& c) {
      const Snapshot s = moduleProject(mod);
      c.measure([&] { (void)moduleLink(s, false); }, 1, "ns");
    });
    runner.add("modules/" + mod + " compile jit", [mod](bench::Context& c) {
      const Snapshot s = moduleProject(mod);
      c.measure([&] {
        auto compiler = jit::Compiler::create();
        if (!compiler.ok()) std::exit(11);
        (void)moduleLink(s, true, compiler->get());
      }, 1, "ns");
    });
    runner.add("modules/" + mod + " play jit", [mod](bench::Context& c) {
      const Snapshot s = moduleProject(mod);
      auto link = moduleLink(s, true);
      link->play(0);
      std::vector<float> l(kBlock), r(kBlock);
      int64_t t = 0;
      c.measure([&] {
        float* ch[2] = {l.data(), r.data()};
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
        t += kBlock;
        if (t > static_cast<int64_t>(kRate) * 2) {  // the clip's notes: loop the first 2 s
          link->play(0);
          t = 0;
        }
      }, 1, "ns/block");
    });
  }
  return runner.main(argc, argv);
}
