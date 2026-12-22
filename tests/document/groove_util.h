#pragma once

// GL.5 test helper: a track's OWN groove — a named groove holding `sections` (enabled), assigned to the track (Main),
// made or replaced in one step. Reproduces the pre-GL.5 "sections of one track" setups in the tests that exercise
// warps, the drum sequencer, recording, export and the views on one track's groove.

#include <string>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include "pq/document/edit_notes.h"
#include "pq/document/store.h"

namespace groove_test {

// One section from a range and its layers (GL.1).
inline pq::doc::GrooveSection section(pq::TickRange r, pq::doc::GrooveLayers l, bool warpsAutomation = true) {
  return pq::doc::GrooveSection{r, std::move(l), warpsAutomation};
}

// `t`'s own groove (a Main assignment of its own, not the Master), made, enabled and assigned when it has none; its
// sections as they are. Returns its id.
inline pq::doc::GrooveId ownGroove(pq::doc::DocumentStore& st, pq::doc::TrackId t) {
  using namespace pq::doc;
  const Track* track = findTrackPtr(*st.current(), t);
  REQUIRE(track != nullptr);
  if (track->groove.mode == GrooveMode::Main && track->groove.main != st.current()->masterGroove) return track->groove.main;
  auto e = ops::newGroove(*st.current(), st.ids(), nullptr, std::vector<TrackId>{t});
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(st.dispatch(e->command).ok());
  return e->grooves.at(0);
}

// The groove `t` uses through a Main assignment of its own ("<track> Groove"), else a new one; its sections set to
// `sections` (sorted, snapped by the slot check: they must already be whole periods) and enabled. Returns its id.
inline pq::doc::GrooveId trackGroove(pq::doc::DocumentStore& st, pq::doc::TrackId t, std::vector<pq::doc::GrooveSection> sections) {
  using namespace pq::doc;
  const Project& p = *st.current();
  const Track* track = findTrackPtr(p, t);
  REQUIRE(track != nullptr);
  const std::string name = track->name;
  GrooveId id;
  if (track->groove.mode == GrooveMode::Main && track->groove.main != p.masterGroove) id = track->groove.main;
  if (!id.valid()) {
    auto e = ops::newGroove(p, st.ids(), nullptr, std::vector<TrackId>{t});
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    id = e->grooves.at(0);
  }
  GrooveSlot g = *findGroove(*st.current(), id);
  g.name = name + " Groove";
  g.enabled = true;
  g.sections = std::move(sections);
  const pq::Status s = st.dispatch(SetGroove{std::move(g)});
  REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
  return id;
}

}  // namespace groove_test
