// GR.2 / GR.12 / GL.4 / GL.5: grooves in the document (docs/plans/BR14.md "GL.5": grooves work like tunings) — the
// project's named grooves (Project::grooves, the Master), the tracks' assignments (Inherit → parent group → Master,
// Main, Off), their commands, the section ops (add / replace with trimming, delete, the same section in several
// grooves, one layer), assigning several tracks in one step, new / copied / removed grooves, files.
// (The warps the grooves compile to, the recording's inverse and the MIDI export: test_region_groove.cpp.)

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "doc_fixture.h"
#include "edit_helpers.h"
#include "pq/document/automation_curve.h"
#include "pq/document/carry.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/region_groove.h"
#include "pq/document/serialize.h"
#include "../project_text.h"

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

std::vector<TickRange> rangesOf(const Project& p, GrooveId g) {
  std::vector<TickRange> out;
  for (const GrooveSection& r : findGroove(p, g)->sections) out.push_back(r.range);
  return out;
}

// A new empty groove (assigned to nothing).
GrooveId added(Fixture& f) {
  auto e = ops::newGroove(f.doc(), f.store.ids(), nullptr, {});
  must(f.store, e);
  return e->grooves.at(0);
}

}  // namespace

TEST_CASE("GL.5 a new project: one Master groove, disabled and empty; every track inherits it") {
  Fixture f;
  REQUIRE(f.doc().grooves->size() == 1);
  const GrooveSlot* m = masterGrooveOf(f.doc());
  REQUIRE(m != nullptr);
  CHECK(m->name == "Master");
  CHECK_FALSE(m->enabled);
  CHECK(m->sections.empty());
  for (const TrackId t : {f.lead, f.drums, f.kick, f.bass, f.reverb, f.master}) {
    CHECK(findTrackPtr(f.doc(), t)->groove == GrooveAssignment::inherit());
    CHECK(trackGroove(f.doc(), t) == m);
  }
  CHECK(grooveUsers(f.doc(), m->id).size() == 6);
  // The Master cannot be removed.
  CHECK_FALSE(f.store.dispatch(RemoveGroove{m->id}).ok());
  CHECK_FALSE(ops::removeGroove(f.doc(), m->id).ok());
}

TEST_CASE("GL.5 assignments: Inherit through the parent group, Main, Off (inherited too); several tracks in one step") {
  Fixture f;
  const GrooveId a = added(f), b = added(f);
  CHECK(findGroove(f.doc(), a)->name == "Groove A");
  CHECK(findGroove(f.doc(), b)->name == "Groove B");
  CHECK(findGroove(f.doc(), a)->enabled);
  // The group: its member follows it.
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.drums}, GrooveAssignment::mainGroove(a)));
  CHECK(trackGroove(f.doc(), f.drums)->id == a);
  CHECK(trackGroove(f.doc(), f.kick)->id == a);
  CHECK(trackGroove(f.doc(), f.lead)->id == f.doc().masterGroove);
  // Off on the group: its inheriting member is straight; a member's own Main wins.
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.drums}, GrooveAssignment::off()));
  CHECK(trackGroove(f.doc(), f.kick) == nullptr);
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.kick}, GrooveAssignment::mainGroove(b)));
  CHECK(trackGroove(f.doc(), f.kick)->id == b);
  // Several selected tracks (any kinds) in ONE undo step.
  const size_t h0 = f.store.history().cursor();
  auto e = ops::assignGroove(f.doc(), std::vector<TrackId>{f.lead, f.bass, f.reverb, f.master}, GrooveAssignment::mainGroove(a));
  must(f.store, e);
  CHECK(f.store.history().cursor() == h0 + 1);
  CHECK(e->tracks.size() == 4);
  for (const TrackId t : {f.lead, f.bass, f.reverb, f.master}) CHECK(trackGroove(f.doc(), t)->id == a);
  CHECK(grooveUsers(f.doc(), a) == std::vector<TrackId>{f.lead, f.bass, f.reverb, f.master});
  // A groove in use cannot be removed by the command; the op sends its tracks back to Inherit first.
  CHECK_FALSE(f.store.dispatch(RemoveGroove{a}).ok());
  must(f.store, ops::removeGroove(f.doc(), a));
  CHECK(findGroove(f.doc(), a) == nullptr);
  CHECK(findTrackPtr(f.doc(), f.lead)->groove == GrooveAssignment::inherit());
  CHECK(trackGroove(f.doc(), f.lead)->id == f.doc().masterGroove);
  // An unknown groove is refused.
  CHECK_FALSE(ops::assignGroove(f.doc(), std::vector<TrackId>{f.lead}, GrooveAssignment::mainGroove(GrooveId{9999})).ok());
  CHECK_FALSE(f.store.dispatch(SetTrackGroove{f.lead, GrooveAssignment::mainGroove(GrooveId{9999})}).ok());
}

TEST_CASE("GL.5 new groove, independent copy, enable") {
  Fixture f;
  // A copy of the Master (with a section) on Lead and Bass: a new named groove, enabled, assigned in one step.
  const GrooveId m = f.doc().masterGroove;
  must(f.store, ops::addGrooveSection(f.doc(), m, GrooveSection{{0, 2 * P}, beatOf(swing8())}));
  CHECK(masterGrooveOf(f.doc())->enabled);  // DF.1: a section added switches the groove on
  must(f.store, ops::setGrooveEnabled(f.doc(), m, false));
  CHECK_FALSE(masterGrooveOf(f.doc())->enabled);
  const size_t h0 = f.store.history().cursor();
  auto e = ops::newGroove(f.doc(), f.store.ids(), masterGrooveOf(f.doc()), std::vector<TrackId>{f.lead, f.bass}, "Paste Groove Copy");
  must(f.store, e);
  CHECK(f.store.history().cursor() == h0 + 1);
  const GrooveId c = e->grooves.at(0);
  const GrooveSlot& copy = *findGroove(f.doc(), c);
  CHECK(copy.name == "Groove A");
  CHECK(copy.enabled);
  CHECK(copy.sections == masterGrooveOf(f.doc())->sections);
  CHECK(trackGroove(f.doc(), f.lead)->id == c);
  CHECK(trackGroove(f.doc(), f.bass)->id == c);
  // Independent: editing the copy leaves the Master.
  must(f.store, ops::deleteGrooveSection(f.doc(), c, 0));
  CHECK(findGroove(f.doc(), c)->sections.empty());
  CHECK(masterGrooveOf(f.doc())->sections.size() == 1);
  // A copy of a named groove is named after it.
  auto e2 = ops::newGroove(f.doc(), f.store.ids(), findGroove(f.doc(), c), {});
  must(f.store, e2);
  CHECK(findGroove(f.doc(), e2->grooves.at(0))->name == "Groove A Copy");
  // Enable: one step, only what plays changes (Sequence); a rename is Meta.
  must(f.store, ops::setGrooveEnabled(f.doc(), m, true));
  CHECK(masterGrooveOf(f.doc())->enabled);
  CHECK(f.store.lastChanges().has(kChangeSequence));
  GrooveSlot renamed = *masterGrooveOf(f.doc());
  renamed.name = "Song";
  REQUIRE(f.store.dispatch(SetGroove{renamed}).ok());
  CHECK(f.store.lastChanges().has(kChangeMeta));
  CHECK_FALSE(f.store.lastChanges().has(kChangeSequence));
}

TEST_CASE("GR.2 / GL.5 addGrooveSection: snapped to whole periods, trimming in phase within the groove, delete") {
  Fixture f;
  const GrooveId g = added(f), h = added(f);
  auto sections = [&]() -> const std::vector<GrooveSection>& { return findGroove(f.doc(), g)->sections; };
  // Snapped: 3.4 periods → 3, 0.2 → 1.
  must(f.store, ops::addGrooveSection(f.doc(), g, GrooveSection{{0, 34 * P / 10}, beatOf(swing8())}));
  REQUIRE(sections().size() == 1);
  CHECK(sections()[0].range == TickRange{0, 3 * P});
  must(f.store, ops::addGrooveSection(f.doc(), g, GrooveSection{{10 * P, 10 * P + P / 5}, beatOf(swing8())}));
  CHECK(rangesOf(f.doc(), g).back() == TickRange{10 * P, 11 * P});
  // Another groove is untouched by an overlapping section.
  must(f.store, ops::addGrooveSection(f.doc(), h, GrooveSection{{0, 8 * P}, beatOf(swing8())}));
  CHECK(sections().size() == 2);
  // A 2-beat groove over [P/2, 9P/2): [0, 3P) keeps nothing before P/2 (no whole cycle), [10P, 11P) is untouched.
  Groove two = grooveSwing(grooveDivide(2 * P, 4), 0.25);
  must(f.store, ops::addGrooveSection(f.doc(), g, GrooveSection{{P / 2, 9 * P / 2}, barOf(two), true}));
  REQUIRE(sections().size() == 2);
  CHECK(sections()[0].range == TickRange{P / 2, 9 * P / 2});
  CHECK(sections()[0].warpsAutomation);  // GR.15: asked for; without: off
  CHECK_FALSE(sections()[1].warpsAutomation);
  CHECK(sections()[1].range == TickRange{10 * P, 11 * P});
  // Split in phase: a 2-beat section [5P, 7P) over h's [0, 8P) keeps [0, 5P) and [7P, 8P).
  must(f.store, ops::addGrooveSection(f.doc(), h, GrooveSection{{5 * P, 6 * P}, barOf(two)}));
  CHECK(rangesOf(f.doc(), h) == std::vector<TickRange>{{0, 5 * P}, {5 * P, 7 * P}, {7 * P, 8 * P}});
  // A cut cycle is dropped.
  must(f.store, ops::addGrooveSection(f.doc(), h, GrooveSection{{5 * P / 2, 9 * P / 2}, barOf(two)}));
  CHECK(rangesOf(f.doc(), h) == std::vector<TickRange>{{0, 2 * P}, {5 * P / 2, 9 * P / 2}, {5 * P, 7 * P}, {7 * P, 8 * P}});
  // Errors: no layer, a negative start, no such groove.
  CHECK_FALSE(ops::addGrooveSection(f.doc(), g, GrooveSection{{0, P}, GrooveLayers{}}).ok());
  CHECK_FALSE(ops::addGrooveSection(f.doc(), g, GrooveSection{{-P, P}, beatOf(swing8())}).ok());
  CHECK_FALSE(ops::addGrooveSection(f.doc(), GrooveId{9999}, GrooveSection{{0, P}, beatOf(swing8())}).ok());
  // Delete.
  must(f.store, ops::deleteGrooveSection(f.doc(), g, 10 * P));
  CHECK(rangesOf(f.doc(), g) == std::vector<TickRange>{{P / 2, 9 * P / 2}});
  CHECK_FALSE(ops::deleteGrooveSection(f.doc(), g, 10 * P).ok());
  // The command refuses what the op would never make.
  GrooveSlot bad = *findGroove(f.doc(), g);
  bad.sections = {GrooveSection{{0, 3 * P / 2}, beatOf(swing8())}};  // not whole
  CHECK_FALSE(f.store.dispatch(SetGroove{bad}).ok());
  bad.sections = {GrooveSection{{0, 2 * P}, beatOf(swing8())}, GrooveSection{{P, 2 * P}, beatOf(swing8())}};  // overlap
  CHECK_FALSE(f.store.dispatch(SetGroove{bad}).ok());
  bad.id = GrooveId{9999};
  bad.sections.clear();
  CHECK_FALSE(f.store.dispatch(SetGroove{bad}).ok());  // unknown
}

TEST_CASE("GR.12 / GL.5 setGrooveSections: the same section in several grooves in one step; replacing removes the old ones") {
  Fixture f;
  const std::vector<GrooveId> both{added(f), added(f)};
  const GrooveSection tmpl{{2 * P, 6 * P}, beatOf(swing8())};
  const size_t before = f.store.history().cursor();
  must(f.store, ops::setGrooveSections(f.doc(), both, std::nullopt, tmpl, "Groove Section"));
  CHECK(f.store.history().cursor() == before + 1);  // one step for both grooves
  for (const GrooveId g : both) CHECK(rangesOf(f.doc(), g) == std::vector<TickRange>{{2 * P, 6 * P}});
  auto again = ops::setGrooveSections(f.doc(), both, 2 * P, tmpl, "Groove Section");
  REQUIRE(again.ok());
  CHECK(again->empty());
  // Replaced by a shorter two-beat section: the old [2P, 6P) goes entirely.
  const GrooveSection shorter{{2 * P, 4 * P}, barOf(grooveSwing(grooveDivide(2 * P, 4), 0.25)), true};
  must(f.store, ops::setGrooveSections(f.doc(), both, 2 * P, shorter, "Groove Period"));
  for (const GrooveId g : both) {
    CHECK(rangesOf(f.doc(), g) == std::vector<TickRange>{{2 * P, 4 * P}});
    CHECK(findGroove(f.doc(), g)->sections[0].warpsAutomation);
  }
  CHECK_FALSE(ops::setGrooveSections(f.doc(), std::vector<GrooveId>{GrooveId{9999}}, std::nullopt, tmpl, "Groove").ok());
}

TEST_CASE("GL.4 / GL.5 setGrooveLayer: one layer of the section of several grooves in one step; re-snapped; a ÷1 layer goes off") {
  Fixture f;
  const std::vector<GrooveId> both{added(f), added(f)};
  const Ticks bar = 4 * P;
  must(f.store, ops::setGrooveSections(f.doc(), both, std::nullopt, GrooveSection{{0, 8 * P}, beatOf(swing8())}, "Groove"));
  auto sectionOf = [&](GrooveId g) -> const GrooveSection& {
    REQUIRE_FALSE(findGroove(f.doc(), g)->sections.empty());
    return findGroove(f.doc(), g)->sections.front();
  };
  // The bar layer comes on (a 1L 3s over a bar: GL.6, its 4 beats are the beat layer's) in both in ONE step; the beat
  // layer and the range are kept.
  const Groove mos = grooveSetMos(grooveDivide(bar, 4), 1, 3);
  const size_t h0 = f.store.history().cursor();
  must(f.store, ops::setGrooveLayer(f.doc(), both, sectionOf(both[0]), GrooveLayer::Bar, mos, "Groove MOS"));
  CHECK(f.store.history().cursor() == h0 + 1);
  for (const GrooveId g : both) {
    CHECK(sectionOf(g).groove.bar == normalizeGroove(mos));
    CHECK(sectionOf(g).groove.beat == normalizeGroove(swing8()));
    CHECK(sectionOf(g).range == TickRange{0, 8 * P});
  }
  auto same = ops::setGrooveLayer(f.doc(), both, sectionOf(both[0]), GrooveLayer::Bar, mos, "Groove MOS");
  REQUIRE(same.ok());
  CHECK(same->empty());
  // A new period re-snaps the range to whole section periods: 8P over a 4-bar (16P) layer → one cycle. GL.6: the beat
  // layer nests in the bar layer's 4 beats, now a bar each (its controls kept).
  must(f.store, ops::setGrooveLayer(f.doc(), both, sectionOf(both[0]), GrooveLayer::Bar, grooveSetPeriod(mos, 4 * bar), "Groove Period"));
  for (const GrooveId g : both) CHECK(sectionOf(g).range == TickRange{0, 4 * bar});
  CHECK(sectionOf(both[0]).groove.beat == grooveSetPeriod(swing8(), bar));
  // One division turns that layer off (the other stays); with no layer left the sections go.
  must(f.store, ops::setGrooveLayer(f.doc(), both, sectionOf(both[0]), GrooveLayer::Bar, grooveDivide(bar, 1), "Groove"));
  CHECK(sectionOf(both[0]).groove.bar.period == 0);
  CHECK(sectionOf(both[0]).groove.beat == grooveSetPeriod(swing8(), bar));
  must(f.store, ops::setGrooveLayer(f.doc(), both, sectionOf(both[0]), GrooveLayer::Beat, Groove{}, "Groove"));
  for (const GrooveId g : both) CHECK(rangesOf(f.doc(), g).empty());
  // A draft (not in the document): stored in every groove from its start; turning its only layer off stores nothing.
  const GrooveSection draft{{2 * P, 5 * P}, GrooveLayers{}};
  must(f.store, ops::setGrooveLayer(f.doc(), both, draft, GrooveLayer::Beat, swing8(), "Groove"));
  for (const GrooveId g : both) CHECK(rangesOf(f.doc(), g) == std::vector<TickRange>{{2 * P, 5 * P}});
  auto none = ops::setGrooveLayer(f.doc(), both, GrooveSection{{12 * P, 14 * P}, GrooveLayers{}}, GrooveLayer::Beat, Groove{}, "Groove");
  REQUIRE(none.ok());
  CHECK(none->empty());
}

TEST_CASE("GL.5 removing a track keeps the grooves; a removed group's members go with it") {
  Fixture f;
  const GrooveId g = added(f);
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.drums, f.lead}, GrooveAssignment::mainGroove(g)));
  must(f.store, ops::deleteTracks(f.doc(), std::vector<TrackId>{f.drums}));  // takes Kick with it
  CHECK(findGroove(f.doc(), g) != nullptr);
  CHECK(grooveUsers(f.doc(), g) == std::vector<TrackId>{f.lead});
}

TEST_CASE("GR.2 / GL.5 files: grooves and assignments round-trip; bad ones are refused; a file without grooves gets the Master") {
  Fixture f;
  Groove g = swing8();
  g.amount = 0.5f;
  // GM.1: every field of the generator form — a MOS with a rotation, a hardness, swing and a hand offset.
  const Groove m = grooveSetNode(grooveSwing(grooveSetRotation(grooveSetHardness(grooveSetMos(grooveDivide(4 * P, 8), 3, 5), 0.5), 2), 0.25), 3, 2 * P + 777);
  REQUIRE(m.offsets.size() == 7);
  const GrooveId a = added(f);
  GrooveSlot slot = *findGroove(f.doc(), a);
  slot.sections = {GrooveSection{{0, P}, beatOf(g)}, GrooveSection{{2 * P, 4 * P}, beatOf(swing8()), true},
                   GrooveSection{{4 * P, 12 * P}, GrooveLayers{m, grooveSetPeriod(g, P / 2)}}};  // GL.1: both layers (GL.6: the
                                                                                                  // beat one in m's 8ths)
  REQUIRE(f.store.dispatch(SetGroove{slot}).ok());
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.kick}, GrooveAssignment::mainGroove(a)));
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.bass}, GrooveAssignment::off()));
  must(f.store, ops::setGrooveEnabled(f.doc(), f.doc().masterGroove, true));
  auto text = pq::test::spaced(serializeProject(f.doc()));
  REQUIRE(text.ok());
  auto back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == f.doc());
  CHECK(pq::test::spaced(serializeProject(*back->project)).value() == *text);
  {  // GR.15: only the section that moves automation says so; a file without the key: off
    const size_t at = text->find("\"warpsAutomation\": true");
    REQUIRE(at != std::string::npos);
    CHECK(text->find("warpsAutomation", at + 20) == std::string::npos);
    const GrooveSlot* b = findGroove(*back->project, a);
    REQUIRE(b != nullptr);
    REQUIRE(b->sections.size() == 3);
    CHECK_FALSE(b->sections[0].warpsAutomation);
    CHECK(b->sections[1].warpsAutomation);
    CHECK_FALSE(b->sections[2].warpsAutomation);
  }
  auto bad = [&](const std::string& from, const std::string& to) {
    std::string t = *text;
    const size_t at = t.find(from);
    REQUIRE(at != std::string::npos);
    t.replace(at, from.size(), to);
    CHECK_FALSE(parseProject(t).ok());
  };
  bad("\"main\": " + std::to_string(a.value), "\"main\": 9999");       // an unknown groove
  bad("\"id\": " + std::to_string(kMasterGrooveId.value), "\"id\": " + std::to_string(kMasterGrooveId.value + 1));  // no Master
  bad("\"groove\": \"off\"", "\"groove\": \"none\"");
  bad("\"divisions\": 2", "\"divisions\": 0");
  bad("\"nL\": 3", "\"nL\": 4");  // a MOS that does not add up to the divisions
  bad("\"rotation\": 2", "\"rotation\": 8");
  bad("\"hardness\": 0.5", "\"hardness\": 1.5");
  bad("\"swing\": 0.25", "\"swing\": -2");
  bad("\"divisions\": 2", "\"divisions\": 2, \"nodes\": []");  // GM.1: nodes are derived, not stored
  bad("\"end\": " + std::to_string(4 * P), "\"end\": " + std::to_string(4 * P + 1));  // not whole periods
  // A new project's grooves (the Master alone, as made) are not written; a file without them gets that Master.
  {
    Fixture plain;
    auto s = serializeProject(plain.doc());
    REQUIRE(s.ok());
    CHECK(s->find("\"grooves\"") == std::string::npos);
    auto r = parseProject(*s);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    const GrooveSlot* ms = masterGrooveOf(*r->project);
    REQUIRE(ms != nullptr);
    CHECK(*ms == defaultMasterGroove());
    CHECK(*r->project == plain.doc());
  }
}

TEST_CASE("GU2.1 splitGrooves: a selection gets grooves no other track plays; what it edits never moves an unselected track") {
  Fixture f;
  GrooveSection sec;
  sec.range = {0, 4 * P};
  sec.groove = beatOf(swing8());
  // Two tracks on the disabled Master: one new groove for both, the others stay.
  const std::vector<TrackId> two{f.lead, f.bass};
  auto s = ops::splitGrooves(f.doc(), f.store.ids(), two);
  REQUIRE(s.ok());
  REQUIRE(s->grooves.size() == 1);
  CHECK_FALSE(s->commands.empty());
  const size_t h0 = f.store.history().cursor();
  must(f.store, ops::withGrooveSplit(f.store.current(), *s, [&](const Project& p) { return ops::addGrooveSection(p, s->grooves[0], sec); }));
  CHECK(f.store.history().cursor() == h0 + 1);  // one undo step
  CHECK(trackGroove(f.doc(), f.lead)->id == s->grooves[0]);
  CHECK(trackGroove(f.doc(), f.bass)->id == s->grooves[0]);
  CHECK(trackGroove(f.doc(), f.lead)->sections.size() == 1);
  CHECK(trackGroove(f.doc(), f.drums)->id == f.doc().masterGroove);
  CHECK(masterGrooveOf(f.doc())->sections.empty());
  CHECK_FALSE(masterGrooveOf(f.doc())->enabled);
  // Both selected again: the groove is theirs alone, nothing to split.
  auto again = ops::splitGrooves(f.doc(), f.store.ids(), two);
  REQUIRE(again.ok());
  CHECK(again->commands.empty());
  CHECK(again->grooves == s->grooves);
  // One of them alone: its own copy, sections included; the other keeps what it plays.
  auto one = ops::splitGrooves(f.doc(), f.store.ids(), std::vector<TrackId>{f.bass});
  REQUIRE(one.ok());
  REQUIRE(one->grooves.size() == 1);
  CHECK(one->grooves[0] != s->grooves[0]);
  must(f.store, ops::withGrooveSplit(f.store.current(), *one, [&](const Project& p) { return ops::clearGrooveRange(p, one->grooves, {0, 2 * P}); }));
  CHECK(rangesOf(f.doc(), one->grooves[0]) == std::vector<TickRange>{{2 * P, 4 * P}});
  CHECK(rangesOf(f.doc(), s->grooves[0]) == std::vector<TickRange>{{0, 4 * P}});
  CHECK(trackGroove(f.doc(), f.bass)->id == one->grooves[0]);
  // One undo takes the copy and the edit back.
  REQUIRE(f.store.undo());
  CHECK(trackGroove(f.doc(), f.bass)->id == s->grooves[0]);
}

TEST_CASE("GU2.1 splitGrooves: a track that is Off gets a groove; an enabled Master is copied, not edited") {
  Fixture f;
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.lead}, GrooveAssignment::off()));
  auto off = ops::splitGrooves(f.doc(), f.store.ids(), std::vector<TrackId>{f.lead});
  REQUIRE(off.ok());
  REQUIRE(off->grooves.size() == 1);
  GrooveSection sec;
  sec.range = {0, 4 * P};
  sec.groove = beatOf(swing8());
  must(f.store, ops::addGrooveSection(f.doc(), f.doc().masterGroove, sec));
  must(f.store, ops::setGrooveEnabled(f.doc(), f.doc().masterGroove, true));
  auto s = ops::splitGrooves(f.doc(), f.store.ids(), std::vector<TrackId>{f.bass});
  REQUIRE(s.ok());
  REQUIRE(s->grooves.size() == 1);
  CHECK(s->grooves[0] != f.doc().masterGroove);
  must(f.store, ops::withGrooveSplit(f.store.current(), *s, [&](const Project& p) { return ops::clearGrooveRange(p, s->grooves, {0, P}); }));
  CHECK(rangesOf(f.doc(), s->grooves[0]) == std::vector<TickRange>{{P, 4 * P}});  // the copy had the Master's section
  CHECK(rangesOf(f.doc(), f.doc().masterGroove) == std::vector<TickRange>{{0, 4 * P}});
}

TEST_CASE("GU2.1 clearGrooveRange: cuts the range out of every groove, keeps both sides; a straight range is no edit") {
  Fixture f;
  const GrooveId a = added(f);
  GrooveSection sec;
  sec.range = {0, 8 * P};
  sec.groove = beatOf(swing8());
  must(f.store, ops::addGrooveSection(f.doc(), a, sec));
  const std::vector<GrooveId> self{a};
  must(f.store, ops::clearGrooveRange(f.doc(), self, {2 * P, 4 * P}));
  CHECK(rangesOf(f.doc(), a) == std::vector<TickRange>{{0, 2 * P}, {4 * P, 8 * P}});
  auto none = ops::clearGrooveRange(f.doc(), self, {2 * P, 4 * P});
  CHECK((!none.ok() || none->empty()));
}

TEST_CASE("GU2.1 setGrooveAutomation: draws over one range only; the groove's other sections hold their value; a fader there still works; emptied = gone") {
  Fixture f;
  const GrooveId a = added(f);
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.lead}, GrooveAssignment::mainGroove(a)));
  GrooveSection one, two;
  one.range = {0, 4 * P};
  one.groove = beatOf(grooveSwing(grooveDivide(P, 2), 0.2));
  two.range = {8 * P, 12 * P};
  two.groove = beatOf(grooveSwing(grooveDivide(P, 2), 0.3));
  must(f.store, ops::addGrooveSection(f.doc(), a, one));
  must(f.store, ops::addGrooveSection(f.doc(), a, two));
  const std::vector<GrooveId> self{a};
  std::vector<Breakpoint> pts(2);
  pts[0].tick = 0;
  pts[0].value = 0.0f;
  pts[1].tick = 3 * P;
  pts[1].value = 0.3f;
  must(f.store, ops::setGrooveAutomation(f.doc(), f.store.ids(), self, ParamKind::GrooveSwing, GrooveLayer::Beat, {0, 4 * P}, pts));
  auto swingAt = [&](const GrooveSection& s, Ticks t) { return static_cast<double>(grooveLayersAt(s.groove, grooveLanes(f.doc(), a), t).beat.swing); };
  auto sec = [&](size_t i) { return findGroove(f.doc(), a)->sections.at(i); };
  REQUIRE(grooveLanes(f.doc(), a).size() == 1);
  CHECK(swingAt(sec(0), 0) == doctest::Approx(0.0));
  CHECK(swingAt(sec(0), 2 * P) == doctest::Approx(0.2));
  for (Ticks t = 8 * P; t < 12 * P; t += P) CHECK(swingAt(sec(1), t) == doctest::Approx(0.3));
  // Another value set on the second section: heard there (the lane is flat there), the drawn curve stays.
  const Groove louder = grooveSwing(grooveDivide(P, 2), 0.45);
  auto e = ops::setGrooveLayer(f.doc(), self, sec(1), GrooveLayer::Beat, louder, "Swing");
  REQUIRE(e.ok());
  ops::holdGrooveAutomation(f.doc(), f.store.ids(), self, GrooveLayer::Beat, {8 * P, 12 * P}, louder, *e);
  must(f.store, e);
  CHECK(swingAt(sec(1), 8 * P) == doctest::Approx(0.45));
  CHECK(swingAt(sec(1), 11 * P) == doctest::Approx(0.45));
  CHECK(swingAt(sec(0), 3 * P) == doctest::Approx(0.3));
  // No points: the range plays its own value again and the lane goes.
  must(f.store, ops::setGrooveAutomation(f.doc(), f.store.ids(), self, ParamKind::GrooveSwing, GrooveLayer::Beat, {0, 4 * P}, {}));
  CHECK(grooveLanes(f.doc(), a).empty());
}

TEST_CASE("a copy of a groove has its over-time curves, as its own") {
  Fixture f;
  const GrooveId a = added(f);
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.lead}, GrooveAssignment::mainGroove(a)));
  GrooveSection s;
  s.range = {0, 8 * P};
  s.groove = beatOf(swing8());
  must(f.store, ops::addGrooveSection(f.doc(), a, s));
  const std::vector<GrooveId> self{a};
  must(f.store, ops::setGrooveAutomation(f.doc(), f.store.ids(), self, ParamKind::GrooveSwing, GrooveLayer::Beat, {0, 8 * P},
                                         std::vector<Breakpoint>{{0, 0.0f, 0.5f, {}}, {7 * P, 0.3f, 0.0f, {}}}));
  const std::vector<LanePtr> was = curvesOf(f.doc(), a);
  REQUIRE(was.size() == 1);
  const size_t h = f.store.history().cursor();
  auto e = ops::newGroove(f.doc(), f.store.ids(), findGroove(f.doc(), a), std::vector<TrackId>{f.bass}, "Duplicate Groove");
  must(f.store, e);
  CHECK(f.store.history().cursor() == h + 1);
  const GrooveId c = e->grooves.at(0);
  CHECK(equalCurves(curvesOf(f.doc(), c), was));
  // Independent: the copy's curve goes, the first one stays.
  const std::vector<GrooveId> copy{c};
  must(f.store, ops::setGrooveAutomation(f.doc(), f.store.ids(), copy, ParamKind::GrooveSwing, GrooveLayer::Beat, {0, 8 * P}, {}));
  CHECK(curvesOf(f.doc(), c).empty());
  CHECK(equalCurves(curvesOf(f.doc(), a), was));
}

TEST_CASE("grooveCurve: a range inside a bent ramp gives that part of the ramp; drawn elsewhere it plays the same") {
  Fixture f;
  const GrooveId a = added(f);
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.lead}, GrooveAssignment::mainGroove(a)));
  GrooveSection s;
  s.range = {0, 16 * P};
  s.groove = beatOf(grooveSwing(grooveDivide(P, 2), 0.2));
  must(f.store, ops::addGrooveSection(f.doc(), a, s));
  s.range = {32 * P, 36 * P};
  must(f.store, ops::addGrooveSection(f.doc(), a, s));
  const std::vector<GrooveId> self{a};
  must(f.store, ops::setGrooveAutomation(f.doc(), f.store.ids(), self, ParamKind::GrooveSwing, GrooveLayer::Beat, {0, 16 * P},
                                         std::vector<Breakpoint>{{0, 0.0f, 0.5f, {}}, {15 * P, 0.6f, 0.0f, {}}}));
  auto at = [&](Ticks t) { return automationValueAt(curvesOf(f.doc(), a).at(0)->points, t); };
  const GrooveSection first = findGroove(f.doc(), a)->sections.at(0), last = findGroove(f.doc(), a)->sections.at(1);
  std::vector<double> was;
  for (Ticks t = 4 * P; t < 8 * P; t += P / 2) was.push_back(at(t));
  REQUIRE(was.back() > was.front() + 0.01);
  std::vector<Breakpoint> part = ops::grooveCurve(f.doc(), a, ParamKind::GrooveSwing, GrooveLayer::Beat, first, {4 * P, 8 * P});
  REQUIRE(part.size() == 2);  // (no point of the lane lies in there)
  CHECK(part[0].curve != 0.0f);
  // Where the lane says what the section says, or there is none: nothing to take along.
  CHECK(ops::grooveCurve(f.doc(), a, ParamKind::GrooveSwing, GrooveLayer::Beat, last, last.range).empty());
  CHECK(ops::grooveCurve(f.doc(), a, ParamKind::GrooveHardness, GrooveLayer::Beat, first, {4 * P, 8 * P}).empty());
  for (Breakpoint& b : part) b.tick += 28 * P;
  must(f.store, ops::setGrooveAutomation(f.doc(), f.store.ids(), self, ParamKind::GrooveSwing, GrooveLayer::Beat, last.range, part));
  for (size_t i = 0; i < was.size(); ++i) CHECK(at(32 * P + static_cast<Ticks>(i) * P / 2) == doctest::Approx(was[i]).epsilon(1e-4));
}

TEST_CASE("setGrooveAutomation: what a section plays beside the drawn range stays, also in the middle of a segment") {
  Fixture f;
  const GrooveId a = added(f);
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.lead}, GrooveAssignment::mainGroove(a)));
  GrooveSection s;
  s.range = {0, 16 * P};
  s.groove = beatOf(grooveSwing(grooveDivide(P, 2), 0.2));
  must(f.store, ops::addGrooveSection(f.doc(), a, s));
  const std::vector<GrooveId> self{a};
  must(f.store, ops::setGrooveAutomation(f.doc(), f.store.ids(), self, ParamKind::GrooveSwing, GrooveLayer::Beat, {0, 16 * P},
                                         std::vector<Breakpoint>{{0, 0.0f, 0.5f, {}}, {15 * P, 0.6f, 0.0f, {}}}));
  auto at = [&](Ticks t) { return automationValueAt(curvesOf(f.doc(), a).at(0)->points, t); };
  std::vector<double> was;
  for (Ticks t = 0; t < 16 * P; t += P / 2) was.push_back(at(t));
  must(f.store, ops::setGrooveAutomation(f.doc(), f.store.ids(), self, ParamKind::GrooveSwing, GrooveLayer::Beat, {4 * P, 8 * P},
                                         std::vector<Breakpoint>{{4 * P, 0.55f, 0.0f, {}}, {8 * P - 1, 0.05f, 0.0f, {}}}));
  CHECK(at(4 * P) == doctest::Approx(0.55));
  for (size_t i = 0; i < was.size(); ++i) {
    const Ticks t = static_cast<Ticks>(i) * P / 2;
    CAPTURE(i);
    if (t < 4 * P || t >= 8 * P) CHECK(at(t) == doctest::Approx(was[i]).epsilon(1e-4));
  }
}

TEST_CASE("setGrooveAutomation: emptying a range deletes nothing drawn elsewhere: a ramp to a point outside its section, points where no section is") {
  Fixture f;
  const GrooveId a = added(f);
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.lead}, GrooveAssignment::mainGroove(a)));
  GrooveSection s;
  s.range = {0, 8 * P};
  s.groove = beatOf(grooveSwing(grooveDivide(P, 2), 0.2));
  must(f.store, ops::addGrooveSection(f.doc(), a, s));
  const std::vector<GrooveId> self{a};
  const Snapshot start = f.store.current();
  const auto draw = [&](std::vector<Breakpoint> pts) {
    f.store.reset(start);
    auto l = std::make_shared<AutomationLane>();
    l->id = f.store.ids().lane();
    l->param = ParamRef::groove(ParamKind::GrooveSwing, a, GrooveLayer::Beat);
    for (Breakpoint& b : pts) b.id = f.store.ids().breakpoint();
    l->points = std::move(pts);
    REQUIRE(f.store.dispatch(AddAutomationLane{f.lead, l}).ok());
  };
  const auto clear = [&](TickRange r) {
    auto e = ops::setGrooveAutomation(f.doc(), f.store.ids(), self, ParamKind::GrooveSwing, GrooveLayer::Beat, r, {});
    REQUIRE(e.ok());
    if (!e->empty()) REQUIRE(f.store.dispatch(e->command).ok());
  };
  const auto at = [&](Ticks t) { return automationValueAt(curvesOf(f.doc(), a).at(0)->points, t); };
  // The ramp's last point is on the section's end, so outside it. Nothing in the range; then a point of the lane in it.
  draw({{0, 0.2f, 0.0f, {}}, {8 * P, 0.5f, 0.0f, {}}});
  clear({12 * P, 13 * P});
  REQUIRE(curvesOf(f.doc(), a).size() == 1);
  CHECK(at(4 * P) == doctest::Approx(0.35));
  draw({{0, 0.2f, 0.0f, {}}, {8 * P, 0.5f, 0.0f, {}}, {12 * P, 0.1f, 0.0f, {}}});
  clear({12 * P, 13 * P});
  REQUIRE(curvesOf(f.doc(), a).size() == 1);
  CHECK(at(4 * P) == doctest::Approx(0.35));
  // The section's own curve goes; what was drawn after it, where no section is yet, stays.
  draw({{0, 0.2f, 0.0f, {}}, {4 * P, 0.6f, 0.0f, {}}, {20 * P, 0.1f, 0.0f, {}}, {22 * P, 0.4f, 0.0f, {}}});
  clear({0, 8 * P});
  REQUIRE(curvesOf(f.doc(), a).size() == 1);
  CHECK(at(4 * P) == doctest::Approx(0.2));
  CHECK(at(21 * P) == doctest::Approx(0.25));
  // Nothing but the section's own value: gone.
  draw({{0, 0.2f, 0.0f, {}}, {4 * P, 0.6f, 0.0f, {}}});
  clear({0, 8 * P});
  CHECK(curvesOf(f.doc(), a).empty());
}

TEST_CASE("setGrooveLayerHeard: a curve that passes through the section moves along there; its neighbours, the other parameters and a layer switched off keep theirs") {
  Fixture f;
  const GrooveId a = added(f);
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.lead}, GrooveAssignment::mainGroove(a)));
  GrooveSection s;
  s.groove = beatOf(grooveSwing(grooveDivide(P, 2), 0.2));
  for (const Ticks t : {Ticks{0}, 4 * P, 8 * P}) {
    s.range = {t, t + 4 * P};
    must(f.store, ops::addGrooveSection(f.doc(), a, s));
  }
  const auto draw = [&](ParamKind k, std::vector<Breakpoint> pts) {
    auto l = std::make_shared<AutomationLane>();
    l->id = f.store.ids().lane();
    l->param = ParamRef::groove(k, a, GrooveLayer::Beat);
    for (Breakpoint& b : pts) b.id = f.store.ids().breakpoint();
    l->points = std::move(pts);
    REQUIRE(f.store.dispatch(AddAutomationLane{f.lead, l}).ok());
  };
  // No point of either lies in a section but the first.
  draw(ParamKind::GrooveSwing, {{0, 0.0f, 0.5f, {}}, {20 * P, 0.8f, 0.0f, {}}});
  draw(ParamKind::GrooveHardness, {{0, 0.0f, 0.0f, {}}, {20 * P, 1.0f, 0.0f, {}}});
  const auto points = [&](ParamKind k) {
    for (const AutomationLane* l : grooveLanes(f.doc(), a))
      if (l->param.kind == k) return l->points;
    return std::vector<Breakpoint>{};
  };
  const auto swingAt = [&](Ticks t) { return automationValueAt(points(ParamKind::GrooveSwing), t); };
  const std::vector<Breakpoint> hardness = points(ParamKind::GrooveHardness);
  std::vector<double> was;
  for (Ticks t = 0; t < 12 * P; t += P / 2) was.push_back(swingAt(t));
  const std::vector<GrooveId> self{a};
  const auto middle = [&](const Groove& g) {
    must(f.store, ops::setGrooveLayerHeard(f.doc(), f.store.ids(), self, findGroove(f.doc(), a)->sections.at(1), GrooveLayer::Beat, g, "Swing"));
  };
  middle(grooveSwing(grooveDivide(P, 2), 0.3));
  for (size_t i = 0; i < was.size(); ++i) {
    const Ticks t = static_cast<Ticks>(i) * P / 2;
    CAPTURE(i);
    CHECK(swingAt(t) == doctest::Approx(was[i] + (t >= 4 * P && t < 8 * P ? 0.1 : 0.0)).epsilon(1e-3));
  }
  CHECK(points(ParamKind::GrooveHardness) == hardness);
  // Again: no more points than before.
  const size_t n = points(ParamKind::GrooveSwing).size();
  middle(grooveSwing(grooveDivide(P, 2), 0.35));
  CHECK(points(ParamKind::GrooveSwing).size() == n);
  // The layer off (here the section goes with it): the curves stay for when it comes back.
  const std::vector<Breakpoint> swing = points(ParamKind::GrooveSwing);
  middle(Groove{});
  CHECK(findGroove(f.doc(), a)->sections.size() == 2);
  CHECK(points(ParamKind::GrooveSwing) == swing);
  CHECK(points(ParamKind::GrooveHardness) == hardness);
}

TEST_CASE("setGrooveLayerHeard: a section that a new layer makes longer is heard as set to its end") {
  Fixture f;
  const GrooveId a = added(f);
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.lead}, GrooveAssignment::mainGroove(a)));
  GrooveSection s;
  s.range = {0, 3 * P};
  s.groove = beatOf(swing8());
  must(f.store, ops::addGrooveSection(f.doc(), a, s));
  auto l = std::make_shared<AutomationLane>();
  l->id = f.store.ids().lane();
  l->param = ParamRef::groove(ParamKind::GrooveSwing, a, GrooveLayer::Bar);
  l->points = {{40 * P, 0.5f, 0.0f, f.store.ids().breakpoint()}};
  REQUIRE(f.store.dispatch(AddAutomationLane{f.lead, l}).ok());
  const std::vector<GrooveId> self{a};
  must(f.store, ops::setGrooveLayerHeard(f.doc(), f.store.ids(), self, s, GrooveLayer::Bar, grooveSwing(grooveDivide(4 * P, 4), 0.1), "Swing"));
  const GrooveSection now = findGroove(f.doc(), a)->sections.at(0);
  REQUIRE(now.range == TickRange{0, 4 * P});
  for (Ticks t = 0; t < 4 * P; t += P / 2)
    CHECK(static_cast<double>(grooveLayersAt(now.groove, grooveLanes(f.doc(), a), t).bar.swing) == doctest::Approx(0.1).epsilon(1e-4));
}

TEST_CASE("GU3.1 files: a groove on a MOS at 1:1 comes back as it was, an Even one stays Even; neither moves a track") {
  Fixture f;
  const GrooveId a = added(f);
  GrooveSlot slot = *findGroove(f.doc(), a);
  slot.sections = {GrooveSection{{0, 4 * P}, beatOf(grooveStart(P, 7))}, GrooveSection{{4 * P, 8 * P}, beatOf(grooveDivide(P, 7))},
                   GrooveSection{{8 * P, 16 * P}, GrooveLayers{grooveStart(4 * P, 4), grooveStart(P, 3)}}};
  REQUIRE(f.store.dispatch(SetGroove{slot}).ok());
  must(f.store, ops::assignGroove(f.doc(), std::vector<TrackId>{f.kick}, GrooveAssignment::mainGroove(a)));
  const auto text = serializeProject(f.doc());
  REQUIRE(text.ok());
  const auto back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == f.doc());
  const GrooveSlot* g = findGroove(*back->project, a);
  REQUIRE(g != nullptr);
  CHECK(g->sections[0].groove.beat.mos == GrooveMos{4, 3, 0});
  CHECK_FALSE(g->sections[1].groove.beat.mos.on());
  CHECK(RegionWarps(*back->project).noteWarp(f.kick).identity());
}
