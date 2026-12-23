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
