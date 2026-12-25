// VS.5: edits that are still being worked out (doc::LateEdits, pq/document/store.h): every edit, gesture and redo finds them in the
// document, in their order; undo takes the newest of them back and nothing else; whoever reads the whole document asks for the
// settled one; an open gesture is not mixed with them; another project drops them.

#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "../support/late_edits.h"
#include "doc_fixture.h"

using namespace pq::doc;
using doctest_fixture::Fixture;
using pq::test_support::FakeLateEdits;

namespace {

struct Late : Fixture {
  FakeLateEdits late{store};
  std::vector<std::string> labels() const {  // since the fixture's own step
    std::vector<std::string> out;
    for (size_t i = 1; i < store.history().cursor(); ++i) out.push_back(store.history().entries()[i].label);
    return out;
  }
  float volume() const { return track(lead).mixer.volumeDb; }
  float pan() const { return track(lead).mixer.pan; }
};
using Labels = std::vector<std::string>;

}  // namespace

TEST_CASE("late edits: an edit, a gesture and a redo find them done, each its own step before theirs") {
  Late f;
  f.late.add(SetTrackVolume{f.lead, -3.0f});
  f.late.add(SetTrackVolume{f.lead, -6.0f});
  CHECK(f.store.waiting());
  // At the moment the edit is applied they are there.
  bool seen = false;
  const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) {
    if (!e.changes.params.empty() && e.changes.params.front().kind == ParamKind::TrackPan) seen = f.volume() == -6.0f;
  });
  REQUIRE(f.store.dispatch(SetTrackPan{f.lead, 0.5f}).ok());
  f.store.unsubscribe(sub);
  CHECK(seen);
  CHECK_FALSE(f.store.waiting());
  CHECK(f.late.finished == 1);  // (their own edits ask for nothing)
  CHECK(f.labels() == Labels{"Set Volume", "Set Volume", "Set Pan"});

  f.late.add(SetTrackVolume{f.lead, -9.0f});
  REQUIRE(f.store.beginGesture("Turn").ok());
  CHECK(f.volume() == -9.0f);
  REQUIRE(f.store.dispatch(SetTrackPan{f.lead, 0.2f}).ok());
  // One that is let go while the gesture is open waits for its end: the gesture's step is its own.
  f.late.add(SetTrackVolume{f.lead, -12.0f});
  REQUIRE(f.store.dispatch(SetTrackPan{f.lead, 0.1f}).ok());
  REQUIRE(f.store.dispatchReplacing(SetTrackPan{f.lead, 0.0f}).ok());
  CHECK(f.store.settled() == f.store.current());
  CHECK(f.volume() == -9.0f);
  CHECK_FALSE(f.store.canUndo());
  CHECK_FALSE(f.store.undo());
  CHECK(f.late.late() == 1);
  REQUIRE(f.store.commitGesture().ok());
  CHECK(f.late.late() == 1);
  CHECK(f.store.settled()->tracks.size() == f.store.current()->tracks.size());
  CHECK(f.volume() == -12.0f);
  CHECK(f.labels() == Labels{"Set Volume", "Set Volume", "Set Pan", "Set Volume", "Turn", "Set Volume"});

  // Redo: a new step was made meanwhile, there is nothing to redo any more.
  REQUIRE(f.store.undo());
  f.late.add(SetTrackVolume{f.lead, -20.0f});
  CHECK(f.store.history().canRedo());
  CHECK_FALSE(f.store.redo());
  CHECK(f.volume() == -20.0f);
}

TEST_CASE("late edits: undo takes back the newest one, and only that") {
  Late f;
  REQUIRE(f.store.dispatch(SetTrackPan{f.lead, 0.5f}).ok());
  REQUIRE(f.store.dispatch(SetTrackPan{f.lead, 0.7f}).ok());
  REQUIRE(f.store.undo());
  CHECK(f.store.undoLabel() == "Set Pan");
  const Snapshot is = f.store.current();
  int events = 0;
  const ListenerId sub = f.store.subscribe([&](const StoreEvent&) { ++events; });
  f.late.add(SetTrackVolume{f.lead, -3.0f});
  f.late.add(SetTrackVolume{f.lead, -6.0f});
  CHECK(f.store.canUndo());
  CHECK(f.store.undoLabel() == "Late");
  REQUIRE(f.store.undo());
  CHECK(f.late.late() == 1);
  CHECK(f.store.current() == is);
  CHECK(f.store.history().canRedo());  // what was undone before can still be redone
  CHECK(events == 0);
  REQUIRE(f.store.undo());
  CHECK(f.late.late() == 0);
  CHECK(f.store.current() == is);
  CHECK(f.store.undoLabel() == "Set Pan");
  // Now the document's own.
  REQUIRE(f.store.undo());
  CHECK(f.pan() == 0.0f);
  CHECK(events == 1);
  REQUIRE(f.store.redo());
  REQUIRE(f.store.redo());
  CHECK(f.pan() == 0.7f);
  CHECK(f.late.finished == 0);
  f.store.unsubscribe(sub);
}

TEST_CASE("late edits: steps that would be one stay one only when nothing came between; one that lands by itself is a step") {
  Late f;
  REQUIRE(f.store.dispatchCoalescing(SetTrackPan{f.lead, 0.1f}, 7).ok());
  REQUIRE(f.store.dispatchCoalescing(SetTrackPan{f.lead, 0.2f}, 7).ok());
  CHECK(f.labels() == Labels{"Set Pan"});
  f.late.add(SetTrackVolume{f.lead, -3.0f});
  REQUIRE(f.store.dispatchCoalescing(SetTrackPan{f.lead, 0.3f}, 7).ok());
  CHECK(f.labels() == Labels{"Set Pan", "Set Volume", "Set Pan"});
  f.late.add(SetTrackVolume{f.lead, -6.0f});
  f.late.add(SetTrackVolume{f.lead, -9.0f});
  REQUIRE(f.late.land());  // (by itself, a frame later: the other one goes on waiting)
  CHECK(f.volume() == -6.0f);
  CHECK(f.late.late() == 1);
  CHECK(f.late.finished == 1);
  CHECK(f.labels() == Labels{"Set Pan", "Set Volume", "Set Pan", "Set Volume"});
}

TEST_CASE("late edits: an edit that fails leaves them in the document; another project drops them") {
  Late f;
  f.late.add(SetTrackVolume{f.lead, -3.0f});
  CHECK_FALSE(f.store.dispatch(SetTrackPan{TrackId{999999}, 0.5f}).ok());
  CHECK(f.volume() == -3.0f);
  CHECK(f.labels() == Labels{"Set Volume"});
  f.late.add(SetTrackVolume{f.lead, -6.0f});
  const Snapshot other = f.store.history().entries().front().before;
  f.store.reset(other);
  CHECK(f.late.late() == 0);
  CHECK(f.store.settled() == other);
  CHECK_FALSE(f.store.canUndo());
}

// VS.32: DocumentStore::nextPlace, the order that views with undo steps of their own go by.
TEST_CASE("late edits: every edit has its place in the order it was made, a late one from when it was made") {
  Late f;
  DocumentStore& s = f.store;
  CHECK(s.undoPlace() == s.lastPlace());
  const uint64_t a = s.nextPlace();
  CHECK(a > s.undoPlace());
  f.late.add(SetTrackVolume{f.lead, -3.0f});
  const uint64_t b = s.lastPlace();
  CHECK(b == a + 1);
  CHECK(s.undoPlace() == b);  // (undo would take that one)
  CHECK(s.newestEdit() == b);
  CHECK(s.redoPlace() == 0);
  const uint64_t c = s.nextPlace();
  REQUIRE(f.late.land());
  CHECK(s.lastPlace() == c);  // (it has one)
  CHECK(s.undoPlace() == b);
  CHECK(s.history().entries().back().made == b);
  // An edit after late ones: theirs, then its own.
  f.late.add(SetTrackVolume{f.lead, -6.0f});
  const uint64_t d = s.lastPlace();
  REQUIRE(s.dispatch(SetTrackPan{f.lead, 0.5f}).ok());
  const auto& e = s.history().entries();
  CHECK(e[e.size() - 2].made == d);
  CHECK(e.back().made > d);
  CHECK(s.newestEdit() == e.back().made);
  // Undone and redone: it was the last thing done, each time; when it was made stays.
  const uint64_t made = e.back().made;
  REQUIRE(s.undo());
  CHECK(s.redoPlace() == s.lastPlace());
  CHECK(s.redoPlace() > made);
  CHECK(s.undoPlace() == d);
  CHECK(s.newestEdit() == made);
  REQUIRE(s.redo());
  CHECK(s.undoPlace() == s.lastPlace());
  CHECK(s.history().entries().back().made == made);
  // While a gesture is open there is nothing to take back; it is as old as its end.
  REQUIRE(s.beginGesture("Turn").ok());
  REQUIRE(s.dispatch(SetTrackPan{f.lead, 0.1f}).ok());
  CHECK(s.undoPlace() == 0);
  const uint64_t g = s.nextPlace();
  REQUIRE(s.commitGesture().ok());
  CHECK(s.undoPlace() > g);
}

TEST_CASE("late edits: one that was carried out away from the store is the step that its command there would have been, or none") {
  Late here, there;  // the same documents, the same ids
  REQUIRE(*here.store.current() == *there.store.current());
  // An edit that draws an id and changes the structure, one that changes a number, one that changes nothing.
  const auto away = [](DocumentStore& store, auto&& make) {
    const Snapshot from = store.current();
    IdSource ids = store.ids();
    const Command c = make(ids);
    return applyAway(from, c, store.ids(), ids);
  };
  const auto track = [](IdSource& ids) { return Command{AddTrack{std::make_shared<const Track>(makeTrack(ids.track(), TrackKind::Audio, "New")), {}}}; };
  const auto pan = [&](float to) { return [&, to](IdSource&) { return Command{SetTrackPan{here.lead, to}}; }; };
  const auto alike = [](const ChangeSet& x, const ChangeSet& y) { return x.flags == y.flags && x.tracks == y.tracks && x.devices == y.devices && x.params == y.params; };
  std::vector<StoreEventKind> heard;
  ChangeSet changes;
  const ListenerId sub = there.store.subscribe([&](const StoreEvent& e) {
    heard.push_back(e.kind);
    changes = e.changes;
    CHECK(e.after == there.store.current());
    CHECK(e.before != e.after);
  });
  const auto both = [&](auto&& make) {
    REQUIRE(here.store.dispatch(make(here.store.ids())).ok());
    pq::Result<Applied> a = away(there.store, make);
    REQUIRE(a.ok());
    CHECK(there.store.takes(*a));
    REQUIRE(there.store.dispatchLate(std::move(a).value(), there.store.nextPlace()).ok());
    CHECK(*here.store.current() == *there.store.current());
    CHECK(here.store.ids().peek() == there.store.ids().peek());
    CHECK(here.labels() == there.labels());
    CHECK(alike(here.store.lastChanges(), there.store.lastChanges()));
  };
  both(track);
  CHECK(alike(changes, here.store.lastChanges()));
  both(pan(0.25f));
  CHECK(heard == std::vector{StoreEventKind::Dispatch, StoreEventKind::Dispatch});
  both(pan(0.25f));  // (it is there: no step, nobody hears of it)
  CHECK(heard.size() == 2);
  REQUIRE(here.store.undo());
  REQUIRE(there.store.undo());
  CHECK(*here.store.current() == *there.store.current());
  there.store.unsubscribe(sub);

  // Too late: another edit, an id that somebody drew, a gesture, another document. Nothing happens then.
  const auto stays = [&](const Applied& a) {
    const Snapshot is = there.store.current();
    const uint32_t id = there.store.ids().peek();
    const size_t steps = there.store.history().cursor();
    CHECK_FALSE(there.store.takes(a));
    CHECK_FALSE(there.store.dispatchLate(a, 1).ok());
    CHECK(there.store.current() == is);
    CHECK(there.store.ids().peek() == id);
    CHECK(there.store.history().cursor() == steps);
  };
  const pq::Result<Applied> a = away(there.store, track);
  REQUIRE(a.ok());
  REQUIRE(there.store.beginGesture("Turn").ok());
  stays(*a);
  REQUIRE(there.store.cancelGesture().ok());
  CHECK(there.store.takes(*a));  // (it left the document as it was)
  REQUIRE(there.store.dispatch(SetTrackPan{there.lead, 0.5f}).ok());
  stays(*a);
  REQUIRE(there.store.undo());
  CHECK(there.store.takes(*a));  // (an undo brings the very document back)
  (void)there.store.ids().track();
  stays(*a);
  const pq::Result<Applied> b = away(there.store, track);
  REQUIRE(b.ok());
  const Snapshot same = there.store.current();
  there.store.reset(std::make_shared<const Project>(*same));
  stays(*b);
  // One that the document refuses says so where it was made.
  CHECK_FALSE(away(there.store, [](IdSource&) { return Command{SetTrackPan{TrackId{999999}, 0.5f}}; }).ok());
}
