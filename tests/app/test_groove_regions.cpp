// GR.6 / GR.12 / GL.5 (docs/plans/GR.md "GR.6", BR14.md "GL.5"; pq/document/region_groove.h): the tracks' grooves
// through ProjectLink. The link compiles the project's grooves (each track: the groove it uses — here mostly its own
// named one, tests/document/groove_util.h) into per-track warps and publishes them in the SequenceImage: the events a
// track's slot hands its voices (Engine::setEventProbe) move to R(written tick). A section edit re-lowers nothing (no
// clip lowering, no graph compile): only the warps and the image. Automation warps per lane owner (a track of the
// image, a group through SequenceBuildOptions::laneWarps). GL.5: a group's groove reaches the members that inherit it.
#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "../document/groove_util.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/engine/automation.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr Ticks P = kPpq;  // 120 BPM: a beat is 24000 samples at 48 kHz

Groove swing8() { return grooveSwing(grooveDivide(P, 2), 1.0 / 3.0); }  // P/2 plays at 2P/3 (16000 samples)
Groove late8() { return grooveSwing(grooveDivide(P, 2), 0.5); }         // P/2 plays at 3P/4 (18000 samples)
GrooveLayers beatOf(const Groove& g) { return GrooveLayers{Groove{}, g}; }  // GL.1: the beat layer

struct Song {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  TrackId a, b;
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub{};
  Song() {
    IdSource& ids = store.ids();
    a = ids.track();
    b = ids.track();
    Batch bt{"regions fixture", {}};
    for (const TrackId t : {a, b}) {
      bt.commands.push_back(AddTrack{playback_fixture::track(t, TrackKind::Midi, "T"), {}, kAppend});
      std::vector<Note> ns = {playback_fixture::note(ids, 0, P / 4, 0), playback_fixture::note(ids, P / 2, P / 4, 4)};
      bt.commands.push_back(AddClip{t, playback_fixture::clip(ids, 0, 4 * P, std::move(ns), "C")});
    }
    REQUIRE(store.dispatch(bt).ok());
    playback_fixture::wireSeries(store);
    for (const TrackId t : {a, b}) (void)test_blocks::addProbeInstrument(store, t);
    app::LinkConfig cfg;
    cfg.compileThread = false;
    cfg.sleepAfterMs = 0.0f;
    cfg.jit = false;
    auto made = app::ProjectLink::create(cfg, store.current());
    REQUIRE(made.ok());
    link = std::move(made.value());
    sub = store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
  }
  ~Song() { store.unsubscribe(sub); }
  const Project& doc() const { return *store.current(); }
  // GL.5: each listed track's own groove gets its sections; the own grooves of the tracks not listed are emptied.
  struct R {
    TickRange range;
    GrooveLayers groove;
    TrackId target;
    bool warpsAutomation = true;
  };
  void regions(std::vector<R> rs) {
    std::vector<TrackId> tracks;
    forEachTrack(doc(), [&](const Track& t, const Track*) {
      if (t.groove.mode == GrooveMode::Main && t.groove.main != doc().masterGroove) tracks.push_back(t.id);
    });
    for (const R& r : rs)
      if (std::find(tracks.begin(), tracks.end(), r.target) == tracks.end()) tracks.push_back(r.target);
    for (const TrackId t : tracks) {
      std::vector<GrooveSection> s;
      for (const R& r : rs)
        if (r.target == t) s.push_back({r.range, r.groove, r.warpsAutomation});
      (void)groove_test::trackGroove(store, t, std::move(s));
    }
    link->flush();
  }
  // The note-on song samples the track's slot hands its voices over the first second (one render: every slot).
  std::vector<std::vector<SampleTime>> onsets(std::initializer_list<TrackId> tracks) {
    std::vector<engine::Engine::EventProbe> probes(tracks.size());
    std::vector<uint32_t> slots;
    size_t i = 0;
    for (const TrackId t : tracks) {
      const std::optional<uint32_t> slot = link->eventSlotOf(t);
      REQUIRE(slot.has_value());
      probes[i].entries.reserve(1024);
      link->engine().setEventProbe(*slot, &probes[i++]);
      slots.push_back(*slot);
    }
    engine::BufferSink sink;
    REQUIRE(link->renderOffline(0, 48000, sink).ok());
    for (const uint32_t s : slots) link->engine().setEventProbe(s, nullptr);
    std::vector<std::vector<SampleTime>> out(tracks.size());
    for (size_t k = 0; k < probes.size(); ++k)
      for (const auto& en : probes[k].entries)
        if (en.song >= 0 && en.e.kind == engine::NoteEventKind::NoteOn) out[k].push_back(en.song);
    return out;
  }
  const engine::SequenceImage& image() const {
    const engine::SequenceImage* s = link->engine().timeline().sequence();
    REQUIRE(s != nullptr);
    return *s;
  }
};

using Onsets = std::vector<SampleTime>;

}  // namespace

TEST_CASE("GR.12 link: a track's sections swing that track alone; a group's warp only the group's own lanes") {
  Song s;
  // GL.5: A and B their own (empty) grooves first — assigning a groove edits the track, which is lowered again once;
  // the section edits below are what must lower nothing.
  for (const TrackId t : {s.a, s.b}) (void)groove_test::trackGroove(s.store, t, {});
  s.link->flush();
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 12000}, {0, 12000}});
  const app::LinkStats st = s.link->stats();

  // A's swing, notes only: A alone; the automation warps stay straight.
  s.regions({Song::R{{0, 4 * P}, beatOf(swing8()), s.a, false}});
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 16000}, {0, 12000}});
  // A section edit: no clip or track lowered again, no graph compile; one warp compile, the image republished.
  CHECK(s.link->stats().trackLowerings == st.trackLowerings);
  CHECK(s.link->stats().clipLowerings == st.clipLowerings);
  CHECK(s.link->stats().compiles == st.compiles);
  CHECK(s.link->stats().regionCompiles == st.regionCompiles + 1);
  CHECK(s.link->stats().sequencePublishes > st.sequencePublishes);
  CHECK(s.image().hasNoteWarps());
  CHECK(s.image().automationWarpOf(s.a.value).identity());
  CHECK(s.image().automationWarpOf(engine::kNoWarpTrack).identity());

  // Each track its own groove; automation follows A's now. A lane without a home track stays straight.
  s.regions({Song::R{{0, 4 * P}, beatOf(swing8()), s.a}, Song::R{{0, 2 * P}, beatOf(late8()), s.b}});
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 16000}, {0, 18000}});
  CHECK(s.image().automationWarpOf(s.a.value).fwd(P / 2) == 2 * P / 3);
  CHECK(s.image().automationWarpOf(s.b.value).fwd(P / 2) == 3 * P / 4);
  CHECK(s.image().automationWarpOf(engine::kNoWarpTrack).identity());
  CHECK(s.link->stats().compiles == st.compiles);

  // A into a group G; only G has a section (A's own groove emptied, A back to Inherit): A inherits G's groove and
  // moves, B does not. G's own lanes follow its warp (G is not a track of the sequence image:
  // SequenceBuildOptions::laneWarps), A's too.
  auto g = ops::groupTracks(s.doc(), s.store.ids(), std::vector<TrackId>{s.a}, "G");
  REQUIRE(g.ok());
  REQUIRE(s.store.dispatch(g->command).ok());
  s.link->flush();
  TrackId group;
  forEachTrack(s.doc(), [&](const Track& t, const Track*) {
    if (t.kind == TrackKind::Group) group = t.id;
  });
  REQUIRE(group.valid());
  s.regions({Song::R{{0, 4 * P}, beatOf(late8()), group}});
  {
    auto e = ops::assignGroove(s.doc(), std::vector<TrackId>{s.a, s.b}, GrooveAssignment::inherit());
    REQUIRE(e.ok());
    REQUIRE(s.store.dispatch(e->command).ok());
    s.link->flush();
  }
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 18000}, {0, 12000}});
  CHECK(s.image().automationWarpOf(group.value).fwd(P / 2) == 3 * P / 4);
  CHECK(s.image().automationWarpOf(s.a.value).fwd(P / 2) == 3 * P / 4);
  CHECK(s.image().automationWarpOf(s.b.value).identity());
  // GL.5: G Off: A (inheriting) straight too.
  {
    auto e = ops::assignGroove(s.doc(), std::vector<TrackId>{group}, GrooveAssignment::off());
    REQUIRE(e.ok());
    REQUIRE(s.store.dispatch(e->command).ok());
    s.link->flush();
  }
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 12000}, {0, 12000}});
  // No sections: straight again.
  s.regions({});
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 12000}, {0, 12000}});
  CHECK_FALSE(s.image().hasNoteWarps());
}

TEST_CASE("GL.7 link: a groove's swing lane plays through the warp; a breakpoint edit recompiles the warp, lowers and compiles nothing") {
  Song s;
  s.regions({Song::R{{0, 4 * P}, beatOf(swing8()), s.a}});
  CHECK(s.onsets({s.a}) == std::vector<Onsets>{{0, 16000}});
  const GrooveId g = trackGroove(s.doc(), s.a)->id;
  // The lane on B (any track holds it): s = 0.5 → the off-beat at 3P/4.
  auto l = std::make_shared<AutomationLane>();
  l->id = s.store.ids().lane();
  l->param = ParamRef::groove(ParamKind::GrooveSwing, g, GrooveLayer::Beat);
  const BreakpointId bp = s.store.ids().breakpoint();
  l->points.push_back({0, 0.5f, 0.0f, bp});
  REQUIRE(s.store.dispatch(AddAutomationLane{s.b, l}).ok());
  s.link->flush();
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 18000}, {0, 12000}});
  const app::LinkStats st = s.link->stats();
  // Move it back to 1/3: an Automation-only change; the warp is compiled again and the image republished.
  REQUIRE(s.store.dispatch(UpdateBreakpoints{s.b, l->id, {{0, static_cast<float>(1.0 / 3.0), 0.0f, bp}}}).ok());
  s.link->flush();
  CHECK(s.onsets({s.a}) == std::vector<Onsets>{{0, 16000}});
  CHECK(s.link->stats().regionCompiles == st.regionCompiles + 1);
  CHECK(s.link->stats().sequencePublishes > st.sequencePublishes);
  // The lane's host track (B) is a new Track object, so its sequence key moves and B alone is lowered again (its clips
  // reused); the groove's users and the graph are untouched.
  CHECK(s.link->stats().trackLowerings <= st.trackLowerings + 1);
  CHECK(s.link->stats().clipLowerings == st.clipLowerings);
  CHECK(s.link->stats().compiles == st.compiles);
  // The lane itself drives no runtime param and follows no warp.
  CHECK(s.image().automationWarpOf(s.b.value).identity());
}
