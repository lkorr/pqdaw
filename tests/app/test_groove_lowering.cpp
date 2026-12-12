// GR.3 (docs/plans/GR.md "GR.3"): the lowering of clip grooves. lowerClipDesc (src/app/src/project_link_ji.h; tested
// directly through its private header, it is the ONE lowering of a clip) places every note and every flattened curve
// point at G(content tick) (doc::ClipGrooveWarp: cycles from content 0, cut cycles identity); a groove edit re-lowers
// the clip through ProjectLink (the clip node is the reuse key) and the probe hears the note move.
#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../../src/app/src/project_link_ji.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/document/clip_groove.h"
#include "pq/document/pitch_resolve.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr Ticks P = kPpq;  // a one-beat groove; 120 BPM: P = 24000 samples at 48 kHz

Groove swing8() { return grooveSwing(grooveDivide(P, 2), 1.0 / 3.0); }  // P/2 plays at 2P/3

struct Song {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  TrackId track;
  ClipRef ref;
  Song(std::vector<Note> notes, Ticks length, bool probe = false) {
    IdSource& ids = store.ids();
    track = ids.track();
    Batch b{"groove fixture", {}};
    b.commands.push_back(AddTrack{playback_fixture::track(track, TrackKind::Midi, "Groove"), {}, kAppend});
    ClipPtr c = playback_fixture::clip(ids, 0, length, std::move(notes), "Groove");
    ref = ClipRef{track, c->id};
    b.commands.push_back(AddClip{track, c});
    REQUIRE(store.dispatch(b).ok());
    playback_fixture::wireSeries(store);
    if (probe) (void)test_blocks::addProbeInstrument(store, track);
  }
  const Project& doc() const { return *store.current(); }
  const NoteClip& clip() const { return *findTrackPtr(doc(), track)->clips.front().clip; }
  void must(const ops::EditResult& e) { test_blocks::dispatchEdit(store, e); }
  engine::ClipDesc lowered() const {
    auto cp = resolveClipPitches(doc(), track, ref.clip);
    REQUIRE(cp.ok());
    return app::lowerClipDesc(doc(), clip(), *cp, {}, false);
  }
};

const engine::NoteDesc& byId(const engine::ClipDesc& cd, NoteId id) {
  for (const engine::NoteDesc& n : cd.notes)
    if (n.id == id.value) return n;
  FAIL("note not lowered");
  return cd.notes.front();
}

}  // namespace

TEST_CASE("GR.3 lowering: notes and a pitch curve at G(tick); a loop of 3.5 periods leaves the cut cycle alone") {
  for (const NoteClipMode mode : {NoteClipMode::Hz, NoteClipMode::Midi}) {
    CAPTURE(static_cast<int>(mode));
    std::vector<Note> ns;
    Song s({}, 4 * P);
    for (int i = 0; i < 8; ++i) ns.push_back(playback_fixture::note(s.store.ids(), i * P / 2, P / 2, i));
    REQUIRE(s.store.dispatch(AddNotes{s.ref, ns}).ok());
    if (mode == NoteClipMode::Midi) s.must(ops::convertClipMode(s.doc(), s.ref, NoteClipMode::Midi));
    NoteCurves nc;  // on the off-beat note 1 (written [P/2, P)), cents from its start
    nc.note = ns[1].id;
    nc.pitch = {{0, 0.0f, 0.0f, {}}, {P / 4, 50.0f, 0.0f, {}}, {P / 2, 100.0f, 0.0f, {}}};
    REQUIRE(s.store.dispatch(SetNoteCurves{s.ref, {nc}}).ok());
    REQUIRE(s.store.dispatch(SetClipLoop{s.ref, ClipLoop{true, 0, 7 * P / 2}}).ok());
    const engine::ClipDesc plain = s.lowered();
    s.must(ops::setClipGroove(s.doc(), s.ref, swing8()));
    const engine::ClipDesc cd = s.lowered();
    REQUIRE(cd.notes.size() == 8);
    for (int i = 0; i < 8; ++i) {
      CAPTURE(i);
      const engine::NoteDesc& n = byId(cd, ns[static_cast<size_t>(i)].id);
      const engine::NoteDesc& was = byId(plain, ns[static_cast<size_t>(i)].id);
      CHECK(n.hz == was.hz);  // only time moves
      CHECK(n.key == was.key);
      const Ticks beat = (i / 2) * P;
      if (i >= 6) {  // the cycle [3P, 4P) is cut by the loop end (3.5 P): identity
        CHECK(n.start == i * P / 2);
        CHECK(n.length == P / 2);
      } else if (i % 2 == 0) {
        CHECK(n.start == beat);
        CHECK(n.length == 2 * P / 3);
      } else {
        CHECK(n.start == beat + 2 * P / 3);
        CHECK(n.length == P / 3);
      }
    }
    // The curve's points: written content ticks P/2, 3P/4, P → played 2P/3, 5P/6, P.
    const engine::NoteDesc& bent = byId(cd, ns[1].id);
    REQUIRE(bent.pitchCurve.size() == 3);
    CHECK(bent.pitchCurve[0].tick == 2 * P / 3);
    CHECK(bent.pitchCurve[1].tick == 5 * P / 6);
    CHECK(bent.pitchCurve[1].value == doctest::Approx(50.0f));
    CHECK(bent.pitchCurve[2].tick == P);
    REQUIRE(byId(plain, ns[1].id).pitchCurve.size() == 3);
    CHECK(byId(plain, ns[1].id).pitchCurve[1].tick == 3 * P / 4);
    // Amount 0: what no groove lowers.
    Groove off = swing8();
    off.amount = 0.0f;
    s.must(ops::setClipGroove(s.doc(), s.ref, off));
    const engine::ClipDesc zero = s.lowered();
    for (size_t i = 0; i < 8; ++i) {
      CHECK(zero.notes[i].start == plain.notes[i].start);
      CHECK(zero.notes[i].length == plain.notes[i].length);
      CHECK(zero.notes[i].pitchCurve.size() == plain.notes[i].pitchCurve.size());
    }
  }
}

TEST_CASE("GR.3 link: a groove edit re-lowers the clip and the probe hears the off-beat move to the triplet") {
  Song s({}, 4 * P, true);
  const std::vector<Note> ns = {playback_fixture::note(s.store.ids(), 0, P / 4, 0),
                                playback_fixture::note(s.store.ids(), P / 2, P / 4, 4)};
  REQUIRE(s.store.dispatch(AddNotes{s.ref, ns}).ok());
  app::LinkConfig cfg;
  cfg.compileThread = false;
  cfg.sleepAfterMs = 0.0f;
  auto made = app::ProjectLink::create(cfg, s.store.current());
  REQUIRE(made.ok());
  std::unique_ptr<app::ProjectLink> link = std::move(made.value());
  [[maybe_unused]] const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  // The first sample after the first note's end where the second sounds (samples; 120 BPM: P = 24000).
  auto secondOnset = [&]() -> size_t {
    engine::BufferSink sink;
    REQUIRE(link->renderOffline(0, 48000, sink).ok());
    const std::vector<float>& out = sink.channels.at(0);
    size_t i = 10000;  // after the first note (it ends by 8000 samples, warped or not)
    while (i < out.size() && std::fabs(out[i]) < 1e-6f) ++i;
    return i;
  };
  const size_t before = secondOnset();
  CHECK(before >= 12000);
  CHECK(before < 12100);
  const app::LinkStats st = link->stats();
  s.must(ops::setClipGroove(s.doc(), s.ref, swing8()));
  link->flush();
  CHECK(link->stats().clipLowerings == st.clipLowerings + 1);
  CHECK(link->stats().compiles == st.compiles);  // a Sequence change: no compile
  const size_t after = secondOnset();
  CHECK(after >= 16000);
  CHECK(after < 16100);
}
