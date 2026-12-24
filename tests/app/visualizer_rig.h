#pragma once

// What the tests of the Visualizer's service share (test_visualizer_service.cpp, test_visualizer_paint.cpp): the playback
// link driven block by block, tracks whose sound is known, and what is asked of a print.

#include <doctest/doctest.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/app/visualizer_service.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_tracks.h"

namespace visualizer_rig {

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;
using pq::app::VisualizerService;

inline constexpr uint32_t kBlock = 64, kInputs = 8;
inline constexpr double kSr = 48000.0, kBeat = 24000.0;  // 120 BPM
inline constexpr Ticks kBar = 4 * kPpq;

// Input channel c's tone: more than an octave from no other, on no other's harmonics.
inline constexpr double kHz[kInputs] = {200.0, 330.0, 520.0, 850.0, 1370.0, 2230.0, 3610.0, 5900.0};
inline constexpr double kAmp = 0.25;  // L = R: a² = −12 dB in the print

struct Rig {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  std::unique_ptr<ProjectLink> link;
  std::unique_ptr<VisualizerService> svc;
  ListenerId sub = 0;
  int64_t time = 0;
  int64_t host = 0;         // when the device's callback with the next blocks started (engine::AudioBlock; 0: unknown)
  int32_t hostOffset = 0;   // … and the next one's place in it
  std::function<double(uint32_t, int64_t)> level = [](uint32_t, int64_t) { return 1.0; };  // per channel, engine frame
  std::function<double(uint32_t, int64_t)> signal;  // what channel c hears instead of its tone
  uint64_t changes = 0;
  std::function<void(LinkConfig&)> config;  // what a case wants otherwise (before start)
  std::function<void(VisualizerService::Options&)> options;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);

  Rig() { store.setDeviceLibrary(&playback_fixture::unitsLibrary()); }
  ~Rig() {
    if (link) store.unsubscribe(sub);
    svc.reset();
    link.reset();
  }
  void apply(const Result<ops::Edit>& e) { test_blocks::dispatchEdit(store, e); }
  void dispatch(const Command& c) { REQUIRE(store.dispatch(c).ok()); }
  // An audio track hearing input `ch`.
  TrackId tone(uint16_t ch, const std::string& name) {
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, name);
    REQUIRE(t.ok());
    dispatch(t->command);
    const TrackId id = t->tracks.at(0);
    dispatch(SetTrackAudioInput{id, AudioInput{ch, 1}});
    dispatch(SetTrackMonitor{id, MonitorMode::In});
    playback_fixture::wireSeries(store);
    return id;
  }
  // A MIDI track that plays a held note in each of the spans (a monitored input would keep the engine awake).
  TrackId notes(const std::vector<std::pair<Ticks, Ticks>>& spans) {
    const TrackId id = store.ids().track();
    const Batch made = playback_fixture::midiWithInstrument(store.ids(), id, "Notes");
    dispatch(made);
    playback_fixture::wireSeries(store);
    std::vector<Note> ns;
    for (const auto& [from, to] : spans) ns.push_back(playback_fixture::note(store.ids(), from, to - from, 0));
    dispatch(AddClip{id, playback_fixture::clip(store.ids(), 0, 4 * kBar, std::move(ns), "notes"), nullptr, {}});
    return id;
  }
  // Every grid column of [from, to) printed, and something in each but the first (an attack from nothing).
  void soundsAllThrough(TrackId t, Ticks from, Ticks to) {
    CHECK(count(t, from, to) == (to - from) / dsp::PrintStore::kColumnTicks);
    for (Ticks k = from + dsp::PrintStore::kColumnTicks; k < to; k += dsp::PrintStore::kColumnTicks) {
      CAPTURE(static_cast<double>(k) / kPpq);
      REQUIRE(all(t, k, k + dsp::PrintStore::kColumnTicks) > 0.0);
    }
  }
  TrackId group(const std::vector<TrackId>& members) {
    auto g = ops::groupTracks(*store.current(), store.ids(), members, "Group");
    apply(g);
    const TrackId id = g->tracks.at(0);
    playback_fixture::wireSeries(store);
    return id;
  }
  void start(float sleepAfterMs = 0.0f, bool thread = false) {
    LinkConfig c;
    c.compileThread = false;
    c.jit = false;
    c.sleepAfterMs = sleepAfterMs;
    if (config) config(c);
    auto made = ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    VisualizerService::Options o;
    o.thread = thread;
    if (options) options(o);
    svc = std::make_unique<VisualizerService>(*link, store.current(), o);
    svc->changed = [this] { ++changes; };
    sub = store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    flush();
  }
  // Compiled, and the wavetables built: their thread runs in real time and below normal priority, the blocks here far
  // faster than that, and until everything has landed nothing is printed.
  void flush() {
    link->flush();
    REQUIRE(link->waitForMetaTables());
  }
  void block() {
    std::vector<float> in[kInputs];
    const float* ins[kInputs];
    for (uint32_t c = 0; c < kInputs; ++c) {
      in[c].resize(kBlock);
      for (uint32_t f = 0; f < kBlock; ++f)
        in[c][f] = static_cast<float>(kAmp * (signal ? signal(c, time + f) : level(c, time + f) * std::sin(6.283185307179586 * kHz[c] / kSr * static_cast<double>(time + f))));
      ins[c] = in[c].data();
    }
    float* outs[2] = {l.data(), r.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{ins, kInputs, outs, 2, kBlock, time, host, hostOffset});
    }
    time += kBlock;
  }
  void run(uint32_t blocks) {
    for (uint32_t k = 0; k < blocks; ++k) {
      block();
      if ((k & 15) == 15) (void)svc->work();
      if ((k & 255) == 255) link->collect();
    }
    if ((blocks & 15) != 0) (void)svc->work();
  }
  void beats(double b) { run(static_cast<uint32_t>(std::lround(b * kBeat / kBlock))); }
  // The audio stands still: the tail is printed.
  void rest() {
    for (int i = 0; i < 4; ++i) (void)svc->work();
    link->collect();
  }
  // Something was edited while playing: compiled, and what plays has settled.
  void landed() {
    flush();
    beats(0.25);
    CHECK(link->editsLanded());
  }

  uint32_t slot(TrackId t) const { return link->sourceSlot(t); }
  const views::VisualizerSource& source(TrackId t) {
    for (const views::VisualizerSource& s : svc->sources())
      if (s.track == t) return s;
    FAIL("no such source");
    std::abort();
  }
  uint32_t revision(TrackId t) { return source(t).revision; }
  // The mean power of channel c's tone in [from, to) of a track's print; 1 = its own level.
  double at(TrackId t, uint32_t c, Ticks from, Ticks to) {
    const float row = dsp::sourceRowOf(static_cast<float>(kHz[c]));
    dsp::PrintStore::Region region;
    region.from = from;
    region.to = to;
    region.fLo = dsp::sourceRowHz(row - 6.0f);
    region.fHi = dsp::sourceRowHz(row + 6.0f);
    const auto v = svc->prints().view();
    return v.energy(slot(t), std::span(&region, 1)) / static_cast<double>(to - from) / (kAmp * kAmp);
  }
  double all(TrackId t, Ticks from, Ticks to) {
    dsp::PrintStore::Region region;
    region.from = from;
    region.to = to;
    const auto v = svc->prints().view();
    return v.energy(slot(t), std::span(&region, 1)) / static_cast<double>(to - from) / (kAmp * kAmp);
  }
  // Holds channel c's tone at its level in [from, to), and nothing else.
  void holds(TrackId t, uint32_t c, Ticks from, Ticks to, double power = 1.0) {
    CAPTURE(c);
    CAPTURE(static_cast<double>(from) / kPpq);
    CHECK(at(t, c, from, to) == doctest::Approx(power).epsilon(0.08));
    CHECK(all(t, from, to) == doctest::Approx(at(t, c, from, to)).epsilon(0.02));
  }
  uint32_t printedAt(TrackId t, Ticks tick) {
    const auto v = svc->prints().view();
    return v.revision(slot(t), tick / dsp::PrintStore::kColumnTicks);
  }
  // Grid columns printed in [from, to), and the first of them.
  int64_t count(TrackId t, Ticks from, Ticks to, int64_t* first = nullptr) {
    const auto v = svc->prints().view();
    int64_t n = 0;
    for (int64_t c = from / dsp::PrintStore::kColumnTicks; c < to / dsp::PrintStore::kColumnTicks; ++c)
      if (v.revision(slot(t), c) != 0) {
        if (n == 0 && first != nullptr) *first = c;
        ++n;
      }
    return n;
  }
  // The first grid column with more than half the tone's power.
  int64_t onset(TrackId t, uint32_t c, Ticks from, Ticks to) {
    for (Ticks k = from; k < to; k += dsp::PrintStore::kColumnTicks)
      if (at(t, c, k, k + dsp::PrintStore::kColumnTicks) > 0.5) return k / dsp::PrintStore::kColumnTicks;
    return -1;
  }
  // Every byte of a track's print, revisions included.
  std::vector<uint8_t> bytes(TrackId t, Ticks to = 8 * kBar) {
    std::vector<uint8_t> out;
    const auto v = svc->prints().view();
    v.blocks(slot(t), 0, to / dsp::PrintStore::kColumnTicks, 0, [&](const dsp::PrintStore::Block& b) {
      for (uint32_t i = 0; i < b.columns; ++i) out.push_back(static_cast<uint8_t>(b.revisions[i].load()));
      if (!b.cells) return;
      out.insert(out.end(), b.levels, b.levels + size_t{b.columns} * dsp::PrintStore::kRows);
      for (size_t i = 0; i < size_t{b.columns} * dsp::PrintStore::kRows; ++i) out.push_back(static_cast<uint8_t>(b.pans[i]));
      out.insert(out.end(), b.widths, b.widths + size_t{b.columns} * dsp::PrintStore::kWidthCells);
    });
    return out;
  }
};

}  // namespace visualizer_rig
