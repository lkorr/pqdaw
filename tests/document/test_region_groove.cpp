// GR.6 / GR.12 (docs/plans/GR.md "GR.6", "Round 3"; pq/document/region_groove.h): the tracks' groove sections compiled
// into per-track warps — a track's warp is its OWN sections only (nothing inherited from groups, no song-wide groove,
// straight elsewhere), notes vs automation (warpsAutomation), a 7/8 bar (period in ticks, phase from the section
// start), the recording's inverse (takes and overdubs land on the written grid) and the MIDI export.

#include <doctest/doctest.h>

#include <cstdlib>
#include <vector>

#include "doc_fixture.h"
#include "edit_helpers.h"
#include "pq/document/edit_ops.h"
#include "pq/document/midi_export.h"
#include "pq/document/midi_file.h"
#include "pq/document/region_groove.h"

using namespace pq;
using namespace pq::doc;
using doctest_fixture::Fixture;
using edit_test::commit;

namespace {

constexpr Ticks P = kPpq;
constexpr Ticks W = kTicksPerWhole;

Groove swing8() { return grooveSwing(grooveDivide(P, 2), 1.0 / 3.0); }  // P/2 plays at 2P/3
Groove straight8() {  // a region that governs but warps nothing
  Groove g = swing8();
  g.amount = 0.0f;
  return g;
}
Groove late8() { return grooveSwing(grooveDivide(P, 2), 0.5); }  // P/2 plays at 3P/4
GrooveLayers beatOf(const Groove& g) { return GrooveLayers{Groove{}, g}; }  // GL.1: one layer

void setRegions(Fixture& f, std::vector<GrooveRegion> r) { REQUIRE(f.store.dispatch(SetGrooveRegions{std::move(r)}).ok()); }

void must(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  commit(s, e);
}

}  // namespace

TEST_CASE("GR.12 RegionWarps: a track's warp is its own sections only — nothing inherited, straight elsewhere") {
  Fixture f;
  CHECK(RegionWarps(f.doc()).empty());
  // Lead: swing over [0, 2P), a later swing over [4P, 6P), a section that warps nothing (amount 0) over [6P, 8P).
  // Drums (the group): [4P, 6P). Kick (inside Drums): [4P, 5P) only. Bass, the return, the master: none.
  setRegions(f, {GrooveRegion{{0, 2 * P}, beatOf(swing8()), f.lead}, GrooveRegion{{4 * P, 6 * P}, beatOf(late8()), f.lead},
                 GrooveRegion{{6 * P, 8 * P}, beatOf(straight8()), f.lead}, GrooveRegion{{4 * P, 6 * P}, beatOf(late8()), f.drums},
                 GrooveRegion{{4 * P, 5 * P}, beatOf(swing8()), f.kick}});
  const RegionWarps w(f.doc());
  CHECK_FALSE(w.empty());
  auto at = [&](TrackId t, Ticks beat) { return w.noteWarp(t).fwd(beat * P + P / 2) - beat * P; };
  for (Ticks beat = 0; beat < 9; ++beat) {
    CAPTURE(beat);
    CHECK(at(f.lead, beat) == (beat < 2 ? 2 * P / 3 : beat == 4 || beat == 5 ? 3 * P / 4 : P / 2));
    CHECK(at(f.drums, beat) == (beat == 4 || beat == 5 ? 3 * P / 4 : P / 2));
    CHECK(at(f.kick, beat) == (beat == 4 ? 2 * P / 3 : P / 2));  // its own section; the group's does not reach it
    CHECK(at(f.bass, beat) == P / 2);
  }
  for (const TrackId t : {f.bass, f.reverb, f.master}) {
    CHECK(w.noteWarp(t).identity());
    CHECK(w.automationWarp(t).identity());
  }
  CHECK(w.noteWarp(TrackId{}).identity());  // no track: straight (there is no song-wide groove)
  // Only the tracks with a warp are listed (sorted by id).
  REQUIRE(w.tracks().size() == 3);
  CHECK(w.tracks()[0].track == f.lead.value);
  CHECK(w.tracks()[1].track == f.drums.value);
  CHECK(w.tracks()[2].track == f.kick.value);
  // Monotone and continuous across the sections' edges (whole cycles, identity at every edge).
  for (const TrackId t : {f.lead, f.kick, f.drums}) {
    Ticks prev = -1;
    for (Ticks x = 0; x <= 9 * P; x += P / 16) {
      const Ticks y = w.noteWarp(t).fwd(x);
      CHECK(y > prev);
      prev = y;
      if (x % P == 0) CHECK(y == x);
    }
  }
  // A track whose sections all warp nothing is not listed at all.
  setRegions(f, {GrooveRegion{{0, 2 * P}, beatOf(straight8()), f.bass}});
  CHECK(RegionWarps(f.doc()).empty());
}

TEST_CASE("GL.1 RegionWarps: the note warp is both layers composed; Bar / Beat name each layer alone") {
  Fixture f;
  const Groove barMos = grooveSetMos(grooveDivide(W, 8), 3, 5);
  // Lead: both layers over [0, 2W); Bass: the beat layer only over [0, W); Kick: the bar layer only over [W, 2W).
  setRegions(f, {GrooveRegion{{0, 2 * W}, GrooveLayers{barMos, swing8()}, f.lead},
                 GrooveRegion{{0, W}, beatOf(swing8()), f.bass},
                 GrooveRegion{{W, 2 * W}, GrooveLayers{barMos, Groove{}}, f.kick}});
  const RegionWarps w(f.doc());
  WarpPool barPool, beatPool;  // (one pool per view: a view points into its pool's vectors)
  const TimeWarp barAlone = barPool.view(barPool.addWarp(std::vector<WarpPiece>{{addGrooveCycle(barPool, barMos), 0, 2 * W, 0}}));
  const TimeWarp beatAlone = beatPool.view(beatPool.addWarp(std::vector<WarpPiece>{{addGrooveCycle(beatPool, swing8()), 0, 2 * W, 0}}));
  for (Ticks x = 0; x < 2 * W; x += 13) {
    CAPTURE(x);
    CHECK(w.noteWarp(f.lead, WarpFollow::Bar).fwd(x) == barAlone.fwd(x));
    CHECK(w.noteWarp(f.lead, WarpFollow::Beat).fwd(x) == beatAlone.fwd(x));
    CHECK(std::abs(w.noteWarp(f.lead).fwd(x) - barAlone.fwd(beatAlone.fwd(x))) <= 2);
    CHECK(w.noteWarp(f.lead, WarpFollow::Both).fwd(x) == w.noteWarp(f.lead).fwd(x));
  }
  // One layer warped: Both is that layer, the layer's own range is the same range, the other layer is straight.
  const RegionWarps::TrackWarps* bass = nullptr;
  const RegionWarps::TrackWarps* kick = nullptr;
  for (const RegionWarps::TrackWarps& t : w.tracks()) {
    if (t.track == f.bass.value) bass = &t;
    if (t.track == f.kick.value) kick = &t;
  }
  REQUIRE(bass != nullptr);
  REQUIRE(kick != nullptr);
  CHECK(bass->notesBeat.off == bass->notes.off);
  CHECK(bass->notesBeat.count == bass->notes.count);
  CHECK(bass->notesBar.count == 0);
  CHECK(w.noteWarp(f.bass, WarpFollow::Bar).identity());
  CHECK(kick->notesBar.off == kick->notes.off);
  CHECK(kick->notesBeat.count == 0);
  for (Ticks x = W; x < 2 * W; x += 11) CHECK(w.noteWarp(f.kick).fwd(x) == barAlone.fwd(x - W) + W);
}

TEST_CASE("GR.6 RegionWarps: automation follows only the sections that warp it; lanes without a home track are straight") {
  Fixture f;
  setRegions(f, {GrooveRegion{{0, 8 * P}, beatOf(swing8()), f.lead, false}});
  {
    const RegionWarps w(f.doc());
    CHECK_FALSE(w.noteWarp(f.lead).identity());
    CHECK(w.automationWarp(f.lead).identity());  // notes swing, automation stays straight
  }
  // Lead: [0, 2P) warps automation, [2P, 4P) does not. Bass: one that does.
  setRegions(f, {GrooveRegion{{0, 2 * P}, beatOf(swing8()), f.lead}, GrooveRegion{{2 * P, 4 * P}, beatOf(swing8()), f.lead, false},
                 GrooveRegion{{0, 8 * P}, beatOf(swing8()), f.bass}});
  const RegionWarps w(f.doc());
  CHECK(w.noteWarp(f.lead).fwd(2 * P + P / 2) == 2 * P + 2 * P / 3);
  CHECK(w.automationWarp(f.lead).fwd(2 * P + P / 2) == 2 * P + P / 2);
  CHECK(w.automationWarp(f.lead).fwd(P / 2) == 2 * P / 3);
  CHECK(w.automationWarp(f.bass).fwd(2 * P + P / 2) == 2 * P + 2 * P / 3);
  CHECK(w.automation(f.bass).off == w.notes(f.bass).off);  // every section warps automation: one span list
  // Lane owners: Lead's volume lane follows Lead; Bass's lane on a tuning's generator has no home track: straight,
  // whatever Bass's own groove is.
  const Track& lead = f.track(f.lead);
  const Track& bass = f.track(f.bass);
  REQUIRE(!lead.lanes.empty());
  REQUIRE(!bass.lanes.empty());
  CHECK(laneWarpOwner(lead, *lead.lanes.front()) == f.lead);
  CHECK_FALSE(laneWarpOwner(bass, *bass.lanes.front()).valid());
  CHECK(w.automationWarp(laneWarpOwner(bass, *bass.lanes.front())).identity());
}

TEST_CASE("GR.6 RegionWarps: a 7/8 bar inside a region — period in ticks, phase from the region start, no re-phase") {
  Fixture f;
  // Bars 0–1 in 4/4, then 7/8: bar 2 starts at 2W and lasts 7 eighths.
  REQUIRE(f.store.dispatch(SetTimeSignatures{{TimeSigChange{0, {4, 4}}, TimeSigChange{2, {7, 8}}}}).ok());
  const Ticks bar = 7 * P / 2;
  const Ticks start = 2 * W;
  // A one-bar (7/8) groove swinging the eighth pairs: nodes every eighth, the 1st, 3rd, 5th pushed late.
  const Groove g = grooveSwing(grooveDivide(bar, 7), 1.0 / 3.0);
  REQUIRE(grooveNodes(g).size() == 6);
  setRegions(f, {GrooveRegion{{start, start + 3 * bar}, GrooveLayers{g, Groove{}}, f.bass}});
  const RegionWarps w(f.doc());
  const TimeWarp r = w.noteWarp(f.bass);
  for (Ticks k = 0; k < 3; ++k) {
    const Ticks c = start + k * bar;
    CAPTURE(k);
    CHECK(r.fwd(c) == c);          // every bar line stays (whole cycles from the region start)
    for (const GrooveNode& n : grooveNodes(g)) CHECK(r.fwd(c + n.src) == c + n.dst);
  }
  CHECK(r.fwd(start + 3 * bar + P / 2) == start + 3 * bar + P / 2);  // past the region
  CHECK(r.fwd(start - P / 2) == start - P / 2);                       // before it (4/4 bars untouched)
}

TEST_CASE("GR.6 recording under a track groove: takes and overdubs land on the written grid (R⁻¹, then quantize)") {
  Fixture f;
  setRegions(f, {GrooveRegion{{0, 4 * W}, beatOf(swing8()), f.bass}});
  // Played on the warped 8ths (k·P, k·P + 2P/3), a little late, each until the next warped line; a bend on an off-beat.
  const Ticks late = P / 48;
  auto played = [&](Ticks clipStart) {
    NoteClip pass = *doctest_fixture::makeClip(f.store.ids(), clipStart, W, {});
    std::vector<Note> ns;
    for (int i = 0; i < 4; ++i) {
      ns.push_back(doctest_fixture::makeNote(f.store.ids(), i * P + late, 1, 2 * P / 3 - late));
      const Ticks l = i == 0 ? 0 : late;  // the bent off-beat exactly on its warped line
      ns.push_back(doctest_fixture::makeNote(f.store.ids(), i * P + 2 * P / 3 + l, 2, P / 3 - l));
    }
    NoteCurves nc;
    nc.note = ns[1].id;
    nc.pitch = {{0, 0.0f, 0.0f, {}}, {P / 6, 20.0f, 0.0f, {}}};  // played at the warped 3P/4 line
    pass.curves = std::make_shared<const NoteCurveList>(NoteCurveList{nc});
    pass.notes = NoteSeq::fromNotes(ns).value();
    return pass;
  };
  auto check = [&](const NoteClip& out) {
    REQUIRE(out.notes.size() == 8);
    int i = 0;
    for (const Note& n : out.notes) {
      CAPTURE(i);
      CHECK(n.start + out.start - out.contentStart == out.start + i * P / 2);  // the written 8ths
      CHECK(n.length == P / 2);                                                // ends: R⁻¹ of the played end
      if (i == 1) {
        const NoteCurves* got = findNoteCurves(out, n.id);
        REQUIRE(got != nullptr);
        CHECK(got->pitch.at(1).tick == P / 4);  // played P/6 after the warped off-beat = written P/4 after it
      }
      ++i;
    }
  };
  SUBCASE("a take on Bass, record quantize 8ths") {
    const NoteClip pass = played(0);
    ops::RecordingCommit rc;
    ops::RecordedTrack rt;
    rt.track = f.bass;
    rt.quantize = P / 2;
    rt.passes.push_back(ClipSlot{pass.id, std::make_shared<const NoteClip>(pass), nullptr});
    rc.tracks.push_back(rt);
    must(f.store, ops::commitRecording(f.doc(), f.store.ids(), rc));
    const Track& t = f.track(f.bass);
    REQUIRE(t.clips.size() == 1);
    check(*t.clips.front().clip);
  }
  SUBCASE("an overdub into a clip on Bass, record quantize 8ths") {
    NoteClip host = *doctest_fixture::makeClip(f.store.ids(), W, W, {});
    const ClipId hostId = host.id;
    REQUIRE(f.store.dispatch(AddClip{f.bass, std::make_shared<const NoteClip>(host)}).ok());
    const NoteClip pass = played(W);
    ops::RecordingCommit rc;
    ops::RecordedTrack rt;
    rt.track = f.bass;
    rt.overdub = true;
    rt.quantize = P / 2;
    rt.passes.push_back(ClipSlot{pass.id, std::make_shared<const NoteClip>(pass), nullptr});
    rc.tracks.push_back(rt);
    must(f.store, ops::commitRecording(f.doc(), f.store.ids(), rc));
    check(f.clip(f.bass, hostId));
  }
}

TEST_CASE("GR.6 MIDI export: notes where their track's groove plays them (option, default on)") {
  Fixture f;
  // Kick's clip K: quarter notes at 0, P, 2P, 3P with an 8th note added after each; Kick's groove swings them (a
  // section on Drums, the group around it, does not: checked first).
  std::vector<Note> add;
  for (int i = 0; i < 4; ++i) add.push_back(doctest_fixture::makeNote(f.store.ids(), i * P + P / 2, 3, P / 4));
  const ClipRef c{f.kick, f.clipK};
  REQUIRE(f.store.dispatch(AddNotes{c, add}).ok());
  setRegions(f, {GrooveRegion{{0, 4 * P}, beatOf(swing8()), f.drums}});
  {
    auto bytes = exportMidi(f.doc(), std::vector<ClipRef>{c}, ExportMidiOptions{MidiExportMode::TwelveEdo, 960});
    REQUIRE(bytes.ok());
    auto file = parseMidiFile(*bytes);
    REQUIRE(file.ok());
    const MidiNotes mn = resolveNotes(*file);
    REQUIRE(mn.notes.size() == 8);
    CHECK(mn.notes[1].tick == (P / 2) / 231);  // straight
  }
  setRegions(f, {GrooveRegion{{0, 4 * P}, beatOf(swing8()), f.kick}});
  for (const bool on : {true, false}) {
    CAPTURE(on);
    ExportMidiOptions o{MidiExportMode::TwelveEdo, 960};  // a file tick = 231 ticks (kPpq / 960)
    o.grooves = on;
    auto bytes = exportMidi(f.doc(), std::vector<ClipRef>{c}, o);
    REQUIRE(bytes.ok());
    auto file = parseMidiFile(*bytes);
    REQUIRE(file.ok());
    const MidiNotes mn = resolveNotes(*file);
    REQUIRE(mn.notes.size() == 8);
    for (size_t i = 0; i < 8; ++i) {
      CAPTURE(i);
      const Ticks beat = static_cast<Ticks>(i / 2) * P;
      CHECK(mn.notes[i].tick == (i % 2 == 0 ? beat : beat + (on ? 2 * P / 3 : P / 2)) / 231);
    }
  }
}
