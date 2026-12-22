// Edit operations (T3.6): tracks, clips, notes, automation. Each operation is checked on the before/after snapshots
// and as exactly one undoable history entry (edit_test::commit).

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>

#include "edit_helpers.h"
#include "pq/document/serialize.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"

using namespace pq::doc;
using namespace edit_test;
using doctest_fixture::Fixture;
using doctest_fixture::makeClip;
using doctest_fixture::makeNote;
using pq::tuning::PitchId;

namespace {

std::vector<TrackId> childIds(const Track& t) {
  std::vector<TrackId> v;
  for (const TrackPtr& c : t.children) v.push_back(c->id);
  return v;
}
std::vector<TrackId> topIds(const Project& p) {
  std::vector<TrackId> v;
  for (const TrackPtr& c : p.tracks) v.push_back(c->id);
  return v;
}

}  // namespace

// ---- Tracks --------------------------------------------------------------------------------------------------------

TEST_CASE("edit ops: create tracks after the selection, Live-style names") {
  Fixture f;
  auto e = ops::createTrack(f.doc(), f.store.ids(), TrackKind::Midi, f.lead);
  commit(f.store, e);
  REQUIRE(e->tracks.size() == 1);
  CHECK(f.doc().tracks[1]->id == e->tracks[0]);
  CHECK(f.doc().tracks[1]->name == "4 MIDI");  // Lead, Kick, Bass + 1

  auto g = ops::createTrack(f.doc(), f.store.ids(), TrackKind::Midi, f.kick, "Snare");
  commit(f.store, g);
  CHECK(childIds(f.track(f.drums)) == std::vector<TrackId>{f.kick, g->tracks[0]});

  auto r = ops::createTrack(f.doc(), f.store.ids(), TrackKind::Return, f.lead);
  commit(f.store, r);
  REQUIRE(f.doc().returns.size() == 2);
  CHECK(f.doc().returns[1]->name == "B Return");

  auto gr = ops::createTrack(f.doc(), f.store.ids(), TrackKind::Group);
  commit(f.store, gr);
  CHECK(f.doc().tracks.back()->kind == TrackKind::Group);
  CHECK(f.doc().tracks.back()->name == "2 Group");

  CHECK_FALSE(ops::createTrack(f.doc(), f.store.ids(), TrackKind::Master).ok());
  CHECK_FALSE(ops::createTrack(f.doc(), f.store.ids(), TrackKind::Midi, TrackId{9999}).ok());
}

TEST_CASE("edit ops: delete, rename, recolour, (de)activate tracks") {
  Fixture f;
  const TrackId sel[] = {f.kick, f.drums};
  auto d = ops::deleteTracks(f.doc(), sel);
  REQUIRE(d.ok());
  CHECK(d->batch().commands.size() == 1);  // the kick goes with its group
  commit(f.store, d);
  CHECK(topIds(f.doc()) == std::vector<TrackId>{f.lead, f.bass});

  const TrackId m[] = {f.master};
  CHECK_FALSE(ops::deleteTracks(f.doc(), m).ok());

  commit(f.store, ops::renameTrack(f.doc(), f.lead, "Melody"));
  CHECK(f.track(f.lead).name == "Melody");

  const TrackId two[] = {f.lead, f.bass};
  commit(f.store, ops::setTracksColour(f.doc(), two, Colour{0x123456}));
  CHECK(f.track(f.lead).colour == Colour{0x123456});
  CHECK(f.track(f.bass).colour == Colour{0x123456});

  commit(f.store, ops::toggleTracksActive(f.doc(), two));  // both active → deactivate
  CHECK_FALSE(f.track(f.lead).active);
  CHECK_FALSE(f.track(f.bass).active);
  const TrackId one[] = {f.lead};
  commit(f.store, ops::setTracksActive(f.doc(), one, true));
  commit(f.store, ops::toggleTracksActive(f.doc(), two));  // one active → deactivate all
  CHECK_FALSE(f.track(f.lead).active);
  commit(f.store, ops::toggleTracksActive(f.doc(), two));  // none active → activate all
  CHECK(f.track(f.lead).active);
  CHECK(f.track(f.bass).active);
}

TEST_CASE("edit ops: reorder tracks into and out of groups") {
  Fixture f;
  const TrackId sel[] = {f.bass, f.lead};  // any order: they keep tree order
  commit(f.store, ops::moveTracks(f.doc(), sel, f.drums, f.kick));
  CHECK(childIds(f.track(f.drums)) == std::vector<TrackId>{f.lead, f.bass, f.kick});
  CHECK(topIds(f.doc()) == std::vector<TrackId>{f.drums});

  const TrackId k[] = {f.kick};
  commit(f.store, ops::moveTracks(f.doc(), k, TrackId{}, f.drums));
  CHECK(topIds(f.doc()) == std::vector<TrackId>{f.kick, f.drums});

  const TrackId l[] = {f.lead};
  commit(f.store, ops::moveTracks(f.doc(), l, TrackId{}));  // to the end of the top level
  CHECK(topIds(f.doc()) == std::vector<TrackId>{f.kick, f.drums, f.lead});

  const TrackId bad[] = {f.drums};
  auto intoItself = ops::moveTracks(f.doc(), bad, f.drums);
  REQUIRE(intoItself.ok());  // the builder defers the cycle check to MoveTrack
  CHECK_FALSE(f.store.dispatch(intoItself->command).ok());
  const TrackId ret[] = {f.reverb};
  CHECK_FALSE(ops::moveTracks(f.doc(), ret, f.drums).ok());
}

TEST_CASE("edit ops: Ctrl+G groups across parents (nested), ungroup restores") {
  Fixture f;
  const TrackId sel[] = {f.bass, f.kick, f.drums};  // kick is inside the selected drums: it stays there
  auto g = ops::groupTracks(f.doc(), f.store.ids(), sel);
  commit(f.store, g);
  const TrackId gid = g->tracks[0];
  CHECK(topIds(f.doc()) == std::vector<TrackId>{f.lead, gid});
  CHECK(childIds(f.track(gid)) == std::vector<TrackId>{f.drums, f.bass});
  CHECK(childIds(f.track(f.drums)) == std::vector<TrackId>{f.kick});

  // Nested: group the kick (depth 3) with the lead (top level).
  const TrackId sel2[] = {f.kick, f.lead};
  auto g2 = ops::groupTracks(f.doc(), f.store.ids(), sel2, "Mix");
  commit(f.store, g2);
  CHECK(f.track(g2->tracks[0]).name == "Mix");
  CHECK(childIds(f.track(g2->tracks[0])) == std::vector<TrackId>{f.lead, f.kick});
  CHECK(f.track(f.drums).children.empty());

  const TrackId ug[] = {g2->tracks[0], gid};
  auto u = ops::ungroupTracks(f.doc(), ug);
  commit(f.store, u);
  CHECK(topIds(f.doc()) == std::vector<TrackId>{f.lead, f.kick, f.drums, f.bass});
  // AU.2: the groups' sum → mixer wires went with them, so the project saves and loads again.
  if (f.doc().wires)
    for (const Wire& w : *f.doc().wires) {
      CHECK_FALSE((w.toMixer() && (w.mixer == gid || w.mixer == g2->tracks[0])));
      CHECK_FALSE((w.fromNoteSource() && (w.noteSource == gid || w.noteSource == g2->tracks[0])));
    }
  pq::Result<std::string> text = serializeProject(f.doc(), f.store.view());
  REQUIRE(text.ok());
  CHECK(parseProject(*text).ok());
  const TrackId notGroup[] = {f.lead};
  CHECK_FALSE(ops::ungroupTracks(f.doc(), notGroup).ok());
}

TEST_CASE("edit ops: fold is view state, outside history") {
  Fixture f;
  const size_t h = f.store.history().cursor();
  ops::setFolded(f.store.view(), f.drums, true);
  CHECK(f.store.view().tracks.at(f.drums).folded);
  CHECK_FALSE(ops::toggleFolded(f.store.view(), f.drums));
  CHECK(f.store.history().cursor() == h);
}

// ---- Clips ---------------------------------------------------------------------------------------------------------

TEST_CASE("edit ops: insert empty clip (Ctrl+Shift+M) overwrites the range") {
  Fixture f;
  const auto before = played(f.track(f.lead));
  auto e = ops::insertEmptyClip(f.doc(), f.store.ids(), f.lead, kBar, 2 * kBar, "New");
  commit(f.store, e);
  const Track& t = f.track(f.lead);
  REQUIRE(t.clips.size() == 4);  // A [0,1) · New [1,2) · A' [2,4) · B
  const NoteClip& n = f.clip(f.lead, e->clips[0].clip);
  CHECK(n.start == kBar);
  CHECK(n.length == kBar);
  CHECK(n.notes.empty());
  CHECK(n.loop == ClipLoop{true, 0, kBar});
  // Everything A played outside [1, 2) bars still plays at the same time (notes cut by the new clip edge).
  std::vector<Occ> expect;
  for (Occ o : before) {
    if (o.start >= kBar && o.start < 2 * kBar) continue;
    if (o.start < kBar) o.length = std::min(o.length, kBar - o.start);
    expect.push_back(o);
  }
  CHECK(played(t) == expect);
  CHECK(idsUnique(f.doc()));
  CHECK_FALSE(ops::insertEmptyClip(f.doc(), f.store.ids(), f.drums, 0, kBar).ok());  // not a MIDI track
}

TEST_CASE("edit ops: move and copy clips across tracks") {
  Fixture f;
  const auto leadBefore = played(f.track(f.lead));
  const ops::ClipMove mv[] = {{{f.lead, f.clipB}, f.bass, 2 * kBar}};
  commit(f.store, ops::moveClips(f.doc(), f.store.ids(), mv));
  CHECK(findClipIndex(f.track(f.lead), f.clipB) < 0);
  const NoteClip& b = f.clip(f.bass, f.clipB);
  CHECK(b.start == 2 * kBar);
  CHECK(b.notes.size() == 3);

  // Alt-drag copy back onto the lead over clip A's second half: A is trimmed, the copy has fresh ids.
  const ops::ClipMove cp[] = {{{f.bass, f.clipB}, f.lead, 3 * kBar}};
  auto c = ops::moveClips(f.doc(), f.store.ids(), cp, {.copy = true});
  commit(f.store, c);
  CHECK(f.clip(f.bass, f.clipB).start == 2 * kBar);  // original stays
  const NoteClip& copy = f.clip(f.lead, c->clips[0].clip);
  CHECK(copy.id != f.clipB);
  CHECK(copy.start == 3 * kBar);
  CHECK(f.clip(f.lead, f.clipA).length == 3 * kBar);
  CHECK(idsUnique(f.doc()));
  std::vector<Occ> expect;
  for (Occ o : leadBefore) {
    if (o.start >= 3 * kBar) continue;  // A's last bar is overwritten, B moved away
    o.length = std::min(o.length, 3 * kBar - o.start);
    expect.push_back(o);
  }
  for (Occ o : played(f.track(f.bass))) {
    o.start += kBar;
    expect.push_back(o);
  }
  CHECK(played(f.track(f.lead)) == sorted(expect));
}

TEST_CASE("edit ops: moving clips with automation following (lock envelopes off) is exact") {
  Fixture f;
  const AutomationLane before = laneOf(f.doc(), f.lead, f.leadVolLane);
  const ClipRef a[] = {{f.lead, f.clipA}};
  commit(f.store, ops::moveClipsBy(f.doc(), f.store.ids(), a, kBar / 2, {.moveAutomation = true}));
  CHECK(f.clip(f.lead, f.clipA).start == kBar / 2);
  const AutomationLane& after = laneOf(f.doc(), f.lead, f.leadVolLane);
  // Clip A spans [0, 4 bars): the envelope over it moves by half a bar; before it holds the old value at 0.
  for (Ticks t = -kBar; t < 6 * kBar; t += 997) {
    const double want = t < kBar / 2 ? automationValueAt(before.points, 0)
                                     : automationValueAt(before.points, t - kBar / 2);
    CHECK(automationValueAt(after.points, t) == doctest::Approx(want).epsilon(1e-5));
  }
  CHECK(idsUnique(f.doc()));
}

TEST_CASE("edit ops (LK.1): automation follows adjacent clips moved together, clips of several tracks, Ctrl+D copies, "
          "and a pasted clip's range (copyTrackAutomation)") {
  Fixture f;
  const AutomationLane before = laneOf(f.doc(), f.lead, f.leadVolLane);
  auto vol = [&](Ticks t) { return automationValueAt(laneOf(f.doc(), f.lead, f.leadVolLane).points, t); };
  auto was = [&](Ticks t) { return automationValueAt(before.points, t); };
  // Two adjacent clips (A split at bar 2) moved half a bar together: one envelope shift, no seam.
  const ClipRef a[] = {{f.lead, f.clipA}};
  const Ticks cut[] = {2 * kBar};
  commit(f.store, ops::splitClips(f.doc(), f.store.ids(), a, cut));
  std::vector<ClipRef> halves;
  for (const ClipSlot& c : f.track(f.lead).clips)
    if (c.start() < 4 * kBar) halves.push_back({f.lead, c.id});
  REQUIRE(halves.size() == 2);
  commit(f.store, ops::moveClipsBy(f.doc(), f.store.ids(), halves, kBar / 2, {.moveAutomation = true}));
  for (Ticks t = 0; t < 6 * kBar; t += 991)
    CHECK(vol(t) == doctest::Approx(t < kBar / 2 ? was(0) : was(t - kBar / 2)).epsilon(1e-5));
  REQUIRE(f.store.undo());
  REQUIRE(f.store.undo());

  // Clips of two tracks: each track's lanes follow its own clip.
  AutomationLane kl;
  kl.id = f.store.ids().lane();
  kl.param = ParamRef::track(ParamKind::TrackVolume, f.kick);
  kl.points = {{0, -3.0f, 0.0f, f.store.ids().breakpoint()}, {kBar / 2, 3.0f, 0.0f, f.store.ids().breakpoint()}};
  REQUIRE(f.store.dispatch(AddAutomationLane{f.kick, std::make_shared<const AutomationLane>(kl)}).ok());
  const ClipRef two[] = {{f.lead, f.clipA}, {f.kick, f.clipK}};
  commit(f.store, ops::moveClipsBy(f.doc(), f.store.ids(), two, kBar, {.moveAutomation = true}));
  CHECK(vol(kBar + kBar / 3) == doctest::Approx(was(kBar / 3)).epsilon(1e-5));
  const AutomationLane& kafter = laneOf(f.doc(), f.kick, kl.id);
  CHECK(automationValueAt(kafter.points, kBar + kBar / 2) == doctest::Approx(3.0));
  CHECK(automationValueAt(kafter.points, kBar + kBar / 4) == doctest::Approx(automationValueAt(kl.points, kBar / 4)));
  REQUIRE(f.store.undo());

  // Ctrl+D: the copy of A [4, 8) bars carries A's envelope; locked (no automation), the lane is untouched.
  commit(f.store, ops::duplicateClips(f.doc(), f.store.ids(), a, false));
  CHECK(laneOf(f.doc(), f.lead, f.leadVolLane).points == before.points);
  REQUIRE(f.store.undo());
  commit(f.store, ops::duplicateClips(f.doc(), f.store.ids(), a, true));
  for (Ticks t = 0; t < 8 * kBar; t += 997) CHECK(vol(t) == doctest::Approx(t < 4 * kBar ? was(t) : was(t - 4 * kBar)).epsilon(1e-5));
  REQUIRE(f.store.undo());

  // A paste onto the track it was copied from: its source range's envelope at the new place.
  const ops::AutomationCopy cp[] = {{0, 5 * kBar, 2 * kBar}};
  commit(f.store, ops::copyTrackAutomation(f.doc(), f.store.ids(), f.lead, cp));
  CHECK(vol(5 * kBar + kBar / 2) == doctest::Approx(was(kBar / 2)).epsilon(1e-5));
  CHECK(vol(kBar / 2) == doctest::Approx(was(kBar / 2)).epsilon(1e-5));  // the source stays
  CHECK(idsUnique(f.doc()));
}

TEST_CASE("edit ops: resize clip edges keeps notes at their absolute time") {
  Fixture f;
  const auto before = played(f.track(f.lead));
  const ClipRef a[] = {{f.lead, f.clipA}};
  commit(f.store, ops::resizeClips(f.doc(), f.store.ids(), a, ops::ClipEdge::Start, kBar));
  const NoteClip& c = f.clip(f.lead, f.clipA);
  CHECK(c.start == kBar);
  CHECK(c.length == 3 * kBar);
  CHECK(c.contentStart == kBar);
  std::vector<Occ> expect;
  for (const Occ& o : before)
    if (o.start >= kBar) expect.push_back(o);
  CHECK(played(f.track(f.lead)) == expect);

  // Growing it back restores the original playback (notes were kept, hidden).
  commit(f.store, ops::resizeClips(f.doc(), f.store.ids(), a, ops::ClipEdge::Start, -kBar));
  CHECK(played(f.track(f.lead)) == before);

  // Growing the end over clip B trims B; shrinking past the start clamps to one tick.
  commit(f.store, ops::resizeClips(f.doc(), f.store.ids(), a, ops::ClipEdge::End, 4 * kBar + kBar / 2));
  CHECK(clipEnd(f.clip(f.lead, f.clipA)) == 8 * kBar + kBar / 2);
  CHECK(f.clip(f.lead, f.clipB).start == 8 * kBar + kBar / 2);
  commit(f.store, ops::resizeClips(f.doc(), f.store.ids(), a, ops::ClipEdge::End, -100 * kBar));
  CHECK(f.clip(f.lead, f.clipA).length == 1);
}

TEST_CASE("edit ops: resizing a looped clip's left edge unrolls the loop backwards") {
  Fixture f;
  const ClipRef b{f.lead, f.clipB};
  // B: 8 bars, length 4 bars, loop over its first beat... start marker inside the loop.
  Batch setup{"setup", {SetClipBounds{b, 8 * kBar, 4 * kBar, pq::kPpq / 2},
                        SetClipLoop{b, ClipLoop{true, 0, pq::kPpq * 2}}}};
  REQUIRE(f.store.dispatch(setup).ok());
  const auto before = played(f.track(f.lead));
  const ClipRef sel[] = {b};
  commit(f.store, ops::resizeClips(f.doc(), f.store.ids(), sel, ops::ClipEdge::Start, -3 * pq::kPpq));
  // The part that played before plays the same; the new part plays the loop's content leading into it.
  const auto after = played(f.track(f.lead));
  std::vector<Occ> tail;
  for (const Occ& o : after)
    if (o.start >= 8 * kBar) tail.push_back(o);
  std::vector<Occ> beforeB;
  for (const Occ& o : before)
    if (o.start >= 8 * kBar) beforeB.push_back(o);
  CHECK(tail == beforeB);
  const NoteClip& c = f.clip(f.lead, f.clipB);
  CHECK(c.contentStart >= 0);
  CHECK(c.contentStart < pq::kPpq * 2);
}

TEST_CASE("edit ops: split (Ctrl+E) keeps absolute time and identity, plain and looped") {
  Fixture f;
  // Make B looped (loop = its first two beats, played four times over 2 bars).
  const ClipRef b{f.lead, f.clipB};
  Batch setup{"setup", {SetClipBounds{b, 8 * kBar, 2 * kBar, 0}, SetClipLoop{b, ClipLoop{true, 0, 2 * pq::kPpq}}}};
  REQUIRE(f.store.dispatch(setup).ok());
  const auto before = played(f.track(f.lead));
  const std::vector<uint32_t> idsBefore = allNoteIds(f.doc());

  const ClipRef sel[] = {{f.lead, f.clipA}, b};
  const Ticks cuts[] = {kBar + kBar / 3, 3 * kBar, 8 * kBar + 5 * pq::kPpq / 2};
  auto e = ops::splitClips(f.doc(), f.store.ids(), sel, cuts);
  commit(f.store, e);
  CHECK(f.track(f.lead).clips.size() == 5);
  CHECK(e->clips.size() == 5);
  // The plain clip's pieces split its notes (same ids, cut where the piece ends); the looped clip's right piece
  // plays the same occurrences from a copy.
  std::vector<Occ> expect;
  for (Occ o : before) {
    for (Ticks c : cuts)
      if (o.start < c && o.start + o.length > c) o.length = c - o.start;
    expect.push_back(o);
  }
  CHECK(played(f.track(f.lead)) == sorted(expect));
  const std::vector<uint32_t> idsAfter = allNoteIds(f.doc());
  CHECK(std::includes(idsAfter.begin(), idsAfter.end(), idsBefore.begin(), idsBefore.end()));
  CHECK(idsAfter.size() == idsBefore.size() + 3);  // B's three notes copied once
  CHECK(idsUnique(f.doc()));
  // Cuts outside every clip change nothing.
  const Ticks none[] = {100 * kBar};
  auto n = ops::splitClips(f.doc(), f.store.ids(), sel, none);
  REQUIRE(n.ok());
  CHECK(n->empty());
}

TEST_CASE("edit ops: duplicate clips (Ctrl+D) after the selection span") {
  Fixture f;
  const ClipRef sel[] = {{f.lead, f.clipB}, {f.kick, f.clipK}};  // span [0, 9 bars)
  auto e = ops::duplicateClips(f.doc(), f.store.ids(), sel);
  commit(f.store, e);
  REQUIRE(e->clips.size() == 2);
  const NoteClip& b2 = f.clip(f.lead, e->clips[0].clip);
  const NoteClip& k2 = f.clip(f.kick, e->clips[1].clip);
  CHECK(b2.start == 17 * kBar);
  CHECK(k2.start == 9 * kBar);
  CHECK(b2.notes.size() == 3);
  CHECK(k2.notes.size() == 4);
  CHECK(idsUnique(f.doc()));
}

TEST_CASE("edit ops: consolidate (Ctrl+J) unrolls loops, keeps absolute time and identity") {
  Fixture f;
  const ClipRef b{f.lead, f.clipB};
  // B looped over its first beat for 1 bar: its first note plays 4 times.
  REQUIRE(f.store.dispatch(SetClipLoop{b, ClipLoop{true, 0, pq::kPpq}}).ok());
  const auto before = played(f.track(f.lead));
  const ClipRef sel[] = {{f.lead, f.clipA}, b};
  auto e = ops::consolidateClips(f.doc(), f.store.ids(), sel);
  commit(f.store, e);
  const Track& t = f.track(f.lead);
  REQUIRE(t.clips.size() == 1);
  const NoteClip& c = *t.clips[0].clip;
  CHECK(c.start == 0);
  CHECK(c.length == 9 * kBar);
  CHECK(played(t) == before);
  // A's playing notes keep their ids; B's first note keeps its id once and has 3 fresh copies.
  CHECK(c.notes.findById(f.notesA[0].id));
  CHECK(c.notes.size() == 64 + 4);
  CHECK(idsUnique(f.doc()));
}

TEST_CASE("edit ops: consolidate deactivated clips and refuse mixed tunings") {
  Fixture f;
  const ClipRef b{f.lead, f.clipB};
  REQUIRE(f.store.dispatch(SetClipActive{b, false}).ok());
  const auto before = played(f.track(f.lead));
  const ClipRef sel[] = {{f.lead, f.clipA}, b};
  commit(f.store, ops::consolidateClips(f.doc(), f.store.ids(), sel));
  CHECK(played(f.track(f.lead)) == before);  // B's notes come in disabled
  CHECK(f.track(f.lead).clips[0].clip->active);

  REQUIRE(f.store.undo());
  REQUIRE(f.store.dispatch(SetClipTuning{b, TuningAssignment::mainTuning(f.tMos)}).ok());
  CHECK_FALSE(ops::consolidateClips(f.doc(), f.store.ids(), sel).ok());
}

TEST_CASE("edit ops: delete clips, loop selection (Ctrl+L)") {
  Fixture f;
  const ClipRef sel[] = {{f.lead, f.clipA}, {f.lead, f.clipA}};
  commit(f.store, ops::deleteClips(f.doc(), sel));
  CHECK(f.track(f.lead).clips.size() == 1);

  commit(f.store, ops::loopClipToSelection(f.doc(), {f.lead, f.clipB}, pq::kPpq, 3 * pq::kPpq));
  CHECK(f.clip(f.lead, f.clipB).loop == ClipLoop{true, pq::kPpq, 3 * pq::kPpq});
  CHECK(f.clip(f.lead, f.clipB).contentStart == 0);  // the loop was off: the start marker stays
  commit(f.store, ops::loopArrangementToSelection(f.doc(), 2 * kBar, 6 * kBar));
  CHECK(f.doc().loop == LoopRegion{2 * kBar, 6 * kBar, true});
  CHECK_FALSE(ops::loopArrangementToSelection(f.doc(), 6 * kBar, 2 * kBar).ok());
}

// bug-loop-offset: a looped clip's start marker on the loop start moves with the loop start (one undo step); one the
// user parted from it, or a loop switched on / off, leaves the start marker alone.
TEST_CASE("edit ops: setClipLoop moves a start marker that sits on the loop start") {
  Fixture f;
  const ClipRef b{f.lead, f.clipB};
  const Ticks s16 = pq::kPpq / 4;
  commit(f.store, ops::setClipLoop(f.doc(), b, ClipLoop{true, 0, kBar}));  // switched on: the marker stays
  REQUIRE(f.clip(f.lead, f.clipB).contentStart == 0);
  const size_t h = f.store.history().cursor();
  commit(f.store, ops::setClipLoop(f.doc(), b, ClipLoop{true, s16, kBar + s16}));  // the whole brace a 16th later
  CHECK(f.clip(f.lead, f.clipB).loop == ClipLoop{true, s16, kBar + s16});
  CHECK(f.clip(f.lead, f.clipB).contentStart == s16);
  CHECK(f.clip(f.lead, f.clipB).start == 8 * kBar);
  CHECK(f.store.history().cursor() == h + 1);
  REQUIRE(f.store.undo());
  CHECK(f.clip(f.lead, f.clipB).contentStart == 0);
  CHECK(f.clip(f.lead, f.clipB).loop == ClipLoop{true, 0, kBar});
  commit(f.store, ops::setClipLoop(f.doc(), b, ClipLoop{true, 0, 2 * kBar}));  // only the end: the marker stays
  CHECK(f.clip(f.lead, f.clipB).contentStart == 0);

  // Parted (the start marker a beat in): the brace moves alone.
  REQUIRE(f.store.dispatch(SetClipBounds{b, 8 * kBar, kBar, pq::kPpq}).ok());
  commit(f.store, ops::setClipLoop(f.doc(), b, ClipLoop{true, s16, 2 * kBar}));
  CHECK(f.clip(f.lead, f.clipB).contentStart == pq::kPpq);
  // Switched off, then moved: the marker stays.
  REQUIRE(f.store.dispatch(SetClipBounds{b, 8 * kBar, kBar, s16}).ok());
  commit(f.store, ops::setClipLoop(f.doc(), b, ClipLoop{false, s16, 2 * kBar}));
  commit(f.store, ops::setClipLoop(f.doc(), b, ClipLoop{false, 2 * s16, 2 * kBar}));
  CHECK(f.clip(f.lead, f.clipB).contentStart == s16);
  CHECK_FALSE(ops::setClipLoop(f.doc(), b, ClipLoop{true, kBar, kBar}).ok());
}

// ---- Notes ---------------------------------------------------------------------------------------------------------

TEST_CASE("edit ops: add, delete, move, resize, duplicate notes") {
  Fixture f;
  const ClipRef b{f.lead, f.clipB};
  Note n;
  n.start = 3 * pq::kPpq;
  n.length = pq::kPpq;
  n.pitch = PitchId::fromDegree(7);
  auto a = ops::addNotes(f.doc(), f.store.ids(), b, std::span<const Note>(&n, 1));
  commit(f.store, a);
  REQUIRE(a->notes.size() == 1);
  CHECK(f.clip(f.lead, f.clipB).notes.size() == 4);

  auto m = ops::moveNotes(f.doc(), b, a->notes, -pq::kPpq / 2, 1);
  commit(f.store, m);
  const Note* moved = f.clip(f.lead, f.clipB).notes.find(m->notes[0]);
  REQUIRE(moved);
  CHECK(moved->start == 3 * pq::kPpq - pq::kPpq / 2);
  CHECK(moved->pitch == PitchId::fromDegree(8));  // one 31-EDO step

  auto r = ops::resizeNotes(f.doc(), b, m->notes, ops::NoteEdge::Start, pq::kPpq / 4);
  commit(f.store, r);
  const Note* rs = f.clip(f.lead, f.clipB).notes.find(r->notes[0]);
  REQUIRE(rs);
  CHECK(rs->start == 3 * pq::kPpq - pq::kPpq / 4);
  CHECK(rs->length == pq::kPpq * 3 / 4);
  auto r2 = ops::resizeNotes(f.doc(), b, r->notes, ops::NoteEdge::End, -10 * pq::kPpq);
  commit(f.store, r2);
  CHECK(f.clip(f.lead, f.clipB).notes.find(r2->notes[0])->length == 1);

  auto d = ops::duplicateNotes(f.doc(), f.store.ids(), b, r2->notes);
  commit(f.store, d);
  CHECK(f.clip(f.lead, f.clipB).notes.size() == 5);
  CHECK(d->notes[0].start == r2->notes[0].start + 1);  // offset = the selection's span (1 tick)

  commit(f.store, ops::deleteNotes(f.doc(), b, d->notes));
  CHECK(f.clip(f.lead, f.clipB).notes.size() == 4);
  const NoteKey missing{0, NoteId{99999}};
  CHECK_FALSE(ops::deleteNotes(f.doc(), b, std::span<const NoteKey>(&missing, 1)).ok());
}

TEST_CASE("edit ops: velocity and chance edits are clamped") {
  Fixture f;
  const ClipRef a{f.lead, f.clipA};
  const NoteKey keys[] = {f.keyA(0), f.keyA(1)};
  commit(f.store, ops::setNotesProperty(f.doc(), a, keys, NoteProperty::Velocity, 200.0f));
  CHECK(f.clip(f.lead, f.clipA).notes.find(keys[0])->velocity == 127.0f);
  commit(f.store, ops::offsetNotesProperty(f.doc(), a, keys, NoteProperty::Velocity, -500.0f));
  CHECK(f.clip(f.lead, f.clipA).notes.find(keys[1])->velocity == 1.0f);
  commit(f.store, ops::setNotesProperty(f.doc(), a, keys, NoteProperty::Chance, 0.25f));
  CHECK(f.clip(f.lead, f.clipA).notes.find(keys[0])->chance == 0.25f);
  commit(f.store, ops::offsetNotesProperty(f.doc(), a, keys, NoteProperty::Chance, 2.0f));
  CHECK(f.clip(f.lead, f.clipA).notes.find(keys[0])->chance == 1.0f);
  commit(f.store, ops::setNotesProperty(f.doc(), a, keys, NoteProperty::Enabled, 0.0f));
  CHECK_FALSE(f.clip(f.lead, f.clipA).notes.find(keys[0])->enabled());
  auto same = ops::setNotesProperty(f.doc(), a, keys, NoteProperty::Enabled, 0.0f);
  REQUIRE(same.ok());
  CHECK(same->empty());
}

TEST_CASE("edit ops: quantize (Ctrl+U) to straight and tuplet grids, amount, all notes") {
  Fixture f;
  const ClipRef b{f.lead, f.clipB};
  Note n[3];
  const Ticks s16 = pq::kPpq / 4, t7 = pq::kPpq / 7;  // a 1/16 cell, a 7-tuplet 1/16 cell
  const Ticks starts[] = {s16 / 7, pq::kPpq + 3 * t7 / 4, 2 * pq::kPpq - 50};
  for (int i = 0; i < 3; ++i) {
    n[i].start = starts[i];
    n[i].length = s16 / 2;
  }
  auto a = ops::addNotes(f.doc(), f.store.ids(), b, n);
  commit(f.store, a);
  const pq::TimeSigMap sigs;
  const pq::Grid g16(pq::GridSpec{pq::GridMode::Fixed, 0, 4, 1, true, false}, sigs, 0.0);
  auto q = ops::quantizeNotes(f.doc(), b, a->notes, g16);
  commit(f.store, q);
  const NoteSeq& seq = f.clip(f.lead, f.clipB).notes;
  CHECK(seq.find(q->notes[0])->start == 0);
  CHECK(seq.find(q->notes[1])->start == pq::kPpq);  // 0.43 cells past a line
  CHECK(seq.find(q->notes[2])->start == 2 * pq::kPpq);
  for (const NoteKey& k : q->notes) CHECK(seq.find(k)->length == s16 / 2);

  REQUIRE(f.store.undo());
  // 7-tuplet 1/16 at 50 %: each start moves half way to the nearest of 7 lines per quarter (exact ticks).
  const pq::Grid g7(pq::GridSpec{pq::GridMode::Fixed, 0, 4, 7, true, false}, sigs, 0.0);
  auto q7 = ops::quantizeNotes(f.doc(), b, a->notes, g7, 0, 50);
  commit(f.store, q7);
  const NoteSeq& s7 = f.clip(f.lead, f.clipB).notes;
  CHECK(s7.find(q7->notes[0])->start == starts[0] + (0 - starts[0]) / 2);
  CHECK(s7.find(q7->notes[1])->start == starts[1] + (pq::kPpq + t7 - starts[1]) / 2);  // 3/4 of a cell: to the next

  // Empty selection = every note of the clip.
  REQUIRE(f.store.undo());
  auto all = ops::quantizeNotes(f.doc(), b, {}, g16, 0, 100, pq::QuantizeMode::StartEnd);
  commit(f.store, all);
  for (const Note& x : f.clip(f.lead, f.clipB).notes) {
    CHECK(x.start % (pq::kPpq / 4) == 0);
    CHECK((x.start + x.length) % (pq::kPpq / 4) == 0);
  }
}

// ---- BR.AK: Legato, ×2 / ÷2, Arpeggiate ------------------------------------------------------------------------------

namespace {
std::vector<const Note*> notesFrom(const NoteClip& c, pq::Ticks from) {
  std::vector<const Note*> v;
  for (const Note& n : c.notes)
    if (n.start >= from) v.push_back(&n);
  return v;
}
}  // namespace

TEST_CASE("edit ops: legato (BR.AK) — each note to the next later start, chords together, the last kept") {
  Fixture f;
  const ClipRef b{f.lead, f.clipB};  // degrees 0, 2, 4 at 0, kPpq, 2·kPpq, each kPpq/2
  const Note chord[] = {makeNote(f.store.ids(), 3 * pq::kPpq, 1, 100), makeNote(f.store.ids(), 3 * pq::kPpq, 3, 50)};
  commit(f.store, ops::addNotes(f.doc(), f.store.ids(), b, chord));
  commit(f.store, ops::legatoNotes(f.doc(), b, {}));  // the whole clip
  std::vector<pq::Ticks> lengths;
  for (const Note& n : f.clip(f.lead, f.clipB).notes) lengths.push_back(n.length);
  CHECK(lengths == std::vector<pq::Ticks>{pq::kPpq, pq::kPpq, pq::kPpq, 100, 50});
  // A selection: only its own notes count (the first ends at the second selected one).
  REQUIRE(f.store.undo());
  std::vector<NoteKey> sel;
  for (const Note& n : f.clip(f.lead, f.clipB).notes)
    if (n.start == 0 || n.start == 2 * pq::kPpq) sel.push_back(keyOf(n));
  auto l = ops::legatoNotes(f.doc(), b, sel);
  commit(f.store, l);
  CHECK(f.clip(f.lead, f.clipB).notes.begin()->length == 2 * pq::kPpq);
  CHECK(l->notes.size() == 2);
}

TEST_CASE("edit ops: ×2 / ÷2 (BR.AK) — from the earliest start, curves and loop scaled, ×2 then ÷2 exact") {
  Fixture f;
  const ClipRef b{f.lead, f.clipB};
  const NoteClip& c0 = f.clip(f.lead, f.clipB);
  std::vector<Note> notes0(c0.notes.begin(), c0.notes.end());
  // A drawn curve and a bend on the second note, a vibrato on the third.
  NoteCurves nc;
  nc.note = notes0[1].id;
  nc.pitch = {Breakpoint{0, 0.0f}, Breakpoint{pq::kPpq / 8 + 1, 50.0f}};
  nc.bendOut.length = pq::kPpq / 6;
  nc.bendOut.other = notes0[2].id;
  NoteCurves vib;
  vib.note = notes0[2].id;
  vib.vibrato.depthCents = 20.0f;
  vib.vibrato.rate = 4.0f;
  vib.vibrato.unit = NoteVibrato::RateUnit::Beats;
  vib.vibrato.onset = pq::kPpq / 10;
  vib.vibrato.fadeIn = 7;
  REQUIRE(f.store.dispatch(SetNoteCurves{b, {nc, vib}}).ok());
  const NoteClip before = f.clip(f.lead, f.clipB);

  commit(f.store, ops::scaleNotesTime(f.doc(), b, {}, 2, 1));
  const NoteClip& x2 = f.clip(f.lead, f.clipB);
  std::vector<pq::Ticks> starts, lengths;
  for (const Note& n : x2.notes) {
    starts.push_back(n.start);
    lengths.push_back(n.length);
  }
  CHECK(starts == std::vector<pq::Ticks>{0, 2 * pq::kPpq, 4 * pq::kPpq});
  CHECK(lengths == std::vector<pq::Ticks>{pq::kPpq, pq::kPpq, pq::kPpq});
  CHECK(x2.loop.end == 2 * before.loop.end);
  const NoteCurves* c1 = findNoteCurves(x2, notes0[1].id);
  REQUIRE(c1);
  CHECK(c1->pitch[1].tick == pq::kPpq / 4 + 2);
  CHECK(c1->bendOut.length == pq::kPpq / 3);
  const NoteCurves* c2 = findNoteCurves(x2, notes0[2].id);
  REQUIRE(c2);
  CHECK(c2->vibrato.onset == pq::kPpq / 5);
  CHECK(c2->vibrato.fadeIn == 14);
  CHECK(c2->vibrato.rate == doctest::Approx(2.0f));

  commit(f.store, ops::scaleNotesTime(f.doc(), b, {}, 1, 2));
  const NoteClip& back = f.clip(f.lead, f.clipB);
  CHECK(std::equal(back.notes.begin(), back.notes.end(), before.notes.begin(), before.notes.end()));
  CHECK(*back.curves == *before.curves);
  CHECK(back.loop == before.loop);

  // A selection scales from its own earliest start, and leaves the loop alone.
  const NoteKey two[] = {keyOf(notes0[1]), keyOf(notes0[2])};
  auto s = ops::scaleNotesTime(f.doc(), b, two, 2, 1);
  commit(f.store, s);
  starts.clear();
  for (const Note& n : f.clip(f.lead, f.clipB).notes) starts.push_back(n.start);
  CHECK(starts == std::vector<pq::Ticks>{0, pq::kPpq, 3 * pq::kPpq});
  CHECK(f.clip(f.lead, f.clipB).loop == before.loop);
  CHECK_FALSE(ops::scaleNotesTime(f.doc(), b, {}, 0, 1).ok());
}

TEST_CASE("edit ops: arpeggiate (BR.AK) — a chord becomes one cycling voice at /5 per beat, Down, the grid") {
  Fixture f;
  const ClipRef b{f.lead, f.clipB};
  const pq::Ticks at = 3 * pq::kPpq;
  const Note chord[] = {makeNote(f.store.ids(), at, 7, pq::kPpq), makeNote(f.store.ids(), at, 3, pq::kPpq),
                        makeNote(f.store.ids(), at, 5, pq::kPpq)};
  commit(f.store, ops::addNotes(f.doc(), f.store.ids(), b, chord));
  auto degreesFrom = [&](pq::Ticks from) {
    std::vector<int32_t> d;
    for (const Note* n : notesFrom(f.clip(f.lead, f.clipB), from)) d.push_back(n->pitch.degree());
    return d;
  };

  auto a = ops::arpeggiateNotes(f.doc(), f.store.ids(), b, {}, ops::ArpStep{pq::kPpq / 5});
  commit(f.store, a);
  const std::vector<const Note*> run = notesFrom(f.clip(f.lead, f.clipB), at);
  REQUIRE(run.size() == 5);
  for (size_t i = 0; i < run.size(); ++i) {
    CHECK(run[i]->start == at + static_cast<pq::Ticks>(i) * (pq::kPpq / 5));
    CHECK(run[i]->length == pq::kPpq / 5);
  }
  CHECK(degreesFrom(at) == std::vector<int32_t>{3, 5, 7, 3, 5});  // Up, cycling
  CHECK(f.clip(f.lead, f.clipB).notes.size() == 3 + 5);          // the single notes are untouched
  CHECK(a->notes.size() == 3 + 5);

  REQUIRE(f.store.undo());
  commit(f.store, ops::arpeggiateNotes(f.doc(), f.store.ids(), b, {}, ops::ArpStep{pq::kPpq / 5}, ops::ArpOrder::Down));
  CHECK(degreesFrom(at) == std::vector<int32_t>{7, 5, 3, 7, 5});

  // Fewer slots than notes: the notes left without one go.
  REQUIRE(f.store.undo());
  commit(f.store, ops::arpeggiateNotes(f.doc(), f.store.ids(), b, {}, ops::ArpStep{pq::kPpq / 2}));
  CHECK(degreesFrom(at) == std::vector<int32_t>{3, 5});

  // The grid (1/16): its lines inside the chord's span.
  REQUIRE(f.store.undo());
  const pq::TimeSigMap sigs;
  const pq::Grid g16(pq::GridSpec{pq::GridMode::Fixed, 0, 4, 1, true, false}, sigs, 0.0);
  commit(f.store, ops::arpeggiateNotes(f.doc(), f.store.ids(), b, {}, ops::ArpStep{0, &g16}));
  CHECK(degreesFrom(at) == std::vector<int32_t>{3, 5, 7, 3});
  for (const Note* n : notesFrom(f.clip(f.lead, f.clipB), at)) CHECK(n->length == pq::kPpq / 4);
  const pq::Grid off(pq::GridSpec{pq::GridMode::Fixed, 0, 4, 1, true, true}, sigs, 0.0);
  CHECK_FALSE(ops::arpeggiateNotes(f.doc(), f.store.ids(), b, {}, ops::ArpStep{0, &off}).ok());
}

TEST_CASE("edit ops: identity conversions (freeze to cents, snap to degree)") {
  Fixture f;
  const ClipRef a{f.lead, f.clipA};  // 31-EDO
  const NoteKey k[] = {f.keyA(5)};    // degree 5
  commit(f.store, ops::convertNotes(f.doc(), a, k, pq::tuning::PitchKind::Cents));
  const Note* c = f.clip(f.lead, f.clipA).notes.find(k[0]);
  REQUIRE(c->pitch.kind() == pq::tuning::PitchKind::Cents);
  CHECK(c->pitch.cents() == doctest::Approx(5 * 1200.0 / 31));
  commit(f.store, ops::convertNotes(f.doc(), a, k, pq::tuning::PitchKind::Degree));
  CHECK(f.clip(f.lead, f.clipA).notes.find(k[0])->pitch == PitchId::fromDegree(5, 0));
}

TEST_CASE("edit ops: simplest ratio in an interval (Stern-Brocot), the snap tolerance (T3.19)") {
  using pq::tuning::Rational;
  auto near = [](double cents, double tol) { return ops::simplestRatioNear(cents, tol); };
  CHECK(near(400.0, 15.0) == Rational(5, 4));
  CHECK(near(700.0, 15.0) == Rational(3, 2));
  CHECK(near(900.0, 20.0) == Rational(5, 3));  // 15.64 ¢ away: inside 20, outside 15
  CHECK(near(900.0, 15.0) == Rational(22, 13));
  CHECK(near(968.8259, 0.01) == Rational(7, 4));
  CHECK(near(-386.3137, 0.01) == Rational(4, 5));  // below the reference
  CHECK(near(1901.955, 0.01) == Rational(3));
  CHECK(near(0.0, 5.0) == Rational(1));
  CHECK(ops::simplestRatioBetween(0.6, 0.7) == Rational(2, 3));
  CHECK(ops::simplestRatioBetween(2.0, 2.0) == Rational(2));
  CHECK(ops::simplestRatioBetween(1.25, 1.25) == Rational(5, 4));  // an exact end (1.25 is exact in binary)
  CHECK_FALSE(ops::simplestRatioBetween(0.0, 1.0).has_value());
  CHECK_FALSE(ops::simplestRatioBetween(2.0, 1.0).has_value());
  // Every interval: the result lies inside it and no smaller denominator has a value inside it.
  for (int i = 1; i < 400; ++i) {
    const double lo = 0.5 + i * 0.0137, hi = lo * std::exp2(7.0 / 1200.0);
    const auto r = ops::simplestRatioBetween(lo, hi);
    REQUIRE(r.has_value());
    CHECK(r->toDouble() >= lo - 1e-12);
    CHECK(r->toDouble() <= hi + 1e-12);
    for (int64_t d = 1; d < r->den(); ++d) CHECK(std::ceil(lo * d) > std::floor(hi * d));
  }
  // Tolerance: 0.45 × the smaller neighbouring step, clamped to [0.05, 20].
  const auto t12 = pq::tuning::Tuning::make(pq::tuning::Edo::standard12()).value();
  CHECK(ops::ratioSnapTolerance(t12, 400.0) == doctest::Approx(20.0));
  const auto t72 = pq::tuning::Tuning::make(pq::tuning::Edo::make(72).value()).value();
  CHECK(ops::ratioSnapTolerance(t72, 400.0) == doctest::Approx(0.45 * 1200.0 / 72));
}

TEST_CASE("edit ops: Degree → Ratio → Degree is the identity; Cents → Ratio; set a typed pitch (T3.19)") {
  Fixture f;
  const ClipRef a{f.lead, f.clipA};  // 31-EDO: degree 10 = 387.10 ¢, degree 18 = 696.77 ¢
  const NoteKey k[] = {f.keyA(10), f.keyA(18)};
  commit(f.store, ops::convertNotes(f.doc(), a, k, pq::tuning::PitchKind::Ratio));
  CHECK(f.clip(f.lead, f.clipA).notes.find(k[0])->pitch == PitchId::fromRatio(pq::tuning::Rational(5, 4)));
  CHECK(f.clip(f.lead, f.clipA).notes.find(k[1])->pitch == PitchId::fromRatio(pq::tuning::Rational(3, 2)));
  commit(f.store, ops::convertNotes(f.doc(), a, k, pq::tuning::PitchKind::Degree));
  CHECK(f.clip(f.lead, f.clipA).notes.find(k[0])->pitch == PitchId::fromDegree(10, 0));
  CHECK(f.clip(f.lead, f.clipA).notes.find(k[1])->pitch == PitchId::fromDegree(18, 0));
  // Every degree of 31-EDO over two equaves round-trips (the tolerance keeps each ratio nearer its own degree).
  for (size_t i = 0; i < 62; ++i) {
    const NoteKey one[] = {f.keyA(i)};
    const PitchId before = f.clip(f.lead, f.clipA).notes.find(one[0])->pitch;
    REQUIRE(f.store.dispatch(ops::convertNotes(f.doc(), a, one, pq::tuning::PitchKind::Ratio)->command).ok());
    CHECK(f.clip(f.lead, f.clipA).notes.find(one[0])->pitch.kind() == pq::tuning::PitchKind::Ratio);
    REQUIRE(f.store.dispatch(ops::convertNotes(f.doc(), a, one, pq::tuning::PitchKind::Degree)->command).ok());
    CHECK(f.clip(f.lead, f.clipA).notes.find(one[0])->pitch == before);
  }
  // Cents → Ratio, and a typed pitch.
  const NoteKey c[] = {f.keyA(3)};
  commit(f.store, ops::setNotesPitch(f.doc(), a, c, PitchId::fromCents(968.0)));
  commit(f.store, ops::convertNotes(f.doc(), a, c, pq::tuning::PitchKind::Ratio));
  CHECK(f.clip(f.lead, f.clipA).notes.find(c[0])->pitch == PitchId::fromRatio(pq::tuning::Rational(7, 4)));
}

TEST_CASE("edit ops: add a main tuning; remove one reassigns its tracks and clips in one step (T3.19)") {
  Fixture f;
  pq::doc::TuningDef d22;
  d22.system = pq::tuning::Edo::make(22).value();
  const auto add = ops::addMainTuning(f.doc(), f.store.ids(), "Tuning B: 22edo", d22, Colour{0x123456});
  commit(f.store, add);
  REQUIRE(add->tunings.size() == 1);
  const TuningId b = add->tunings[0];
  const TuningSlot* slot = findTuning(f.doc(), b);
  REQUIRE(slot != nullptr);
  CHECK(slot->name == "Tuning B: 22edo");
  CHECK(slot->colour.rgb == 0x123456u);
  CHECK(slot->def.edo()->n() == 22u);
  CHECK(f.doc().tunings->back()->id == b);
  CHECK_FALSE(ops::addMainTuning(f.doc(), f.store.ids(), "", d22, {}).ok());

  // Lead follows the 31-EDO main tuning: removing it moves Lead (and nothing else) to the replacement.
  const auto rm = ops::removeMainTuning(f.doc(), f.t31, b);
  REQUIRE(rm.ok());
  CHECK(rm->tracks == std::vector<TrackId>{f.lead});
  commit(f.store, rm);
  CHECK(findTuning(f.doc(), f.t31) == nullptr);
  CHECK(f.track(f.lead).tuning == TuningAssignment::mainTuning(b));
  // Default replacement: the first other tuning.
  const auto rm2 = ops::removeMainTuning(f.doc(), b);
  REQUIRE(rm2.ok());
  CHECK(rm2->tunings.front() == f.t12);
  // The last tuning cannot go.
  Fixture g;
  std::vector<TuningId> others;
  for (const TuningSlotPtr& s : *g.doc().tunings)
    if (s->id != g.t12) others.push_back(s->id);
  for (TuningId id : others) REQUIRE(g.store.dispatch(ops::removeMainTuning(g.doc(), id)->command).ok());
  CHECK(g.doc().tunings->size() == 1);
  CHECK_FALSE(ops::removeMainTuning(g.doc(), g.t12).ok());
}

// ---- Automation ----------------------------------------------------------------------------------------------------

TEST_CASE("edit ops: add, move, delete breakpoints and curve a segment") {
  Fixture f;
  auto a = ops::addBreakpoint(f.doc(), f.store.ids(), f.lead, f.leadVolLane, 3 * kBar, 100.0);
  commit(f.store, a);
  const AutomationLane& l1 = laneOf(f.doc(), f.lead, f.leadVolLane);
  REQUIRE(l1.points.size() == 4);
  CHECK(l1.points.back().value == kMaxVolumeDb);  // clamped

  const BreakpointId mv[] = {f.bp1, a->points[0]};
  commit(f.store, ops::moveBreakpoints(f.doc(), f.lead, f.leadVolLane, mv, kBar / 4, -3.0));
  const AutomationLane& l2 = laneOf(f.doc(), f.lead, f.leadVolLane);
  CHECK(l2.points[1].tick == kBar + kBar / 4);
  CHECK(l2.points[1].value == -3.0f);
  CHECK(l2.points[3].value == 3.0f);

  commit(f.store, ops::setSegmentCurve(f.doc(), f.lead, f.leadVolLane, f.bp0, -4.0f));
  CHECK(laneOf(f.doc(), f.lead, f.leadVolLane).points[0].curve == -1.0f);

  const BreakpointId del[] = {f.bp2};
  commit(f.store, ops::deleteBreakpoints(f.doc(), f.lead, f.leadVolLane, del));
  CHECK(laneOf(f.doc(), f.lead, f.leadVolLane).points.size() == 3);
  CHECK_FALSE(ops::deleteBreakpoints(f.doc(), f.lead, f.leadVolLane, del).ok());
}

TEST_CASE("edit ops: insert a shape over a range keeps the envelope outside exact") {
  Fixture f;
  const AutomationLane before = laneOf(f.doc(), f.lead, f.leadVolLane);
  const Ticks s = kBar / 2, e = kBar + kBar / 2;  // across the curved segment
  for (ops::ShapeKind kind : {ops::ShapeKind::RampUp, ops::ShapeKind::RampDown, ops::ShapeKind::Sine,
                              ops::ShapeKind::Triangle, ops::ShapeKind::Square, ops::ShapeKind::Saw}) {
    CAPTURE(static_cast<int>(kind));
    auto sh = ops::insertShape(f.doc(), f.store.ids(), f.lead, f.leadVolLane, s, e,
                               ops::ShapeParams{kind, -20.0, -10.0, 2});
    commit(f.store, sh);
    const AutomationLane& after = laneOf(f.doc(), f.lead, f.leadVolLane);
    for (Ticks t = -kBar; t < 4 * kBar; t += 1013) {
      if (t >= s && t < e) {
        const double v = automationValueAt(after.points, t);
        CHECK(v >= -20.0 - 1e-4);
        CHECK(v <= -10.0 + 1e-4);
      } else if (t < s) {
        CHECK(automationValueAt(after.points, t) == doctest::Approx(automationValueAt(before.points, t)).epsilon(1e-5));
      } else {
        CHECK(automationValueAt(after.points, t) == doctest::Approx(automationValueAt(before.points, t)).epsilon(1e-5));
      }
    }
    CHECK(automationValueBefore(after.points, s) == doctest::Approx(automationValueBefore(before.points, s)));
    REQUIRE(f.store.undo());
  }
  // Square: high for the first half of each cycle, low after.
  commit(f.store, ops::insertShape(f.doc(), f.store.ids(), f.lead, f.leadVolLane, 0, kBar,
                                   ops::ShapeParams{ops::ShapeKind::Square, -20.0, -10.0, 1}));
  const AutomationLane& sq = laneOf(f.doc(), f.lead, f.leadVolLane);
  CHECK(automationValueAt(sq.points, kBar / 4) == -10.0);
  CHECK(automationValueAt(sq.points, 3 * kBar / 4) == -20.0);
}

TEST_CASE("automation curve: the law is closed under cutting") {
  // A segment cut at x0 is reproduced by curvature c·x0 on the left and c·(1 − x0) on the right.
  const Breakpoint a{0, 1.0f, 0.7f, BreakpointId{1}}, b{1000, 5.0f, 0.0f, BreakpointId{2}};
  const Ticks cut = 300;
  const double vc = automationSegmentValue(a, b, cut);
  const Breakpoint l{0, 1.0f, 0.7f * 0.3f, BreakpointId{1}}, m{cut, static_cast<float>(vc), 0.7f * 0.7f, BreakpointId{3}};
  for (Ticks t = 0; t <= 1000; t += 50) {
    const double whole = automationSegmentValue(a, b, static_cast<double>(t));
    const double parts = t <= cut ? automationSegmentValue(l, m, static_cast<double>(t))
                                  : automationSegmentValue(m, b, static_cast<double>(t));
    CHECK(parts == doctest::Approx(whole).epsilon(1e-6));
  }
  CHECK(automationShape(0.5, 0.0) == 0.5);
  CHECK(automationShape(0.5, 1.0) < 0.5);
  CHECK(automationShape(0.5, -1.0) > 0.5);
}

TEST_CASE("edit ops: Alt-drag copy with automation copies the envelope over the clip") {
  Fixture f;
  // A breakpoint inside B's range [8, 9) bars, so there is something to copy.
  REQUIRE(f.store.dispatch(AddBreakpoints{f.lead, f.leadVolLane, {{8 * kBar + kBar / 2, 3.0f, 0.4f, f.store.ids().breakpoint()}}}).ok());
  const AutomationLane before = laneOf(f.doc(), f.lead, f.leadVolLane);
  const ops::ClipMove cp[] = {{{f.lead, f.clipB}, f.lead, 12 * kBar}};  // copy at [12, 13) bars
  commit(f.store, ops::moveClips(f.doc(), f.store.ids(), cp, {.copy = true, .moveAutomation = true}));
  const AutomationLane& after = laneOf(f.doc(), f.lead, f.leadVolLane);
  for (Ticks t = -kBar; t < 14 * kBar; t += 1013) {
    CAPTURE(t);
    const Ticks src = (t >= 12 * kBar && t < 13 * kBar) ? t - 4 * kBar : t;
    CHECK(automationValueAt(after.points, t) == doctest::Approx(automationValueAt(before.points, src)).epsilon(1e-5));
  }
  CHECK(f.track(f.lead).clips.size() == 3);
  CHECK(idsUnique(f.doc()));
}

// BR.AI: the curve-aware fit (ops::fitAutomation) — a segment of the curve law recovered (its two ends, its curvature
// within 1e-3), a half-sine in a handful of curved points with every sample within the tolerance, the error measured
// through a display mapping, and drawAutomation keeping the curves it is given.
TEST_CASE("BR.AI fitAutomation: an exponential segment recovered; a half-sine in a few curved points within the tolerance") {
  using pq::Ticks;
  std::vector<Breakpoint> s;
  for (int i = 0; i <= 200; ++i) {
    const double x = i / 200.0;
    s.push_back(Breakpoint{static_cast<Ticks>(i * 12), static_cast<float>(0.2 + 0.7 * pq::automationShape(x, 0.4)), 0.0f, {}});
  }
  const auto e = ops::fitAutomation(s, 1e-4);
  REQUIRE(e.size() == 2);
  CHECK(e[0].tick == 0);
  CHECK(e[1].tick == 2400);
  CHECK(e[0].curve == doctest::Approx(0.4).epsilon(0.0025));  // within 1e-3
  CHECK(std::fabs(e[0].curve - 0.4f) <= 1e-3f);
  // A half-sine bump of 0.25 at a 0.0075 tolerance (0.75 px on a 100 px lane).
  std::vector<Breakpoint> bump;
  for (int i = 0; i <= 400; ++i)
    bump.push_back(Breakpoint{static_cast<Ticks>(i * 6), static_cast<float>(0.5 + 0.25 * std::sin(std::numbers::pi * i / 400.0)), 0.0f, {}});
  const auto f = ops::fitAutomation(bump, 0.0075);
  CHECK(f.size() <= 4);
  bool curved = false;
  for (const Breakpoint& b : f) curved = curved || b.curve != 0.0f;
  CHECK(curved);
  const std::span<const Breakpoint> sf(f);
  for (const Breakpoint& b : bump) CHECK(std::fabs(pq::evalAutomation(sf, static_cast<double>(b.tick)) - b.value) <= 0.0075 + 1e-6);
  CHECK(ops::thinAutomation(bump, 0.0075).size() > f.size());  // straight lines need more
  // Measured through a display mapping (a square law: the error where the display is steep counts more).
  auto sq = [](double v) { return v * v; };
  const auto g = ops::fitAutomation(bump, 0.0075, sq);
  const std::span<const Breakpoint> sg(g);
  for (const Breakpoint& b : bump)
    CHECK(std::fabs(sq(pq::evalAutomation(sg, static_cast<double>(b.tick))) - sq(b.value)) <= 0.0075 + 1e-6);
  {  // What a long stroke costs (the draw preview fits on every pointer move): 2000 samples of two sine cycles at 0.3 %.
    std::vector<Breakpoint> wave;
    for (int i = 0; i < 2000; ++i)
      wave.push_back(Breakpoint{static_cast<Ticks>(i * 4), static_cast<float>(0.5 + 0.45 * std::sin(4.0 * std::numbers::pi * i / 2000.0)), 0.0f, {}});
    const auto t0 = std::chrono::steady_clock::now();
    const auto w = ops::fitAutomation(wave, 0.003);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    MESSAGE("BR.AI fit: 2000 samples -> " << w.size() << " points in " << ms << " ms");
    CHECK(w.size() < 40);
  }
  // Two samples, or one: as they are.
  CHECK(ops::fitAutomation(std::span<const Breakpoint>(s.data(), 2), 0.1).size() == 2);
  // drawAutomation keeps the stroke's curves (the last point's is 0: the envelope after it is the lane's).
  Fixture fx;
  std::vector<Breakpoint> stroke = f;
  stroke.back().curve = 0.7f;
  for (Breakpoint& b : stroke) b.tick += 3 * pq::kTicksPerWhole;  // (after the lane's points)
  commit(fx.store, ops::drawAutomation(fx.doc(), fx.store.ids(), fx.lead, fx.leadVolLane, stroke));
  const AutomationLane& l = laneOf(fx.doc(), fx.lead, fx.leadVolLane);
  for (const Breakpoint& b : stroke) {
    // (the last point on the tick: the lane's value cut at the stroke's start comes before it)
    const auto it = std::find_if(l.points.rbegin(), l.points.rend(), [&](const Breakpoint& p) { return p.tick == b.tick; });
    REQUIRE(it != l.points.rend());
    CHECK(it->curve == (&b == &stroke.back() ? 0.0f : b.curve));
  }
}

// BR22.A (ticket 2026-12-21_22-10-57): the name a track gets by itself is one no track has, whatever made or removed the
// others; the same for a group's and for a name asked for that is taken.
TEST_CASE("ops: automatic track names never repeat an existing one (insert, group, after a delete or an undo)") {
  DocumentStore store;
  const auto run = [&](const ops::EditResult& e) {
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    return e->tracks.empty() ? TrackId{} : e->tracks.front();
  };
  const auto add = [&](TrackKind k, TrackId after = {}) { return run(ops::createTrack(*store.current(), store.ids(), k, after)); };
  const auto unique = [&] {
    std::vector<std::string> names;
    forEachTrack(*store.current(), [&](const Track& t, const Track*) { names.push_back(t.name); });
    std::sort(names.begin(), names.end());
    CHECK(std::adjacent_find(names.begin(), names.end()) == names.end());
  };
  const TrackId a = add(TrackKind::Midi);
  const TrackId b = add(TrackKind::Midi, a);
  (void)add(TrackKind::Midi, b);
  run(ops::deleteTracks(*store.current(), std::vector{a}));  // two tracks left: the count + 1 is taken
  (void)add(TrackKind::Midi, b);
  unique();
  (void)add(TrackKind::Audio);
  REQUIRE(store.undo());
  (void)add(TrackKind::Audio);
  (void)add(TrackKind::Return);
  (void)add(TrackKind::Return);
  unique();
  const TrackId g = run(ops::groupTracks(*store.current(), store.ids(), std::vector{b}));
  (void)run(ops::groupTracks(*store.current(), store.ids(), std::vector{g}));
  unique();
  CHECK(ops::freeTrackName(*store.current(), TrackKind::Midi, "Riff") == "Riff");
  const std::string taken = findTrackPtr(*store.current(), b)->name;
  CHECK(ops::freeTrackName(*store.current(), TrackKind::Midi, taken) == taken + " 2");
}

TEST_CASE("ops: toggleTracksSolo solos exactly those, one undo step; all of them soloed: off") {
  DocumentStore store;
  const auto add = [&](TrackKind k) {
    const auto e = ops::createTrack(*store.current(), store.ids(), k);
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    return e->tracks.front();
  };
  const TrackId a = add(TrackKind::Midi), b = add(TrackKind::Midi), c = add(TrackKind::Audio);
  const auto solo = [&](TrackId t) { return findTrackPtr(*store.current(), t)->mixer.solo; };
  const auto toggle = [&](std::vector<TrackId> ids) {
    const auto e = ops::toggleTracksSolo(*store.current(), ids);
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
  };
  toggle({a, b});
  CHECK((solo(a) && solo(b) && !solo(c)));
  toggle({b, c});
  CHECK((!solo(a) && solo(b) && solo(c)));
  toggle({b, c});
  CHECK((!solo(a) && !solo(b) && !solo(c)));
  REQUIRE(store.undo());
  CHECK((solo(b) && solo(c)));
}
