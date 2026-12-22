// GR.6 / GR.12 / GL.5 (docs/plans/GR.md "GR.6", BR14.md "GL.5"; pq/document/region_groove.h): the grooves compiled into
// per-track warps — a track's warp is the sections of the groove it uses (here mostly each track its own named groove,
// tests/document/groove_util.h; straight elsewhere), notes vs automation (warpsAutomation), a 7/8 bar (period in
// ticks, phase from the section start), the recording's inverse and the MIDI export. GL.5: the Master and Inherit,
// Off, a disabled groove, shared tables.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <vector>

#include "doc_fixture.h"
#include "edit_helpers.h"
#include "groove_util.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/midi_export.h"
#include "pq/document/midi_file.h"
#include "pq/document/region_groove.h"
#include "pq/document/serialize.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/automation_curve.h"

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

// A section of one track's own groove (groove_util.h); setRegions gives every listed track its own groove with its
// sections, and empties the own grooves of the tracks not listed.
struct R {
  TickRange range;
  GrooveLayers groove;
  TrackId target;
  bool warpsAutomation = true;
};
void setRegions(Fixture& f, std::vector<R> rs) {
  std::vector<TrackId> tracks;
  forEachTrack(f.doc(), [&](const Track& t, const Track*) {
    if (t.groove.mode == GrooveMode::Main && t.groove.main != f.doc().masterGroove) tracks.push_back(t.id);
  });
  for (const R& r : rs)
    if (std::find(tracks.begin(), tracks.end(), r.target) == tracks.end()) tracks.push_back(r.target);
  for (const TrackId t : tracks) {
    std::vector<GrooveSection> s;
    for (const R& r : rs)
      if (r.target == t) s.push_back({r.range, r.groove, r.warpsAutomation});
    (void)groove_test::trackGroove(f.store, t, std::move(s));
  }
}

void must(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  commit(s, e);
}

}  // namespace

TEST_CASE("GR.12 / GL.5 RegionWarps: a track's warp is the sections of the groove it uses (a track's own named groove wins over its group's), straight elsewhere") {
  Fixture f;
  CHECK(RegionWarps(f.doc()).empty());
  // Lead: swing over [0, 2P), a later swing over [4P, 6P), a section that warps nothing (amount 0) over [6P, 8P).
  // Drums (the group): [4P, 6P). Kick (inside Drums): [4P, 5P) only. Bass, the return, the master: none.
  setRegions(f, {R{{0, 2 * P}, beatOf(swing8()), f.lead}, R{{4 * P, 6 * P}, beatOf(late8()), f.lead},
                 R{{6 * P, 8 * P}, beatOf(straight8()), f.lead}, R{{4 * P, 6 * P}, beatOf(late8()), f.drums},
                 R{{4 * P, 5 * P}, beatOf(swing8()), f.kick}});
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
  setRegions(f, {R{{0, 2 * P}, beatOf(straight8()), f.bass}});
  CHECK(RegionWarps(f.doc()).empty());
}

TEST_CASE("GL.1 RegionWarps: the note warp is both layers composed; Bar / Beat name each layer alone") {
  Fixture f;
  const Groove barMos = grooveSetMos(grooveDivide(W, 4), 1, 3);  // (GL.6: 4 beats, so the beat layer is swing8's beat)
  // Lead: both layers over [0, 2W); Bass: the beat layer only over [0, W); Kick: the bar layer only over [W, 2W).
  setRegions(f, {R{{0, 2 * W}, GrooveLayers{barMos, swing8()}, f.lead},
                 R{{0, W}, beatOf(swing8()), f.bass},
                 R{{W, 2 * W}, GrooveLayers{barMos, Groove{}}, f.kick}});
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
  setRegions(f, {R{{0, 8 * P}, beatOf(swing8()), f.lead, false}});
  {
    const RegionWarps w(f.doc());
    CHECK_FALSE(w.noteWarp(f.lead).identity());
    CHECK(w.automationWarp(f.lead).identity());  // notes swing, automation stays straight
  }
  // Lead: [0, 2P) warps automation, [2P, 4P) does not. Bass: one that does.
  setRegions(f, {R{{0, 2 * P}, beatOf(swing8()), f.lead}, R{{2 * P, 4 * P}, beatOf(swing8()), f.lead, false},
                 R{{0, 8 * P}, beatOf(swing8()), f.bass}});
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
  setRegions(f, {R{{start, start + 3 * bar}, GrooveLayers{g, Groove{}}, f.bass}});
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
  setRegions(f, {R{{0, 4 * W}, beatOf(swing8()), f.bass}});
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
  // Kick's clip K: quarter notes at 0, P, 2P, 3P with an 8th note added after each; Kick's groove swings them (GL.5: a
  // groove on Drums, the group around it, reaches Kick, which inherits it: checked first).
  std::vector<Note> add;
  for (int i = 0; i < 4; ++i) add.push_back(doctest_fixture::makeNote(f.store.ids(), i * P + P / 2, 3, P / 4));
  const ClipRef c{f.kick, f.clipK};
  REQUIRE(f.store.dispatch(AddNotes{c, add}).ok());
  setRegions(f, {R{{0, 4 * P}, beatOf(swing8()), f.drums}});
  {
    auto bytes = exportMidi(f.doc(), std::vector<ClipRef>{c}, ExportMidiOptions{MidiExportMode::TwelveEdo, 960});
    REQUIRE(bytes.ok());
    auto file = parseMidiFile(*bytes);
    REQUIRE(file.ok());
    const MidiNotes mn = resolveNotes(*file);
    REQUIRE(mn.notes.size() == 8);
    CHECK(mn.notes[1].tick == (2 * P / 3) / 231);  // the group's groove, inherited
  }
  setRegions(f, {R{{0, 4 * P}, beatOf(swing8()), f.kick}});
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

TEST_CASE("GL.5 RegionWarps: the Master is disabled (straight); enabling it grooves every inheriting track; Off stays straight; a group's groove reaches its members; one table per groove") {
  Fixture f;
  const GrooveId m = f.doc().masterGroove;
  // A section on the disabled Master: nothing plays it (identical to no groove at all). (DF.1: adding it switches the
  // groove on; switched off again, the section is kept and plays nothing.)
  must(f.store, ops::addGrooveSection(f.doc(), m, GrooveSection{{0, 4 * P}, beatOf(swing8())}));
  must(f.store, ops::setGrooveEnabled(f.doc(), m, false));
  CHECK(RegionWarps(f.doc()).empty());
  CHECK(RegionWarps::keyOf(f.doc()).users.empty());
  // Enabled: every track inherits it — Lead, Drums and Kick (through Drums), Bass, the return, the master.
  must(f.store, ops::setGrooveEnabled(f.doc(), m, true));
  {
    const RegionWarps w(f.doc());
    for (const TrackId t : {f.lead, f.drums, f.kick, f.bass, f.reverb, f.master}) {
      CAPTURE(t.value);
      CHECK(w.noteWarp(t).fwd(P / 2) == 2 * P / 3);
    }
    // One compiled table shared by every track using it.
    REQUIRE(w.tracks().size() == 6);
    for (const RegionWarps::TrackWarps& tw : w.tracks()) {
      CHECK(tw.notes.off == w.tracks()[0].notes.off);
      CHECK(tw.groove == m.value);
    }
  }
  // Off on Bass: straight; Off on the group: its inheriting member too.
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.bass, f.drums}, GrooveAssignment::off()));
  {
    const RegionWarps w(f.doc());
    for (const TrackId t : {f.bass, f.drums, f.kick}) CHECK(w.noteWarp(t).identity());
    CHECK(w.noteWarp(f.lead).fwd(P / 2) == 2 * P / 3);
  }
  // A named groove on the group reaches its member (Kick inherits); the Master stays on the others.
  auto e = ops::newGroove(f.doc(), f.store.ids(), nullptr, std::vector<TrackId>{f.drums});
  must(f.store, e);
  const GrooveId late = e->grooves.at(0);
  must(f.store, ops::addGrooveSection(f.doc(), late, GrooveSection{{0, 4 * P}, beatOf(late8())}));
  {
    const RegionWarps w(f.doc());
    CHECK(w.noteWarp(f.drums).fwd(P / 2) == 3 * P / 4);
    CHECK(w.noteWarp(f.kick).fwd(P / 2) == 3 * P / 4);
    CHECK(w.noteWarp(f.lead).fwd(P / 2) == 2 * P / 3);
    CHECK(w.noteWarp(f.bass).identity());
  }
  // Disabling the Master: its tracks straight again, its section kept.
  must(f.store, ops::setGrooveEnabled(f.doc(), m, false));
  CHECK(RegionWarps(f.doc()).noteWarp(f.lead).identity());
  CHECK(masterGrooveOf(f.doc())->sections.size() == 1);
}

// ---- GL.7: groove automation (hardness, swing, mode), sampled per cycle ----

namespace {

// A lane of `r` on track `on` with `pts` (tick, value), linear.
LaneId addGrooveLane(Fixture& f, TrackId on, ParamRef r, std::vector<std::pair<Ticks, float>> pts) {
  auto l = std::make_shared<AutomationLane>();
  l->id = f.store.ids().lane();
  l->param = r;
  for (const auto& [t, v] : pts) l->points.push_back({t, v, 0.0f, f.store.ids().breakpoint()});
  const Status s = f.store.dispatch(AddAutomationLane{on, l});
  REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
  return l->id;
}

// fwd of `x` under one static section [0, period) of layers `l` (the reference a cycle must match).
Ticks staticFwd(const GrooveLayers& l, Ticks x) {
  WarpPool pool;
  const WarpCycleId c = addGrooveCycle(pool, l, WarpFollow::Both);
  const WarpRange r = pool.addWarp(std::vector<WarpPiece>{{c, 0, grooveLayersPeriod(l), 0}});
  return pool.view(r).fwd(x);
}

}  // namespace

TEST_CASE("GL.7 groove automation: a hardness ramp over 4 bars — each bar's onsets are that bar's static groove") {
  Fixture f;
  const GrooveLayers base{grooveSetMos(grooveDivide(W, 8), 3, 5), Groove{}};  // a 3L 5s bar layer
  const GrooveId g = groove_test::trackGroove(f.store, f.lead, {groove_test::section({0, 4 * W}, base)});
  // The lane lives on another track (any track holds it, as a tuning lane): 0.2 at bar 1 → 0.8 at bar 4.
  addGrooveLane(f, f.bass, ParamRef::groove(ParamKind::GrooveHardness, g, GrooveLayer::Bar), {{0, 0.2f}, {3 * W, 0.8f}});
  const AutomationLane& lane = *findTrackPtr(f.doc(), f.bass)->lanes.back();
  const RegionWarps w(f.doc());
  const TimeWarp r = w.noteWarp(f.lead);
  REQUIRE_FALSE(r.identity());
  CHECK(r.spans().size() == 4);  // one table per distinct value, one piece per bar
  const std::vector<GrooveNode> nodes = grooveNodes(base.bar);
  for (Ticks bar = 0; bar < 4; ++bar) {
    CAPTURE(bar);
    GrooveLayers l = base;
    const double h = pq::evalAutomation(std::span<const Breakpoint>(lane.points), static_cast<double>(bar * W));
    CHECK(h == doctest::Approx(0.2 + 0.2 * static_cast<double>(bar)));
    l.bar = grooveSetHardness(base.bar, h);
    CHECK_FALSE(grooveLayersIsStraight(l));
    for (const GrooveNode& n : nodes) CHECK(r.fwd(bar * W + n.src) - bar * W == staticFwd(l, n.src));
    CHECK(r.fwd(bar * W) == bar * W);  // continuous: identity at every cycle start
  }
  // Harder bars move the onsets: bar 4's third onset is not bar 1's.
  CHECK(r.fwd(3 * W + nodes[2].src) - 3 * W != r.fwd(nodes[2].src));
  // The lane itself is never warped (no home track): straight.
  const Track* bass = findTrackPtr(f.doc(), f.bass);
  REQUIRE(bass != nullptr);
  CHECK_FALSE(laneWarpOwner(*bass, *bass->lanes.back()).valid());
  // A constant lane: one value everywhere → one piece over the whole section.
  Fixture f2;
  const GrooveId g2 = groove_test::trackGroove(f2.store, f2.lead, {groove_test::section({0, 4 * W}, base)});
  addGrooveLane(f2, f2.lead, ParamRef::groove(ParamKind::GrooveHardness, g2, GrooveLayer::Bar), {{0, 0.5f}});
  const RegionWarps w2(f2.doc());
  CHECK(w2.noteWarp(f2.lead).spans().size() == 1);
  GrooveLayers half = base;
  half.bar = grooveSetHardness(base.bar, 0.5);
  CHECK(w2.noteWarp(f2.lead).fwd(3 * W + nodes[2].src) - 3 * W == staticFwd(half, nodes[2].src));
}

TEST_CASE("GL.7 groove automation: swing and mode lanes per layer, the key follows the points, RemoveGroove drops the lanes") {
  Fixture f;
  // (GL.6: nested — the beat layer's period becomes the bar's eighth, P/2, each cut in two)
  const GrooveLayers base = normalizeGrooveLayers({grooveSetMos(grooveDivide(W, 8), 3, 5), grooveDivide(P, 2)});
  const GrooveId g = groove_test::trackGroove(f.store, f.lead, {groove_test::section({0, 2 * W}, base)});
  const RegionWarps::Key k0 = RegionWarps::keyOf(f.doc());
  // Beat-layer swing steps at bar 2 (the section period is the bar layer's); the bar layer's mode M2 there.
  addGrooveLane(f, f.lead, ParamRef::groove(ParamKind::GrooveSwing, g, GrooveLayer::Beat), {{0, 0.0f}, {W, 0.0f}, {W, 1.0f / 3.0f}});
  addGrooveLane(f, f.lead, ParamRef::groove(ParamKind::GrooveMode, g, GrooveLayer::Bar), {{0, 0.0f}, {W, 0.0f}, {W, 1.0f}});
  const RegionWarps::Key k1 = RegionWarps::keyOf(f.doc());
  CHECK_FALSE(k1 == k0);
  CHECK(k1.lanes.size() == 2);
  const RegionWarps w(f.doc());
  GrooveLayers bar2 = base;
  bar2.beat = grooveSwing(base.beat, 1.0 / 3.0);
  bar2.bar = grooveSetRotation(base.bar, 1);
  for (Ticks x = 0; x < W; x += P / 8) {
    CAPTURE(x);
    CHECK(w.noteWarp(f.lead).fwd(x) == staticFwd(base, x));
    CHECK(w.noteWarp(f.lead).fwd(W + x) - W == staticFwd(bar2, x));
  }
  // Asked again: the same key (no recompile).
  CHECK(RegionWarps::keyOf(f.doc()) == k1);
  // grooveLayersAt / automatedCycleStart: what the views show for a tick inside bar 2.
  const GrooveSection& sec = findGroove(f.doc(), g)->sections.front();
  CHECK(automatedCycleStart(sec, W + 7) == W);
  CHECK(grooveLayersAt(sec.groove, grooveLanes(f.doc(), g), W) == bar2);
  // A file round trip keeps a beat-layer lane (target 1).
  {
    const Result<std::string> text = serializeProject(f.doc());
    REQUIRE(text.ok());
    const Result<LoadedProject> back = parseProject(text.value());
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(RegionWarps::keyOf(*back.value().project) == k1);
  }
  // Removing the groove (the track Off first) removes its lanes wherever they live.
  REQUIRE(f.store.dispatch(SetTrackGroove{f.lead, GrooveAssignment::off()}).ok());
  REQUIRE(f.store.dispatch(RemoveGroove{g}).ok());
  bool any = false;
  forEachTrack(f.doc(), [&](const Track& t, const Track*) {
    for (const LanePtr& l : t.lanes) any = any || isGrooveParamKind(l->param.kind);
  });
  CHECK_FALSE(any);
}

TEST_CASE("GL.7 groove automation: lookups over per-cycle pieces allocate nothing (RtScope); the compile cost and the cap") {
  Fixture f;
  const GrooveLayers base = normalizeGrooveLayers({grooveSetMos(grooveDivide(W, 8), 3, 5), grooveSwing(grooveDivide(P, 2), 0.1)});
  // 4096 bars, hardness ramping over all of them: past kMaxAutomatedCycles, so every 2nd cycle start is sampled.
  const Ticks bars = 2 * kMaxAutomatedCycles;
  const GrooveId g = groove_test::trackGroove(f.store, f.lead, {groove_test::section({0, bars * W}, base)});
  addGrooveLane(f, f.bass, ParamRef::groove(ParamKind::GrooveHardness, g, GrooveLayer::Bar), {{0, -0.9f}, {bars * W, 0.9f}});
  const auto t0 = std::chrono::steady_clock::now();
  const RegionWarps w(f.doc());
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  MESSAGE("GL.7 compile: " << bars << " bars ramped, " << w.noteWarp(f.lead).spans().size() << " spans, " << ms << " ms");
  const TimeWarp r = w.noteWarp(f.lead);
  CHECK(r.spans().size() <= static_cast<size_t>(kMaxAutomatedCycles));
  CHECK(automatedCycleStride(bars) == 2);
  // Values step per sampled cycle: bar 3 plays bar 2's table.
  const std::vector<GrooveNode> nodes = grooveNodes(base.bar);
  CHECK(r.fwd(3 * W + nodes[2].src) - 3 * W == r.fwd(2 * W + nodes[2].src) - 2 * W);
  WarpCursor c;
  Ticks sum = 0;
  CHECK(pq::alloc_trap::countRtViolations([&] {
          for (Ticks x = 0; x < 64 * W; x += P / 8) sum += r.fwd(x, c) + r.inv(x, c);
        }) == 0);
  CHECK(sum > 0);
}
