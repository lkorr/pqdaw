// GR.6 (docs/plans/GR.md "GR.6"; pq/document/region_groove.h): groove regions through ProjectLink. The link compiles
// Timeline::grooveRegions into per-track warps (nearest target per time range) and publishes them in the SequenceImage:
// the events a track's slot hands its voices (Engine::setEventProbe) move to R(written tick). A region edit re-lowers
// nothing (no clip lowering, no graph compile): only the warps and the image. Automation warps per lane owner (a track
// of the image, a group through SequenceBuildOptions::laneWarps, the song).
#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/document/edit_ops.h"
#include "pq/engine/automation.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr Ticks P = kPpq;  // 120 BPM: a beat is 24000 samples at 48 kHz

Groove swing8() { return grooveSwing(grooveDivide(P, 2), 1.0 / 3.0); }  // P/2 plays at 2P/3 (16000 samples)
Groove late8() { return grooveSwing(grooveDivide(P, 2), 0.5); }         // P/2 plays at 3P/4 (18000 samples)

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
  void regions(std::vector<GrooveRegion> r) {
    REQUIRE(store.dispatch(SetGrooveRegions{std::move(r)}).ok());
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

TEST_CASE("GR.6 link: a song region swings every track; a track region overrides it there; a group's reaches its children") {
  Song s;
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 12000}, {0, 12000}});
  const app::LinkStats st = s.link->stats();

  // The song's swing, notes only: both tracks; the automation warps stay straight.
  s.regions({GrooveRegion{{0, 4 * P}, swing8(), {}, false}});
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 16000}, {0, 16000}});
  // A region edit: no clip or track lowered again, no graph compile; one region compile, the image republished.
  CHECK(s.link->stats().trackLowerings == st.trackLowerings);
  CHECK(s.link->stats().clipLowerings == st.clipLowerings);
  CHECK(s.link->stats().compiles == st.compiles);
  CHECK(s.link->stats().regionCompiles == st.regionCompiles + 1);
  CHECK(s.link->stats().sequencePublishes > st.sequencePublishes);
  CHECK(s.image().hasNoteWarps());
  CHECK(s.image().automationWarpOf(s.a.value).identity());
  CHECK(s.image().automationWarpOf(engine::kSongWarpTrack).identity());

  // B's own region (later) wins on B over the song's; A keeps the song's. Automation now follows the song's.
  s.regions({GrooveRegion{{0, 4 * P}, swing8(), {}}, GrooveRegion{{0, 2 * P}, late8(), s.b}});
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 16000}, {0, 18000}});
  CHECK(s.image().automationWarpOf(s.a.value).fwd(P / 2) == 2 * P / 3);
  CHECK(s.image().automationWarpOf(s.b.value).fwd(P / 2) == 3 * P / 4);
  CHECK(s.image().automationWarpOf(engine::kSongWarpTrack).fwd(P / 2) == 2 * P / 3);
  CHECK(s.link->stats().compiles == st.compiles);

  // A into a group G; only G has a region: A follows it, B plays straight. G's own lanes follow its warp (G is not a
  // track of the sequence image: SequenceBuildOptions::laneWarps).
  auto g = ops::groupTracks(s.doc(), s.store.ids(), std::vector<TrackId>{s.a}, "G");
  REQUIRE(g.ok());
  REQUIRE(s.store.dispatch(g->command).ok());
  s.link->flush();
  TrackId group;
  forEachTrack(s.doc(), [&](const Track& t, const Track*) {
    if (t.kind == TrackKind::Group) group = t.id;
  });
  REQUIRE(group.valid());
  s.regions({GrooveRegion{{0, 4 * P}, late8(), group}});
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 18000}, {0, 12000}});
  CHECK(s.image().automationWarpOf(group.value).fwd(P / 2) == 3 * P / 4);
  CHECK(s.image().automationWarpOf(s.b.value).identity());
  // No regions: straight again.
  s.regions({});
  CHECK(s.onsets({s.a, s.b}) == std::vector<Onsets>{{0, 12000}, {0, 12000}});
  CHECK_FALSE(s.image().hasNoteWarps());
}
