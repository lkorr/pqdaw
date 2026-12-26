// DocumentStore, History and structural sharing (T3.4 acceptance: identical-pointer undo/redo, gesture
// coalescing, cancelled gestures leave no history, unchanged subtrees pointer-equal across commits).

#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "../support/note_edits.h"
#include "doc_fixture.h"

using namespace pq::doc;
using doctest_fixture::Fixture;
using doctest_fixture::makeNote;

TEST_CASE("store: apply/undo/redo walk through identical snapshot pointers") {
  Fixture f;
  std::vector<Snapshot> seen{f.store.current()};
  for (int i = 0; i < 20; ++i) {
    REQUIRE(f.store.dispatch(SetTrackVolume{f.lead, -static_cast<float>(i + 1)}).ok());
    seen.push_back(f.store.current());
  }
  for (int i = 20; i > 0; --i) {
    REQUIRE(f.store.undo());
    CHECK(f.store.current() == seen[static_cast<size_t>(i - 1)]);
  }
  CHECK(f.store.history().cursor() == 1);  // the fixture's setup batch remains
  for (int i = 1; i <= 20; ++i) {
    REQUIRE(f.store.redo());
    CHECK(f.store.current() == seen[static_cast<size_t>(i)]);
  }
  CHECK_FALSE(f.store.redo());
  // A new edit after undo drops the redo branch.
  REQUIRE(f.store.undo());
  REQUIRE(f.store.undo());
  REQUIRE(f.store.dispatch(SetTrackPan{f.lead, 0.3f}).ok());
  CHECK_FALSE(f.store.history().canRedo());
  CHECK(f.store.history().entries().size() == 20);  // setup + 18 volumes + pan
  CHECK(f.store.history().undoLabel() == "Set Pan");
}

TEST_CASE("store: a gesture coalesces many dispatches into one undo step") {
  Fixture f;
  const Snapshot base = f.store.current();
  const size_t h = f.store.history().entries().size();
  std::vector<StoreEventKind> events;
  std::vector<bool> paramOnly;
  f.store.subscribe([&](const StoreEvent& e) {
    events.push_back(e.kind);
    paramOnly.push_back(e.changes.paramOnly());
  });

  REQUIRE(f.store.beginGesture().ok());
  CHECK_FALSE(f.store.beginGesture().ok());  // no nesting
  for (int i = 0; i < 60; ++i) REQUIRE(f.store.dispatch(SetTrackVolume{f.lead, -0.1f * static_cast<float>(i + 1)}).ok());
  CHECK(f.store.history().entries().size() == h);  // nothing recorded yet
  CHECK_FALSE(f.store.undo());                     // not during a gesture
  CHECK(f.track(f.lead).mixer.volumeDb == doctest::Approx(-6.0f));
  REQUIRE(f.store.commitGesture().ok());
  const Snapshot end = f.store.current();
  REQUIRE(f.store.history().entries().size() == h + 1);
  CHECK(f.store.history().undoLabel() == "Set Volume");  // the first command's label
  const ChangeSet& cs = f.store.history().entries().back().changes;
  CHECK(cs.paramOnly());
  CHECK(cs.params == std::vector<ParamRef>{ParamRef::track(ParamKind::TrackVolume, f.lead)});
  // 60 live notifications (each param-only, for live engine writes) + 1 commit.
  REQUIRE(events.size() == 61);
  CHECK(events.back() == StoreEventKind::GestureCommit);
  for (size_t i = 0; i < 60; ++i) CHECK(paramOnly[i]);

  REQUIRE(f.store.undo());
  CHECK(f.store.current() == base);
  REQUIRE(f.store.redo());
  CHECK(f.store.current() == end);
}

TEST_CASE("store: a note drag gesture is one sequence-only step") {
  Fixture f;
  const Snapshot base = f.store.current();
  REQUIRE(f.store.beginGesture("Drag Note").ok());
  Note n = f.notesA[42];
  for (int i = 1; i <= 30; ++i) {
    const UpdateNotes drag = pq::test_notes::moveNote({f.lead, f.clipA}, n, n.start + 100, pq::tuning::PitchId::fromDegree(i % 7));
    REQUIRE(f.store.dispatch(drag).ok());
    n = drag.updates[0].note;
  }
  REQUIRE(f.store.commitGesture().ok());
  CHECK(f.store.history().undoLabel() == "Drag Note");
  const ChangeSet& cs = f.store.lastChanges();
  CHECK(cs.sequenceOnly());
  CHECK(cs.notes == std::vector<NoteId>{f.notesA[42].id});
  REQUIRE(f.store.undo());
  CHECK(f.store.current() == base);
}

TEST_CASE("store: a cancelled gesture restores the base snapshot and leaves no history") {
  Fixture f;
  const Snapshot base = f.store.current();
  const size_t h = f.store.history().entries().size();
  bool sawCancel = false;
  f.store.subscribe([&](const StoreEvent& e) {
    if (e.kind == StoreEventKind::GestureCancel) {
      sawCancel = true;
      CHECK(e.after == base);
      CHECK(e.changes.has(kChangeParam));
    }
  });
  REQUIRE(f.store.beginGesture("Knob").ok());
  for (int i = 0; i < 10; ++i) REQUIRE(f.store.dispatch(SetTrackPan{f.lead, 0.05f * static_cast<float>(i + 1)}).ok());
  CHECK(f.store.current() != base);
  REQUIRE(f.store.cancelGesture().ok());
  CHECK(sawCancel);
  CHECK(f.store.current() == base);
  CHECK(f.store.history().entries().size() == h);
  CHECK_FALSE(f.store.history().canRedo());
  CHECK_FALSE(f.store.cancelGesture().ok());
  CHECK_FALSE(f.store.commitGesture().ok());
  // An empty gesture commits nothing.
  REQUIRE(f.store.beginGesture().ok());
  REQUIRE(f.store.commitGesture().ok());
  CHECK(f.store.history().entries().size() == h);
}

// bug-live-shape: a drag that rebuilds its whole edit from the press every frame (the piano roll's shape drags).
TEST_CASE("store: dispatchReplacing replaces the gesture's previous step (from the document before it), keeps what came between, and commits as one step") {
  Fixture f;
  const Snapshot base = f.store.current();
  const size_t h = f.store.history().cursor();
  auto track = [&] { return *findTrackPtr(*f.store.current(), f.lead); };
  const float pan0 = track().mixer.pan, vol0 = track().mixer.volumeDb;
  CHECK_FALSE(f.store.dispatchReplacing(SetTrackPan{f.lead, 0.3f}).ok());  // outside a gesture
  std::vector<ChangeSet> heard;
  f.store.subscribe([&](const StoreEvent& e) {
    if (e.kind == StoreEventKind::Dispatch) heard.push_back(e.changes);
  });
  REQUIRE(f.store.beginGesture("Drag").ok());
  REQUIRE(f.store.dispatchReplacing(Batch{"both", {SetTrackPan{f.lead, 0.3f}, SetTrackVolume{f.lead, -6.0f}}}).ok());
  CHECK(track().mixer.pan == 0.3f);
  CHECK(track().mixer.volumeDb == -6.0f);
  // The next frame changes only the pan: the volume the last frame set is gone again (not cumulative).
  REQUIRE(f.store.dispatchReplacing(SetTrackPan{f.lead, 0.5f}).ok());
  CHECK(track().mixer.pan == 0.5f);
  CHECK(track().mixer.volumeDb == vol0);
  REQUIRE(heard.size() == 2);
  CHECK(heard[1].has(kChangeParam));  // (what both steps touched: the volume went back too)
  // The same edit again: the same content (in a new snapshot: the roll skips such frames itself, its liveKey).
  REQUIRE(f.store.dispatchReplacing(SetTrackPan{f.lead, 0.5f}).ok());
  CHECK(track().mixer.pan == 0.5f);
  CHECK(track().mixer.volumeDb == vol0);
  // A no-op from the base puts the base back, pointer and all.
  REQUIRE(f.store.dispatchReplacing(Batch{}).ok());
  CHECK(f.store.current() == base);
  // A dispatch in between stays, and the next replacing step still replaces the one before it (AQ.21: what that one did
  // and the next does not is gone; it used to stay, a Transform preview's made notes for good).
  const float bassVol0 = f.track(f.bass).mixer.volumeDb;
  REQUIRE(f.store.dispatchReplacing(Batch{"both", {SetTrackPan{f.lead, 0.2f}, SetTrackVolume{f.bass, -9.0f}}}).ok());
  REQUIRE(f.store.dispatch(SetTrackVolume{f.lead, -3.0f}).ok());
  CHECK(f.track(f.bass).mixer.volumeDb == -9.0f);
  REQUIRE(f.store.dispatchReplacing(SetTrackPan{f.lead, 0.4f}).ok());
  CHECK(track().mixer.pan == 0.4f);
  CHECK(track().mixer.volumeDb == -3.0f);
  CHECK(f.track(f.bass).mixer.volumeDb == bassVol0);
  REQUIRE(f.store.dispatchReplacing(SetTrackPan{f.lead, 0.1f}).ok());
  CHECK(track().mixer.volumeDb == -3.0f);
  REQUIRE(f.store.commitGesture().ok());
  CHECK(f.store.history().cursor() == h + 1);
  CHECK(f.store.history().undoLabel() == "Drag");
  REQUIRE(f.store.undo());
  CHECK(f.store.current() == base);
  CHECK(track().mixer.pan == pan0);
  // Back where it began: no history at all.
  REQUIRE(f.store.beginGesture("Drag").ok());
  REQUIRE(f.store.dispatchReplacing(SetTrackPan{f.lead, 0.7f}).ok());
  REQUIRE(f.store.dispatchReplacing(Batch{}).ok());
  REQUIRE(f.store.commitGesture().ok());
  CHECK(f.store.history().cursor() == h);
  CHECK(f.store.history().canRedo());  // (nothing was recorded over the undone step)
  CHECK(f.store.current() == base);
}

TEST_CASE("store: listeners get before/after and can unsubscribe") {
  Fixture f;
  int calls = 0;
  Snapshot lastBefore, lastAfter;
  const ListenerId id = f.store.subscribe([&](const StoreEvent& e) {
    ++calls;
    lastBefore = e.before;
    lastAfter = e.after;
  });
  const Snapshot s0 = f.store.current();
  REQUIRE(f.store.dispatch(RenameTrack{f.bass, "Sub"}).ok());
  CHECK(calls == 1);
  CHECK(lastBefore == s0);
  CHECK(lastAfter == f.store.current());
  REQUIRE(f.store.undo());
  CHECK(calls == 2);
  CHECK(lastAfter == s0);
  f.store.unsubscribe(id);
  REQUIRE(f.store.redo());
  CHECK(calls == 2);
}

TEST_CASE("store: subscribing and unsubscribing during a notification never skips a listener (M3 review M11)") {
  // Before T3.x-fix-edit, subscribe() compacted the listener list (erasing unsubscribed slots) even while notify()
  // was iterating it by index, so the listener after an erased slot was skipped for that event.
  Fixture f;
  std::vector<int> heard(4, 0);
  int lateHeard = 0;
  ListenerId late = 0;
  ListenerId ids[4] = {};
  ids[0] = f.store.subscribe([&](const StoreEvent&) {
    ++heard[0];
    // Remove the next listener and subscribe a new one, from inside the notification.
    f.store.unsubscribe(ids[1]);
    if (!late) late = f.store.subscribe([&](const StoreEvent&) { ++lateHeard; });
  });
  ids[1] = f.store.subscribe([&](const StoreEvent&) { ++heard[1]; });
  ids[2] = f.store.subscribe([&](const StoreEvent&) { ++heard[2]; });
  // A listener that unsubscribes itself while it runs (its callable must stay alive until it returns).
  ids[3] = f.store.subscribe([&](const StoreEvent&) {
    ++heard[3];
    f.store.unsubscribe(ids[3]);
    ++heard[3];
  });
  REQUIRE(f.store.dispatch(SetTrackVolume{f.lead, -2.0f}).ok());
  CHECK(heard[0] == 1);
  CHECK(heard[1] == 0);  // unsubscribed before its turn
  CHECK(heard[2] == 1);  // not skipped
  CHECK(heard[3] == 2);
  CHECK(lateHeard == 1);  // subscribed during the event: hears it (appended)
  REQUIRE(f.store.dispatch(SetTrackVolume{f.lead, -3.0f}).ok());
  CHECK(heard[0] == 2);
  CHECK(heard[1] == 0);
  CHECK(heard[2] == 2);
  CHECK(heard[3] == 2);
  CHECK(lateHeard == 2);
  // A nested notification (a listener dispatching) keeps entries in place until the outer one ends.
  int nested = 0;
  bool once = false;
  const ListenerId n = f.store.subscribe([&](const StoreEvent&) {
    ++nested;
    if (!once) {
      once = true;
      REQUIRE(f.store.dispatch(SetTrackPan{f.lead, 0.1f}).ok());
    }
  });
  REQUIRE(f.store.dispatch(SetTrackVolume{f.lead, -4.0f}).ok());
  CHECK(nested == 2);
  CHECK(heard[2] == 4);
  f.store.unsubscribe(n);
  f.store.unsubscribe(ids[0]);
  f.store.unsubscribe(ids[2]);
  f.store.unsubscribe(late);
  REQUIRE(f.store.dispatch(SetTrackVolume{f.lead, -5.0f}).ok());
  CHECK(heard[2] == 4);
}

TEST_CASE("BR25 store: who subscribes to the ends of gestures hears each of them; the others only of one that changed something") {
  Fixture f;
  std::vector<StoreEventKind> all, ends;
  bool open = false;
  bool still = true;
  const ListenerId a = f.store.subscribe([&](const StoreEvent& e) { all.push_back(e.kind); });
  const ListenerId b = f.store.subscribeToEnds([&](const StoreEvent& e) {
    ends.push_back(e.kind);
    open = f.store.inGesture();
    still = e.before == e.after && e.changes.empty();
  });
  using K = StoreEventKind;
  for (const bool keep : {true, false}) {  // nothing changed
    CAPTURE(keep);
    ends.clear();
    REQUIRE(f.store.beginGesture("Nothing").ok());
    CHECK(ends.empty());
    REQUIRE((keep ? f.store.commitGesture() : f.store.cancelGesture()).ok());
    CHECK(ends == std::vector<K>{keep ? K::GestureCommit : K::GestureCancel});
    CHECK_FALSE(open);  // it is over when it is told
    CHECK(still);
    CHECK(all.empty());
  }
  for (const bool keep : {true, false}) {  // both hear the same, once
    CAPTURE(keep);
    all.clear();
    ends.clear();
    REQUIRE(f.store.beginGesture("Volume").ok());
    REQUIRE(f.store.dispatch(SetTrackVolume{f.lead, keep ? -2.0f : -3.0f}).ok());
    REQUIRE((keep ? f.store.commitGesture() : f.store.cancelGesture()).ok());
    CHECK(all == std::vector<K>{K::Dispatch, keep ? K::GestureCommit : K::GestureCancel});
    CHECK(ends == all);
  }
  f.store.unsubscribe(a);
  f.store.unsubscribe(b);
  ends.clear();
  REQUIRE(f.store.beginGesture("Nothing").ok());
  REQUIRE(f.store.commitGesture().ok());
  CHECK(ends.empty());
}

TEST_CASE("store: reset loads a document, clears history and continues ids after it") {
  Fixture f;
  const Snapshot doc = f.store.current();
  const uint32_t maxId = maxEntityId(*doc);
  DocumentStore other(doc);
  CHECK(other.ids().peek() == maxId + 1);
  CHECK(other.history().entries().empty());
  CHECK(other.current() == doc);
  DocumentStore third;
  const uint64_t was = third.serial();
  CHECK(was != other.serial());
  third.reset(doc);
  CHECK(third.ids().peek() >= maxId + 1);
  CHECK_FALSE(third.undo());
  // TB.1: another document each time, though its content and ids are the same; an edit is not another document.
  CHECK(third.serial() != was);
  CHECK(third.serial() != other.serial());
  const uint64_t now = third.serial();
  REQUIRE(third.dispatch(RenameTrack{f.bass, "Other"}).ok());
  REQUIRE(third.undo());
  CHECK(third.serial() == now);
}

TEST_CASE("sharing: a one-note edit leaves every other subtree pointer-equal") {
  Fixture f;
  const Snapshot a = f.store.current();
  REQUIRE(f.store.dispatch(pq::test_notes::moveNote({f.lead, f.clipA}, f.notesA[200], f.notesA[200].start + 1,
                                                    pq::tuning::PitchId::fromDegree(9))).ok());
  const Snapshot b = f.store.current();
  REQUIRE(a != b);
  CHECK(a->timeline == b->timeline);
  CHECK(a->tunings == b->tunings);
  CHECK(a->locators == b->locators);
  CHECK(a->master == b->master);
  CHECK(a->returns[0] == b->returns[0]);
  // Lead changed; Drums (with Kick) and Bass did not.
  CHECK(a->tracks[0] != b->tracks[0]);
  CHECK(a->tracks[1] == b->tracks[1]);
  CHECK(a->tracks[2] == b->tracks[2]);
  // Within Lead: clip B and the lanes are shared; clip A changed.
  const Track& la = *a->tracks[0];
  const Track& lb = *b->tracks[0];
  CHECK(la.clips[1].clip == lb.clips[1].clip);
  CHECK(la.lanes[0] == lb.lanes[0]);
  CHECK(la.clips[0].clip != lb.clips[0].clip);
  // Within clip A (300 notes = chunks 128 + 128 + 44), only the chunk holding note 200 was rebuilt.
  const auto& ca = la.clips[0].clip->notes.chunks();
  const auto& cb = lb.clips[0].clip->notes.chunks();
  REQUIRE(ca.size() == cb.size());
  CHECK(ca[0].notes == cb[0].notes);
  CHECK(ca[1].notes != cb[1].notes);
  CHECK(ca[2].notes == cb[2].notes);
  // The old snapshot still holds the old note.
  CHECK(la.clips[0].clip->notes.find(f.keyA(200)) != nullptr);
  CHECK(lb.clips[0].clip->notes.find(f.keyA(200)) == nullptr);
}

TEST_CASE("sharing: a nested edit copies only the path to the root") {
  Fixture f;
  const Snapshot a = f.store.current();
  REQUIRE(f.store.dispatch(SetTrackVolume{f.kick, -4.0f}).ok());
  const Snapshot b = f.store.current();
  CHECK(a->tracks[0] == b->tracks[0]);  // Lead
  CHECK(a->tracks[2] == b->tracks[2]);  // Bass
  CHECK(a->tracks[1] != b->tracks[1]);  // Drums (path)
  const Track& kickA = *a->tracks[1]->children[0];
  const Track& kickB = *b->tracks[1]->children[0];
  CHECK(&kickA != &kickB);
  CHECK(kickA.clips[0].clip == kickB.clips[0].clip);  // the clip is shared
  CHECK(kickB.mixer.volumeDb == -4.0f);
  CHECK(kickA.mixer.volumeDb == 0.0f);
}

TEST_CASE("sharing: tempo and tuning edits touch only their own node") {
  Fixture f;
  const Snapshot a = f.store.current();
  REQUIRE(f.store.dispatch(SetTempoMap{{{0, 100.0, pq::TempoCurve::Step}}}).ok());
  REQUIRE(f.store.dispatch(SetTuningParam{f.tMos, ParamKind::MosGenerator, 701.0}).ok());
  const Snapshot b = f.store.current();
  CHECK(a->timeline != b->timeline);
  CHECK(a->tunings != b->tunings);
  CHECK((*a->tunings)[0] == (*b->tunings)[0]);
  CHECK((*a->tunings)[1] == (*b->tunings)[1]);
  CHECK((*a->tunings)[2] != (*b->tunings)[2]);
  for (size_t i = 0; i < a->tracks.size(); ++i) CHECK(a->tracks[i] == b->tracks[i]);
  CHECK(a->master == b->master);
}

TEST_CASE("view state is outside the undo history") {
  Fixture f;
  REQUIRE(f.store.dispatch(RenameTrack{f.drums, "Perc"}).ok());
  f.store.view().tracks[f.drums].folded = true;
  REQUIRE(f.store.undo());
  CHECK(f.store.view().tracks.at(f.drums).folded);  // fold survives undo (Q15)
  CHECK(f.track(f.drums).name == "Drums");
}
