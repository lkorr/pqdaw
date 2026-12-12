// GR.2: grooves in the document — NoteClip::groove, Timeline::grooveRegions, their commands, ops (set, add / replace
// with trimming, delete, commit = bake), the clip groove's loop / end rule (clip_groove.h), track removal, files, the
// recording's inverse and the MIDI export (GR.3).

#include <doctest/doctest.h>

#include <vector>

#include "doc_fixture.h"
#include "edit_helpers.h"
#include "pq/document/clip_groove.h"
#include "pq/document/edit_ops.h"
#include "pq/document/midi_export.h"
#include "pq/document/midi_file.h"
#include "pq/document/serialize.h"

using namespace pq;
using namespace pq::doc;
using doctest_fixture::Fixture;
using edit_test::commit;

namespace {

constexpr Ticks P = kPpq;  // a one-beat groove

// Straight 8ths swung to the triplet: P/2 plays at 2P/3.
Groove swing8() { return grooveSwing(grooveDivide(P, 2), 1.0 / 3.0); }

void must(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  commit(s, e);
}

// Fixture's clip B (Lead, 8 bars in, one bar long; notes at 0, P, 2P), its notes replaced by 8ths [0, 8) · P/2.
ClipRef eighthsClip(Fixture& f, std::vector<NoteId>* ids = nullptr) {
  const ClipRef c{f.lead, f.clipB};
  std::vector<NoteKey> old;
  for (const Note& n : f.clip(f.lead, f.clipB).notes) old.push_back(keyOf(n));
  REQUIRE(f.store.dispatch(RemoveNotes{c, old}).ok());
  std::vector<Note> ns;
  for (int i = 0; i < 8; ++i) ns.push_back(doctest_fixture::makeNote(f.store.ids(), i * P / 2, i, P / 2));
  if (ids)
    for (const Note& n : ns) ids->push_back(n.id);
  REQUIRE(f.store.dispatch(AddNotes{c, ns}).ok());
  return c;
}

const Note& noteById(const NoteClip& c, NoteId id) {
  const Note* n = c.notes.findById(id);
  REQUIRE(n != nullptr);
  return *n;
}

}  // namespace

TEST_CASE("GR.2 clip groove: loop / end rule (cycles from content 0, cut cycles identity)") {
  NoteClip c;
  c.groove = swing8();
  c.length = 4 * P;
  c.loop = ClipLoop{true, 0, 7 * P / 2};  // 3.5 periods: the last half cycle is cut by the loop end
  {
    const ClipGrooveWarp w(c);
    REQUIRE_FALSE(w.identity());
    for (Ticks k = 0; k < 3; ++k) {
      CHECK(w.warp().fwd(k * P) == k * P);
      CHECK(w.warp().fwd(k * P + P / 2) == k * P + 2 * P / 3);
    }
    CHECK(w.warp().fwd(3 * P + P / 2) == 3 * P + P / 2);  // the cut cycle
    CHECK(w.warp().fwd(5 * P + P / 2) == 5 * P + P / 2);  // past the loop end
  }
  c.loop = ClipLoop{true, P / 2, 3 * P};  // a loop start mid-cycle: [0, P/2) and the cycle it cuts are identity
  {
    const ClipGrooveWarp w(c);
    CHECK(w.warp().fwd(P / 4) == P / 4);
    CHECK(w.warp().fwd(P + P / 2) == P + 2 * P / 3);
    CHECK(w.warp().fwd(2 * P + P / 2) == 2 * P + 2 * P / 3);
  }
  c.loop.enabled = false;  // the content end (contentStart + length = 4P + P/4 … cuts the 5th cycle)
  c.contentStart = P / 4;
  {
    const ClipGrooveWarp w(c);
    CHECK(w.warp().fwd(3 * P + P / 2) == 3 * P + 2 * P / 3);
    CHECK(w.warp().fwd(4 * P + P / 8) == 4 * P + P / 8);
  }
  c.groove = Groove{};
  CHECK(ClipGrooveWarp(c).identity());
  c.groove = swing8();
  c.groove.amount = 0.0f;
  CHECK(ClipGrooveWarp(c).identity());
}

TEST_CASE("GR.2 setClipGroove: normalised, no-op when equal, none when empty; refused for audio / missing clips") {
  Fixture f;
  const ClipRef c{f.lead, f.clipB};
  must(f.store, ops::setClipGroove(f.doc(), c, swing8()));
  CHECK(f.clip(f.lead, f.clipB).groove == swing8());
  auto again = ops::setClipGroove(f.doc(), c, swing8());
  REQUIRE(again.ok());
  CHECK(again->empty());
  must(f.store, ops::setClipGroove(f.doc(), c, grooveDivide(P, 1)));  // no nodes: no groove
  CHECK(f.clip(f.lead, f.clipB).groove == Groove{});
  CHECK_FALSE(ops::setClipGroove(f.doc(), ClipRef{f.lead, ClipId{9999}}, swing8()).ok());
  // An unnormalised groove is refused by the command's check when it comes in through a whole clip (AddClip).
  NoteClip bad = *doctest_fixture::makeClip(f.store.ids(), 20 * kTicksPerWhole, P, {});
  bad.groove = Groove{P, {{P / 2, P}}, 1.0f};
  CHECK_FALSE(f.store.dispatch(AddClip{f.bass, std::make_shared<const NoteClip>(bad)}).ok());
}

TEST_CASE("GR.2 commitClipGroove: notes and their curve points baked where they play, groove cleared (Hz and MIDI)") {
  for (const NoteClipMode mode : {NoteClipMode::Hz, NoteClipMode::Midi}) {
    CAPTURE(static_cast<int>(mode));
    Fixture f;
    std::vector<NoteId> ids;
    const ClipRef c = eighthsClip(f, &ids);
    if (mode == NoteClipMode::Midi) must(f.store, ops::convertClipMode(f.doc(), c, NoteClipMode::Midi));
    // A pitch curve, a pressure curve and a bend out on the off-beat note 1 (written [P/2, P)).
    NoteCurves nc;
    nc.note = ids[1];
    nc.pitch = {{0, 0.0f, 0.0f, {}}, {P / 4, 50.0f, 0.0f, {}}, {P / 2, 100.0f, 0.0f, {}}};
    nc.pressure = {{P / 4, 0.5f, 0.0f, {}}};
    nc.bendOut = NoteBend{P / 4, {}, ids[2]};
    REQUIRE(f.store.dispatch(SetNoteCurves{c, {nc}}).ok());
    must(f.store, ops::setClipGroove(f.doc(), c, swing8()));
    const std::vector<tuning::PitchId> before = [&] {
      std::vector<tuning::PitchId> v;
      for (const NoteId id : ids) v.push_back(noteById(f.clip(f.lead, f.clipB), id).pitch);
      return v;
    }();
    const ops::EditResult e = ops::commitClipGroove(f.doc(), c);
    must(f.store, e);
    CHECK(e->notes.size() == 8);
    const NoteClip& out = f.clip(f.lead, f.clipB);
    CHECK(out.groove == Groove{});
    CHECK(out.mode == mode);
    for (int i = 0; i < 8; ++i) {
      const Note& n = noteById(out, ids[static_cast<size_t>(i)]);
      const Ticks beat = (i / 2) * P;
      CHECK(n.pitch == before[static_cast<size_t>(i)]);  // identities (keys too) untouched
      if (i % 2 == 0) {
        CHECK(n.start == beat);
        CHECK(n.length == 2 * P / 3);  // [k·P, k·P + P/2) → [k·P, k·P + 2P/3)
      } else {
        CHECK(n.start == beat + 2 * P / 3);
        CHECK(n.length == P / 3);
      }
    }
    const NoteCurves* got = findNoteCurves(out, ids[1]);
    REQUIRE(got != nullptr);
    // Written content ticks P/2, 3P/4, P → played 2P/3, 5P/6, P: from the played start 2P/3: 0, P/6, P/3.
    REQUIRE(got->pitch.size() == 3);
    CHECK(got->pitch[0].tick == 0);
    CHECK(got->pitch[1].tick == P / 6);
    CHECK(got->pitch[2].tick == P / 3);
    CHECK(got->pitch[2].value == 100.0f);
    CHECK(got->pressure.at(0).tick == P / 6);
    CHECK(got->bendOut.length == P / 6);  // the last P/4 written = the last P/6 played
    // Without a groove: an empty edit.
    auto none = ops::commitClipGroove(f.doc(), c);
    REQUIRE(none.ok());
    CHECK(none->empty());
  }
}

TEST_CASE("GR.2 addGrooveRegion: snapped to whole periods, trimming per target in phase, delete") {
  Fixture f;
  auto regions = [&]() -> const std::vector<GrooveRegion>& { return f.doc().timeline->grooveRegions; };
  // Snapped: 3.4 periods → 3, 0.2 → 1.
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{0, 34 * P / 10}, swing8(), f.lead}));
  REQUIRE(regions().size() == 1);
  CHECK(regions()[0].range == TickRange{0, 3 * P});
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{10 * P, 10 * P + P / 5}, swing8(), f.lead}));
  CHECK(regions().back().range == TickRange{10 * P, 11 * P});
  // Another target is untouched by an overlapping region.
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{0, 8 * P}, swing8(), {}}));
  CHECK(regions().size() == 3);
  // A 2-beat groove over Lead [P/2, P/2 + 2·(2P)) = [P/2, 9P/2): Lead's [0, 3P) keeps nothing before P/2 (no whole
  // cycle), its [10P, 11P) is untouched.
  Groove two = grooveSwing(grooveDivide(2 * P, 4), 0.25);
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{P / 2, 9 * P / 2}, two, f.lead, false}));
  std::vector<GrooveRegion> lead;
  for (const GrooveRegion& r : regions())
    if (r.target == f.lead) lead.push_back(r);
  REQUIRE(lead.size() == 2);
  CHECK(lead[0].range == TickRange{P / 2, 9 * P / 2});
  CHECK_FALSE(lead[0].warpsAutomation);
  CHECK(lead[1].range == TickRange{10 * P, 11 * P});
  // Split in phase: a 1-beat region [5P, 6P) over the song's [0, 8P) keeps [0, 5P) and [6P, 8P).
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{5 * P, 6 * P}, two, {}}));  // 2-beat: [5P, 7P)
  std::vector<TickRange> song;
  for (const GrooveRegion& r : regions())
    if (r.song()) song.push_back(r.range);
  CHECK(song == std::vector<TickRange>{{0, 5 * P}, {5 * P, 7 * P}, {7 * P, 8 * P}});
  // A cut cycle is dropped: a region starting mid-cycle of the song's [0, 5P) keeps only its whole cycles before.
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{5 * P / 2, 9 * P / 2}, two, {}}));
  song.clear();
  for (const GrooveRegion& r : regions())
    if (r.song()) song.push_back(r.range);
  CHECK(song == std::vector<TickRange>{{0, 2 * P}, {5 * P / 2, 9 * P / 2}, {5 * P, 7 * P}, {7 * P, 8 * P}});
  // Errors.
  CHECK_FALSE(ops::addGrooveRegion(f.doc(), GrooveRegion{{0, P}, Groove{}, {}}).ok());
  CHECK_FALSE(ops::addGrooveRegion(f.doc(), GrooveRegion{{-P, P}, swing8(), {}}).ok());
  CHECK_FALSE(ops::addGrooveRegion(f.doc(), GrooveRegion{{0, P}, swing8(), TrackId{9999}}).ok());
  // Delete.
  must(f.store, ops::deleteGrooveRegion(f.doc(), f.lead, 10 * P));
  CHECK(std::none_of(regions().begin(), regions().end(), [&](const GrooveRegion& r) { return r.range.start == 10 * P; }));
  CHECK_FALSE(ops::deleteGrooveRegion(f.doc(), f.lead, 10 * P).ok());
  // The command refuses what the op would never make.
  CHECK_FALSE(f.store.dispatch(SetGrooveRegions{{GrooveRegion{{0, 3 * P / 2}, swing8(), {}}}}).ok());  // not whole
  CHECK_FALSE(f.store.dispatch(SetGrooveRegions{{GrooveRegion{{0, 2 * P}, swing8(), {}},
                                                 GrooveRegion{{P, 2 * P}, swing8(), {}}}}).ok());  // overlap
}

TEST_CASE("GR.2 removing a track or group drops the regions targeting it (one undo step)") {
  Fixture f;
  REQUIRE(f.store.dispatch(SetGrooveRegions{{GrooveRegion{{0, P}, swing8(), f.kick},
                                             GrooveRegion{{0, P}, swing8(), f.drums},
                                             GrooveRegion{{0, P}, swing8(), f.lead},
                                             GrooveRegion{{0, P}, swing8(), {}}}}).ok());
  must(f.store, ops::deleteTracks(f.doc(), std::vector<TrackId>{f.drums}));  // takes Kick with it
  const std::vector<GrooveRegion>& r = f.doc().timeline->grooveRegions;
  REQUIRE(r.size() == 2);
  CHECK(r[0].song());
  CHECK(r[1].target == f.lead);
  CHECK(f.store.lastChanges().has(kChangeSequence));
  REQUIRE(f.store.undo());
  CHECK(f.doc().timeline->grooveRegions.size() == 4);
}

TEST_CASE("GR.2 files: clip groove and regions round-trip; bad ones are refused") {
  Fixture f;
  Groove g = swing8();
  g.amount = 0.5f;
  must(f.store, ops::setClipGroove(f.doc(), ClipRef{f.lead, f.clipB}, g));
  REQUIRE(f.store.dispatch(SetGrooveRegions{{GrooveRegion{{2 * P, 4 * P}, swing8(), f.kick, false},
                                             GrooveRegion{{0, P}, swing8(), {}}}}).ok());
  auto text = serializeProject(f.doc());
  REQUIRE(text.ok());
  auto back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == f.doc());
  CHECK(back->project->timeline->grooveRegions == f.doc().timeline->grooveRegions);
  CHECK(serializeProject(*back->project).value() == *text);
  // An unknown target, an unnormalised groove: load errors.
  auto bad = [&](const std::string& from, const std::string& to) {
    std::string t = *text;
    const size_t at = t.find(from);
    REQUIRE(at != std::string::npos);
    t.replace(at, from.size(), to);
    CHECK_FALSE(parseProject(t).ok());
  };
  bad("\"target\": " + std::to_string(f.kick.value), "\"target\": 9999");
  bad("\"dst\": " + std::to_string(2 * P / 3), "\"dst\": " + std::to_string(5 * P));
}

TEST_CASE("GR.2 recording: notes overdubbed into a grooved clip store the inverse (land on the written grid)") {
  Fixture f;
  // An empty clip on Bass [0, 1 bar) with the swing.
  NoteClip host = *doctest_fixture::makeClip(f.store.ids(), 0, kTicksPerWhole, {});
  host.groove = swing8();
  const ClipId hostId = host.id;
  REQUIRE(f.store.dispatch(AddClip{f.bass, std::make_shared<const NoteClip>(host)}).ok());
  // Played: on the warped 8ths (k·P, k·P + 2P/3), each until the next warped line; a bend on the first off-beat.
  NoteClip pass = *doctest_fixture::makeClip(f.store.ids(), 0, kTicksPerWhole, {});
  std::vector<Note> ns;
  for (int i = 0; i < 4; ++i) {
    ns.push_back(doctest_fixture::makeNote(f.store.ids(), i * P, 1, 2 * P / 3));
    ns.push_back(doctest_fixture::makeNote(f.store.ids(), i * P + 2 * P / 3, 2, P / 3));
  }
  pass.notes = NoteSeq::fromNotes(ns).value();
  NoteCurves nc;
  nc.note = ns[1].id;
  nc.pitch = {{0, 0.0f, 0.0f, {}}, {P / 6, 20.0f, 0.0f, {}}};
  pass.curves = std::make_shared<const NoteCurveList>(NoteCurveList{nc});
  ops::RecordingCommit rc;
  ops::RecordedTrack rt;
  rt.track = f.bass;
  rt.overdub = true;
  rt.passes.push_back(ClipSlot{pass.id, std::make_shared<const NoteClip>(pass), nullptr});
  rc.tracks.push_back(rt);
  must(f.store, ops::commitRecording(f.doc(), f.store.ids(), rc));
  const NoteClip& out = f.clip(f.bass, hostId);
  REQUIRE(out.notes.size() == 8);
  int i = 0;
  for (const Note& n : out.notes) {
    CHECK(n.start == i * P / 2);  // the written 8ths
    CHECK(n.length == P / 2);
    if (i == 1) {
      const NoteCurves* got = findNoteCurves(out, n.id);
      REQUIRE(got != nullptr);
      CHECK(got->pitch.at(1).tick == P / 4);  // played P/6 after the off-beat = written P/4
    }
    ++i;
  }
}

TEST_CASE("GR.2 recording: record quantize snaps on the written grid, after the groove's inverse (Q?-GR.2-a)") {
  Fixture f;
  NoteClip host = *doctest_fixture::makeClip(f.store.ids(), 0, kTicksPerWhole, {});
  host.groove = swing8();
  const ClipId hostId = host.id;
  REQUIRE(f.store.dispatch(AddClip{f.bass, std::make_shared<const NoteClip>(host)}).ok());
  // Played a little late / early around the warped 8ths (k·P, k·P + 2P/3), unsnapped (the app leaves overdubs so).
  const Ticks late = P / 24;
  NoteClip pass = *doctest_fixture::makeClip(f.store.ids(), 0, kTicksPerWhole, {});
  std::vector<Note> ns;
  for (int i = 0; i < 4; ++i) {
    ns.push_back(doctest_fixture::makeNote(f.store.ids(), i * P + late, 1, P / 3));
    ns.push_back(doctest_fixture::makeNote(f.store.ids(), i * P + 2 * P / 3 - late, 2, P / 3));
  }
  pass.notes = NoteSeq::fromNotes(ns).value();
  ops::RecordingCommit rc;
  ops::RecordedTrack rt;
  rt.track = f.bass;
  rt.overdub = true;
  rt.quantize = P / 2;  // straight 8ths: snapping the PLAYED tick would put the swung off-beat (2P/3) on P/2's
                        // played position and invert it to 3P/8; on the written tick it lands on P/2 and plays swung
  rt.passes.push_back(ClipSlot{pass.id, std::make_shared<const NoteClip>(pass), nullptr});
  rc.tracks.push_back(rt);
  must(f.store, ops::commitRecording(f.doc(), f.store.ids(), rc));
  const NoteClip& out = f.clip(f.bass, hostId);
  REQUIRE(out.notes.size() == 8);
  int i = 0;
  for (const Note& n : out.notes) CHECK(n.start == (i++) * P / 2);
  // A note under no clip (a new one, no groove) is snapped as played.
  NoteClip loose = *doctest_fixture::makeClip(f.store.ids(), 4 * kTicksPerWhole, kTicksPerWhole, {});
  loose.notes = NoteSeq::fromNotes({doctest_fixture::makeNote(f.store.ids(), P / 2 - late, 1, P)}).value();
  ops::RecordingCommit rc2;
  rt.passes = {ClipSlot{loose.id, std::make_shared<const NoteClip>(loose), nullptr}};
  rc2.tracks.push_back(rt);
  must(f.store, ops::commitRecording(f.doc(), f.store.ids(), rc2));
  bool found = false;
  for (const ClipSlot& c : f.track(f.bass).clips)
    if (c.clip && c.id != hostId)
      for (const Note& n : c.clip->notes) {
        CHECK(n.start + c.clip->start - c.clip->contentStart == 4 * kTicksPerWhole + P / 2);
        found = true;
      }
  CHECK(found);
}

TEST_CASE("GR.3 MIDI export: clip grooves applied (option, default on)") {
  Fixture f;
  const ClipRef c = eighthsClip(f);
  must(f.store, ops::setClipGroove(f.doc(), c, swing8()));
  for (const bool on : {true, false}) {
    CAPTURE(on);
    ExportMidiOptions o{MidiExportMode::TwelveEdo, 960};  // a file tick = 231 ticks (kPpq / 960)
    o.clipGrooves = on;
    auto bytes = exportMidi(f.doc(), std::vector<ClipRef>{c}, o);
    REQUIRE(bytes.ok());
    auto file = parseMidiFile(*bytes);
    REQUIRE(file.ok());
    const MidiNotes mn = resolveNotes(*file);
    REQUIRE(mn.notes.size() == 8);
    for (size_t i = 0; i < 8; ++i) {
      const Ticks beat = static_cast<Ticks>(i / 2) * P;
      const Ticks want = i % 2 == 0 ? beat : beat + (on ? 2 * P / 3 : P / 2);
      CHECK(mn.notes[i].tick == want / 231);
      CHECK(mn.notes[i].length == (i % 2 == 0 ? (on ? 2 * P / 3 : P / 2) : (on ? P / 3 : P / 2)) / 231);
    }
  }
}
