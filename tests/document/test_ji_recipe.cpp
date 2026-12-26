// TW.2a: ScaleDef::recipe, what a just intonation scale was made from: it goes with the scale through commands, undo, the
// project file and .pqtuning, and falls away with any edit that makes the scale another one.

#include <doctest/doctest.h>

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "doc_fixture.h"
#include "pq/document/library_files.h"
#include "pq/document/serialize.h"
#include "pq/tuning/ji_generate.h"

using namespace pq::doc;
using doctest_fixture::Fixture;
using pq::tuning::JiKind;
using pq::tuning::JiRecipe;

namespace {

template <class T>
T must(pq::Result<T> r) {
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  return std::move(r).value();
}

TuningDef defOf(const JiRecipe& r) {
  TuningDef d = must(makeScaleDef(must(pq::tuning::generateJi(r)), std::nullopt, 250.0));
  std::get<ScaleDef>(d.system).recipe = r;
  return d;
}

// A primodal scale; the settings of the other kinds are not the defaults either.
JiRecipe fullRecipe() {
  JiRecipe r;
  r.kind = JiKind::Primodal;
  r.harmonics = {5, 11, true, true};
  r.primodal = {19, 9, 13, {21, 34}};
  r.fifths = {12, 5};
  r.fiveLimit = pq::tuning::JiFiveLimit::Chromatic12;
  r.oddLimit = 11;
  r.ratios = {"1/1 \"half typed", pq::tuning::Rational(3, 1)};
  return r;
}

void dispatch(Fixture& f, Command c) {
  const pq::Status st = f.store.dispatch(std::move(c));
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
}

const TuningDef& def(const Fixture& f, TuningId id) { return findTuning(f.doc(), id)->def; }
bool hasRecipe(const TuningDef& d) { return d.scale() != nullptr && d.scale()->recipe.has_value(); }

}  // namespace

TEST_CASE("ji recipe: kept by a tuning, and undo and redo bring it back") {
  Fixture f;
  const TuningDef first = defOf(fullRecipe());
  JiRecipe r = fullRecipe();
  r.kind = JiKind::Harmonics;
  const TuningDef second = defOf(r);

  dispatch(f, SetTuningDef{f.t31, first});
  CHECK(def(f, f.t31) == first);
  REQUIRE(hasRecipe(def(f, f.t31)));
  dispatch(f, SetTuningDef{f.t31, second});
  CHECK(def(f, f.t31).scale()->recipe == std::optional<JiRecipe>(r));
  REQUIRE(f.store.undo());
  CHECK(def(f, f.t31) == first);
  REQUIRE(f.store.undo());
  CHECK(def(f, f.t31).edo() != nullptr);
  REQUIRE(f.store.redo());
  CHECK(def(f, f.t31) == first);

  const TuningId id = f.store.ids().tuning();
  dispatch(f, AddTuning{TuningSlot{id, "JI", Colour{0x112233}, first}});
  CHECK(def(f, id) == first);
}

TEST_CASE("ji recipe: the settings of another kind alone are an edit that changes no sound") {
  Fixture f;
  dispatch(f, SetTuningDef{f.t31, defOf(fullRecipe())});
  const Snapshot before = f.store.current();
  JiRecipe r = fullRecipe();
  r.oddLimit = 5;
  const TuningDef next = defOf(r);
  ChangeSet cs;
  const pq::Result<Snapshot> after = pq::doc::apply(before, Command{SetTuningDef{f.t31, next}}, cs);
  REQUIRE(after.ok());
  CHECK(*after != before);
  CHECK(cs.metaOnly());
  CHECK(findTuning(**after, f.t31)->def == next);
}

TEST_CASE("ji recipe: any other edit of the scale drops it, the reference pitch does not") {
  Fixture f;
  const TuningDef made = defOf(fullRecipe());
  dispatch(f, SetTuningDef{f.t31, made});

  dispatch(f, SetTuningParam{f.t31, ParamKind::TuningReference, 300.0});
  CHECK(def(f, f.t31).referenceHz == 300.0);
  CHECK(hasRecipe(def(f, f.t31)));

  // Each edit leaves the recipe where it was, as code that knows nothing of it does.
  const auto edited = [&](auto&& change) {
    TuningDef d = made;
    change(std::get<ScaleDef>(d.system).scale);
    dispatch(f, SetTuningDef{f.t31, d});
    CHECK(def(f, f.t31).scale()->scale == d.scale()->scale);
    CHECK_FALSE(hasRecipe(def(f, f.t31)));
    REQUIRE(f.store.undo());
    CHECK(hasRecipe(def(f, f.t31)));
  };
  edited([](pq::tuning::ScalaScale& s) { s.pitches[1] = pq::tuning::ScalaPitch::fromCents(210.0); });
  edited([](pq::tuning::ScalaScale& s) { s.pitches.erase(s.pitches.begin()); });
  edited([](pq::tuning::ScalaScale& s) { s.pitches.back() = pq::tuning::ScalaPitch::fromRatio({3, 1}); });
  edited([](pq::tuning::ScalaScale& s) { s.description = "mine"; });

  // A tuning that arrives with a recipe of something else.
  TuningDef d = made;
  std::get<ScaleDef>(d.system).recipe->primodal.denominator = 23;
  const TuningId id = f.store.ids().tuning();
  dispatch(f, AddTuning{TuningSlot{id, "JI", Colour{0x112233}, d}});
  CHECK_FALSE(hasRecipe(def(f, id)));
}

TEST_CASE("ji recipe: saved and loaded with a project and a .pqtuning") {
  Fixture f;
  const TuningDef made = defOf(fullRecipe());
  dispatch(f, SetTuningDef{f.t31, made});
  const std::string text = must(serializeProject(f.doc()));
  const LoadedProject loaded = must(parseProject(text));
  CHECK(findTuning(*loaded.project, f.t31)->def == made);
  CHECK_FALSE(hasRecipe(findTuning(*loaded.project, f.tScale)->def));  // a scale without one stays without

  for (const JiKind k : {JiKind::Harmonics, JiKind::Primodal, JiKind::Fifths, JiKind::FiveLimit, JiKind::Diamond}) {
    JiRecipe r = fullRecipe();
    r.kind = k;
    const TuningFile t{"JI", Colour{0x12AB34}, defOf(r)};
    CHECK(must(parseTuning(must(serializeTuning(t)))).def == t.def);
  }
}

TEST_CASE("ji recipe: a file's recipe is read strictly; one that does not make the scale is dropped") {
  const TuningFile t{"JI", Colour{0x12AB34}, defOf(fullRecipe())};
  const std::string text = must(serializeTuning(t));
  const auto with = [&text](std::string_view from, std::string_view to) {
    std::string s = text;
    const size_t at = s.find(from);
    REQUIRE(at != std::string::npos);
    return s.replace(at, from.size(), to);
  };
  const TuningFile stale = must(parseTuning(with("\"denominator\":19", "\"denominator\":23")));
  CHECK(stale.def.scale()->scale == t.def.scale()->scale);
  CHECK_FALSE(hasRecipe(stale.def));

  CHECK_FALSE(parseTuning(with("\"denominator\":19", "\"denominatr\":19")).ok());
  CHECK_FALSE(parseTuning(with("\"kind\":\"primodal\"", "\"kind\":\"primal\"")).ok());
  CHECK_FALSE(parseTuning(with("\"oddLimit\":11,", "")).ok());
  CHECK_FALSE(parseTuning(with("\"equave\":\"3/1\"", "\"equave\":\"3\"")).ok());
  // A recipe is a scale's.
  CHECK_FALSE(parseTuning(with("\"kind\": \"scale\"", "\"kind\": \"edo\"")).ok());
}
