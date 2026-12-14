// GR.2 / GR.12: grooves in the document — Timeline::grooveRegions (the sections of the tracks' groove lanes), their
// command, the ops (add / replace with trimming, delete, the same section on several tracks), track removal, files.
// (The warps the sections compile to, the recording's inverse and the MIDI export: test_region_groove.cpp.)

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "doc_fixture.h"
#include "edit_helpers.h"
#include "pq/document/edit_ops.h"
#include "pq/document/serialize.h"

using namespace pq;
using namespace pq::doc;
using doctest_fixture::Fixture;
using edit_test::commit;

namespace {

constexpr Ticks P = kPpq;  // a one-beat groove

// Straight 8ths swung to the triplet: P/2 plays at 2P/3.
Groove swing8() { return grooveSwing(grooveDivide(P, 2), 1.0 / 3.0); }
// GL.1: a section's layers with one groove in the beat / the bar layer.
GrooveLayers beatOf(const Groove& g) { return GrooveLayers{Groove{}, g}; }
GrooveLayers barOf(const Groove& g) { return GrooveLayers{g, Groove{}}; }

void must(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  commit(s, e);
}

std::vector<TickRange> rangesOf(const Project& p, TrackId t) {
  std::vector<TickRange> out;
  for (const GrooveRegion& r : p.timeline->grooveRegions)
    if (r.target == t) out.push_back(r.range);
  return out;
}

}  // namespace

TEST_CASE("GR.2 addGrooveRegion: snapped to whole periods, trimming per track in phase, delete") {
  Fixture f;
  auto regions = [&]() -> const std::vector<GrooveRegion>& { return f.doc().timeline->grooveRegions; };
  // Snapped: 3.4 periods → 3, 0.2 → 1.
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{0, 34 * P / 10}, beatOf(swing8()), f.lead}));
  REQUIRE(regions().size() == 1);
  CHECK(regions()[0].range == TickRange{0, 3 * P});
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{10 * P, 10 * P + P / 5}, beatOf(swing8()), f.lead}));
  CHECK(rangesOf(f.doc(), f.lead).back() == TickRange{10 * P, 11 * P});
  // Another track's lane is untouched by an overlapping section.
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{0, 8 * P}, beatOf(swing8()), f.bass}));
  CHECK(regions().size() == 3);
  // A 2-beat groove over Lead [P/2, P/2 + 2·(2P)) = [P/2, 9P/2): Lead's [0, 3P) keeps nothing before P/2 (no whole
  // cycle), its [10P, 11P) is untouched.
  Groove two = grooveSwing(grooveDivide(2 * P, 4), 0.25);
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{P / 2, 9 * P / 2}, barOf(two), f.lead, false}));
  std::vector<GrooveRegion> lead;
  for (const GrooveRegion& r : regions())
    if (r.target == f.lead) lead.push_back(r);
  REQUIRE(lead.size() == 2);
  CHECK(lead[0].range == TickRange{P / 2, 9 * P / 2});
  CHECK_FALSE(lead[0].warpsAutomation);
  CHECK(lead[1].range == TickRange{10 * P, 11 * P});
  // Split in phase: a 2-beat section [5P, 7P) over Bass's [0, 8P) keeps [0, 5P) and [7P, 8P).
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{5 * P, 6 * P}, barOf(two), f.bass}));  // 2-beat: [5P, 7P)
  CHECK(rangesOf(f.doc(), f.bass) == std::vector<TickRange>{{0, 5 * P}, {5 * P, 7 * P}, {7 * P, 8 * P}});
  // A cut cycle is dropped: a section starting mid-cycle of Bass's [0, 5P) keeps only its whole cycles before.
  must(f.store, ops::addGrooveRegion(f.doc(), GrooveRegion{{5 * P / 2, 9 * P / 2}, barOf(two), f.bass}));
  CHECK(rangesOf(f.doc(), f.bass) ==
        std::vector<TickRange>{{0, 2 * P}, {5 * P / 2, 9 * P / 2}, {5 * P, 7 * P}, {7 * P, 8 * P}});
  // Errors. GR.12: a section belongs to a track — no target (the old "Song") and an unknown one are refused.
  CHECK_FALSE(ops::addGrooveRegion(f.doc(), GrooveRegion{{0, P}, GrooveLayers{}, f.kick}).ok());
  CHECK_FALSE(ops::addGrooveRegion(f.doc(), GrooveRegion{{-P, P}, beatOf(swing8()), f.kick}).ok());
  CHECK_FALSE(ops::addGrooveRegion(f.doc(), GrooveRegion{{0, P}, beatOf(swing8()), TrackId{9999}}).ok());
  CHECK_FALSE(ops::addGrooveRegion(f.doc(), GrooveRegion{{0, P}, beatOf(swing8()), TrackId{}}).ok());
  // Any kind of track may carry sections: a group, a return, the master.
  for (const TrackId t : {f.drums, f.reverb, f.master}) CHECK(ops::addGrooveRegion(f.doc(), GrooveRegion{{0, P}, beatOf(swing8()), t}).ok());
  // Delete.
  must(f.store, ops::deleteGrooveRegion(f.doc(), f.lead, 10 * P));
  CHECK(std::none_of(regions().begin(), regions().end(), [&](const GrooveRegion& r) { return r.range.start == 10 * P; }));
  CHECK_FALSE(ops::deleteGrooveRegion(f.doc(), f.lead, 10 * P).ok());
  // The command refuses what the op would never make.
  CHECK_FALSE(f.store.dispatch(SetGrooveRegions{{GrooveRegion{{0, 3 * P / 2}, beatOf(swing8()), f.kick}}}).ok());  // not whole
  CHECK_FALSE(f.store.dispatch(SetGrooveRegions{{GrooveRegion{{0, 2 * P}, beatOf(swing8()), f.kick},
                                                 GrooveRegion{{P, 2 * P}, beatOf(swing8()), f.kick}}}).ok());  // overlap
  CHECK_FALSE(f.store.dispatch(SetGrooveRegions{{GrooveRegion{{0, P}, beatOf(swing8()), TrackId{}}}}).ok());      // no track
  CHECK_FALSE(f.store.dispatch(SetGrooveRegions{{GrooveRegion{{0, P}, beatOf(swing8()), TrackId{9999}}}}).ok());  // unknown
}

TEST_CASE("GR.12 setGrooveSections: the same section on several tracks in one step; replacing removes the old ones") {
  Fixture f;
  const std::vector<TrackId> both{f.lead, f.bass};
  GrooveRegion tmpl{{2 * P, 6 * P}, beatOf(swing8()), TrackId{}};  // (the template's target is ignored)
  const size_t before = f.store.history().cursor();
  must(f.store, ops::setGrooveSections(f.doc(), {}, 0, tmpl, both, "Groove Region"));
  CHECK(f.store.history().cursor() == before + 1);  // one step for both tracks
  CHECK(rangesOf(f.doc(), f.lead) == std::vector<TickRange>{{2 * P, 6 * P}});
  CHECK(rangesOf(f.doc(), f.bass) == std::vector<TickRange>{{2 * P, 6 * P}});
  // The same again: nothing to do.
  auto again = ops::setGrooveSections(f.doc(), both, 2 * P, tmpl, both, "Groove Region");
  REQUIRE(again.ok());
  CHECK(again->empty());
  // Replaced by a shorter two-beat section: the old [2P, 6P) goes entirely (no remainder kept after the new end).
  GrooveRegion shorter{{2 * P, 4 * P}, barOf(grooveSwing(grooveDivide(2 * P, 4), 0.25)), TrackId{}, false};
  must(f.store, ops::setGrooveSections(f.doc(), both, 2 * P, shorter, both, "Groove Period"));
  for (const TrackId t : both) {
    CHECK(rangesOf(f.doc(), t) == std::vector<TickRange>{{2 * P, 4 * P}});
    for (const GrooveRegion& r : f.doc().timeline->grooveRegions) {
      CHECK(grooveLayersPeriod(r.groove) == 2 * P);
      CHECK_FALSE(r.warpsAutomation);
    }
  }
  // Only the named tracks' sections at that start are removed; a refusal (an unknown track) changes nothing.
  must(f.store, ops::setGrooveSections(f.doc(), std::vector<TrackId>{f.lead}, 2 * P, tmpl, std::vector<TrackId>{f.lead}, "Groove"));
  CHECK(rangesOf(f.doc(), f.lead) == std::vector<TickRange>{{2 * P, 6 * P}});
  CHECK(rangesOf(f.doc(), f.bass) == std::vector<TickRange>{{2 * P, 4 * P}});
  CHECK_FALSE(ops::setGrooveSections(f.doc(), {}, 0, tmpl, std::vector<TrackId>{f.kick, TrackId{9999}}, "Groove").ok());
  CHECK_FALSE(ops::setGrooveSections(f.doc(), {}, 0, tmpl, std::vector<TrackId>{TrackId{}}, "Groove").ok());
}

TEST_CASE("GL.4 setGrooveLayer: one layer of the sections of several tracks in one step; re-snapped; a ÷1 layer goes off") {
  Fixture f;
  const std::vector<TrackId> both{f.lead, f.bass};
  const Ticks bar = 4 * P;
  must(f.store, ops::setGrooveSections(f.doc(), {}, 0, GrooveRegion{{0, 8 * P}, beatOf(swing8()), TrackId{}}, both, "Groove"));
  auto sectionOf = [&](TrackId t) -> const GrooveRegion& {
    for (const GrooveRegion& r : f.doc().timeline->grooveRegions)
      if (r.target == t) return r;
    FAIL("no section");
    return f.doc().timeline->grooveRegions.front();
  };
  // The bar layer comes on (a 3L 5s over a bar) on both tracks in ONE step; the beat layer and the range are kept (8P is
  // two whole bars).
  const Groove mos = grooveSetMos(grooveDivide(bar, 8), 3, 5);
  const size_t h0 = f.store.history().cursor();
  must(f.store, ops::setGrooveLayer(f.doc(), both, sectionOf(f.lead), GrooveLayer::Bar, mos, "Groove MOS"));
  CHECK(f.store.history().cursor() == h0 + 1);
  for (const TrackId t : both) {
    const GrooveRegion& r = sectionOf(t);
    CHECK(r.groove.bar == normalizeGroove(mos));
    CHECK(r.groove.beat == normalizeGroove(swing8()));
    CHECK(r.range == TickRange{0, 8 * P});
  }
  // The same again: an empty edit.
  auto same = ops::setGrooveLayer(f.doc(), both, sectionOf(f.lead), GrooveLayer::Bar, mos, "Groove MOS");
  REQUIRE(same.ok());
  CHECK(same->empty());
  // A new period re-snaps the range to whole section periods, one rule: 8P over a 4-bar (16P) layer → one cycle.
  must(f.store, ops::setGrooveLayer(f.doc(), both, sectionOf(f.lead), GrooveLayer::Bar, grooveSetPeriod(mos, 4 * bar), "Groove Period"));
  CHECK(sectionOf(f.lead).range == TickRange{0, 4 * bar});
  CHECK(sectionOf(f.bass).range == TickRange{0, 4 * bar});
  // One division turns that layer off (the other stays); with no layer left the sections go.
  must(f.store, ops::setGrooveLayer(f.doc(), both, sectionOf(f.lead), GrooveLayer::Bar, grooveDivide(bar, 1), "Groove"));
  CHECK(sectionOf(f.lead).groove.bar.period == 0);
  CHECK(sectionOf(f.lead).groove.beat == normalizeGroove(swing8()));
  must(f.store, ops::setGrooveLayer(f.doc(), both, sectionOf(f.lead), GrooveLayer::Beat, Groove{}, "Groove"));
  CHECK(rangesOf(f.doc(), f.lead).empty());
  CHECK(rangesOf(f.doc(), f.bass).empty());
  // A draft (not in the document): stored on every target from its start; turning its only layer off stores nothing.
  const GrooveRegion draft{{2 * P, 5 * P}, GrooveLayers{}, TrackId{}};
  must(f.store, ops::setGrooveLayer(f.doc(), both, draft, GrooveLayer::Beat, swing8(), "Groove"));
  CHECK(rangesOf(f.doc(), f.lead) == std::vector<TickRange>{{2 * P, 5 * P}});
  CHECK(rangesOf(f.doc(), f.bass) == std::vector<TickRange>{{2 * P, 5 * P}});
  auto none = ops::setGrooveLayer(f.doc(), both, GrooveRegion{{12 * P, 14 * P}, GrooveLayers{}, TrackId{}}, GrooveLayer::Beat, Groove{}, "Groove");
  REQUIRE(none.ok());
  CHECK(none->empty());
}

TEST_CASE("GR.2 removing a track or group drops its groove sections (one undo step)") {
  Fixture f;
  REQUIRE(f.store.dispatch(SetGrooveRegions{{GrooveRegion{{0, P}, beatOf(swing8()), f.kick},
                                             GrooveRegion{{0, P}, beatOf(swing8()), f.drums},
                                             GrooveRegion{{0, P}, beatOf(swing8()), f.lead},
                                             GrooveRegion{{0, P}, beatOf(swing8()), f.bass}}}).ok());
  must(f.store, ops::deleteTracks(f.doc(), std::vector<TrackId>{f.drums}));  // takes Kick with it
  const std::vector<GrooveRegion>& r = f.doc().timeline->grooveRegions;
  REQUIRE(r.size() == 2);
  CHECK(r[0].target == f.lead);  // sorted by (track, start)
  CHECK(r[1].target == f.bass);
  CHECK(f.store.lastChanges().has(kChangeSequence));
  REQUIRE(f.store.undo());
  CHECK(f.doc().timeline->grooveRegions.size() == 4);
}

TEST_CASE("GR.2 files: groove sections round-trip; bad ones are refused") {
  Fixture f;
  Groove g = swing8();
  g.amount = 0.5f;
  // GM.1: every field of the generator form — a MOS with a rotation, a hardness, swing and a hand offset.
  const Groove m = grooveSetNode(grooveSwing(grooveSetRotation(grooveSetHardness(grooveSetMos(grooveDivide(4 * P, 8), 3, 5), 0.5), 2), 0.25), 3, 2 * P + 777);
  REQUIRE(m.offsets.size() == 7);
  REQUIRE(f.store.dispatch(SetGrooveRegions{{GrooveRegion{{2 * P, 4 * P}, beatOf(swing8()), f.kick, false},
                                             GrooveRegion{{0, P}, beatOf(g), f.bass},
                                             GrooveRegion{{4 * P, 12 * P}, GrooveLayers{m, g}, f.bass}}}).ok());  // GL.1: both layers
  auto text = serializeProject(f.doc());
  REQUIRE(text.ok());
  auto back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == f.doc());
  CHECK(back->project->timeline->grooveRegions == f.doc().timeline->grooveRegions);
  CHECK(serializeProject(*back->project).value() == *text);
  // An unknown target, no target (GR.12: a section always names its track), an unnormalised groove: load errors.
  auto bad = [&](const std::string& from, const std::string& to) {
    std::string t = *text;
    const size_t at = t.find(from);
    REQUIRE(at != std::string::npos);
    t.replace(at, from.size(), to);
    CHECK_FALSE(parseProject(t).ok());
  };
  const std::string target = "\"target\": " + std::to_string(f.kick.value);
  bad(target, "\"target\": 9999");
  bad("\"divisions\": 2", "\"divisions\": 0");
  bad("\"nL\": 3", "\"nL\": 4");                    // a MOS that does not add up to the divisions
  bad("\"rotation\": 2", "\"rotation\": 8");
  bad("\"hardness\": 0.5", "\"hardness\": 1.5");
  bad("\"swing\": 0.25", "\"swing\": -2");
  bad("\"divisions\": 2", "\"divisions\": 2, \"nodes\": []");  // GM.1: nodes are derived, not stored
  {
    std::string t = *text;
    const size_t at = t.find(target);
    REQUIRE(at != std::string::npos);
    size_t end = at + target.size();
    REQUIRE(t[end] == ',');  // (another key follows: the JSON stays well-formed without this one)
    ++end;
    t.erase(at, end - at);
    auto r = parseProject(t);
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("target") != std::string::npos);
  }
  // A clip has no groove of its own any more: the key is not part of the format.
  {
    std::string t = *text;
    const std::string notes = "\"notes\":";
    const size_t at = t.find(notes);
    REQUIRE(at != std::string::npos);
    t.insert(at, "\"groove\": {\"period\": " + std::to_string(P) + ", \"divisions\": 2}, ");
    CHECK_FALSE(parseProject(t).ok());
  }
}
