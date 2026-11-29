// VP.8: every tuning kind → .scl + .kbm (doc::writeScalaFiles); reading the files back (parseScl + parseKbm →
// makeScaleDef) gives the same Hz for every degree over several equaves, and, for a Scale with an imported mapping,
// the same Hz for every MIDI key.

#include <doctest/doctest.h>

#include <cmath>
#include <optional>
#include <string>

#include "pq/document/model.h"
#include "pq/document/scala_export.h"
#include "pq/tuning/scala.h"
#include "pq/tuning/tuning.h"

namespace {

using namespace pq;

double hzOf(const tuning::Tuning& t, int32_t degree, int32_t equave) {
  const std::optional<double> hz = tuning::resolveHzDouble(tuning::PitchId::fromDegree(degree, equave), t, {});
  REQUIRE(hz);
  return *hz;
}

int32_t sizeOf(const tuning::Tuning& t) {
  if (const tuning::Edo* e = t.edo()) return static_cast<int32_t>(e->n());
  if (const tuning::Mos* m = t.mos()) return m->size();
  return t.scale()->size();
}

// Writes `def`, reads it back, and compares every degree of equaves −3 … 3. Returns the def read back.
doc::TuningDef roundTrip(const doc::TuningDef& def, const char* name) {
  Result<doc::ScalaFiles> files = doc::writeScalaFiles(def, name, "x.scl");
  REQUIRE(files);
  Result<tuning::ScalaScale> scl = tuning::parseScl(files->scl);
  REQUIRE(scl);
  Result<tuning::KeyboardMapping> kbm = tuning::parseKbm(files->kbm);
  REQUIRE(kbm);
  Result<doc::TuningDef> back = doc::makeScaleDef(*scl, *kbm);
  REQUIRE(back);
  Result<tuning::Tuning> a = doc::buildTuning(def), b = doc::buildTuning(*back);
  REQUIRE(a);
  REQUIRE(b);
  const int32_t n = sizeOf(*a);
  REQUIRE(sizeOf(*b) == n);
  for (int32_t e = -3; e <= 3; ++e)
    for (int32_t d = 0; d < n; ++d) {
      const double x = hzOf(*a, d, e), y = hzOf(*b, d, e);
      CHECK(std::fabs(1200.0 * std::log2(y / x)) < 1e-9);
    }
  // Degree 0 sits on key 60 of the linear mapping (or wherever the imported mapping puts it): its Hz is the reference.
  CHECK(std::fabs(back->referenceHz / def.referenceHz - 1.0) < 1e-12);
  return std::move(*back);
}

}  // namespace

TEST_CASE("Scala export: EDO (ratio and cents equaves), the equave exact") {
  doc::TuningDef d;  // 12-EDO at C3
  roundTrip(d, "12-EDO");
  Result<doc::ScalaExport> ex = doc::scalaExportOf(d, "12-EDO");
  REQUIRE(ex);
  REQUIRE(ex->scale.pitches.size() == 12);
  CHECK(ex->scale.pitches.back().kind == tuning::ScalaPitch::Kind::Ratio);
  CHECK(ex->scale.pitches.back().ratio == tuning::Rational(2));
  CHECK(ex->scale.description == "12-EDO");
  CHECK(ex->mapping == tuning::KeyboardMapping::linear(60, 60, d.referenceHz));

  doc::TuningDef ed3;
  ed3.system = *tuning::Edo::make(13, tuning::Rational(3));
  ed3.referenceHz = 200.0;
  roundTrip(ed3, "13-ED3");
  CHECK(doc::scalaExportOf(ed3, "")->scale.pitches.back().ratio == tuning::Rational(3));

  doc::TuningDef stretched;
  stretched.system = *tuning::Edo::makeCents(31, 1201.5);
  roundTrip(stretched, "31-EDO stretched");
  CHECK(doc::scalaExportOf(stretched, "")->scale.pitches.back().kind == tuning::ScalaPitch::Kind::Cents);

  doc::TuningDef one;
  one.system = *tuning::Edo::make(1);
  roundTrip(one, "1-EDO");
}

TEST_CASE("Scala export: MOS, MODMOS, rotation, generator sequence, period repetitions, octave stretch") {
  tuning::MosParams m;  // 5L2s meantone-ish
  m.generator = 696.0;
  m.n = 7;
  doc::TuningDef d;
  d.system = m;
  d.referenceHz = 300.0;
  roundTrip(d, "5L2s");
  CHECK(doc::scalaExportOf(d, "")->scale.pitches.back().ratio == tuning::Rational(2));

  tuning::MosParams r = m;
  r.rotation = 3;
  r.modmos = {0.0, 0.0, 1.0, 0.0, -1.0};
  d.system = r;
  roundTrip(d, "MODMOS");

  tuning::MosParams p;  // two periods per octave (diminished-like)
  p.generator = 100.0;
  p.n = 4;
  p.period = 600.0;
  p.periodsPerEquave = 2;
  d.system = p;
  Result<doc::ScalaExport> ex = doc::scalaExportOf(d, "");
  REQUIRE(ex);
  CHECK(ex->scale.pitches.size() == 8);
  roundTrip(d, "2 periods");

  tuning::MosParams s = m;
  s.octaveStretch = 3.25;
  d.system = s;
  roundTrip(d, "stretched");
  CHECK(doc::scalaExportOf(d, "")->scale.pitches.back().kind == tuning::ScalaPitch::Kind::Cents);

  tuning::MosParams g = m;
  g.genSequence = {700.0, 690.0};
  d.system = g;
  roundTrip(d, "gen sequence");
}

TEST_CASE("Scala export: a Scale keeps its ratios and description; its .kbm follows the reference") {
  Result<tuning::ScalaScale> ji = tuning::parseScl("! ji.scl\r\nJust major\r\n7\r\n9/8\r\n5/4\r\n4/3\r\n3/2\r\n5/3\r\n15/8\r\n2/1\r\n");
  REQUIRE(ji);
  Result<doc::TuningDef> d = doc::makeScaleDef(*ji, std::nullopt, 250.0);
  REQUIRE(d);
  Result<doc::ScalaExport> ex = doc::scalaExportOf(*d, "ignored");
  REQUIRE(ex);
  CHECK(ex->scale == *ji);  // exact ratios, own description
  doc::TuningDef back = roundTrip(*d, "ignored");
  CHECK(back.scale()->scale == *ji);

  // Imported with a .kbm (white keys only, A = 440), then the reference moved: the exported .kbm keeps the pattern and
  // states the reference key's frequency as it sounds now; every key plays the same Hz after the round trip.
  Result<tuning::KeyboardMapping> white = tuning::parseKbm(
      "12\r\n0\r\n127\r\n60\r\n69\r\n440.0\r\n7\r\n0\r\nx\r\n1\r\nx\r\n2\r\n3\r\nx\r\n4\r\nx\r\n5\r\nx\r\n6\r\n");
  REQUIRE(white);
  Result<doc::TuningDef> mapped = doc::makeScaleDef(*ji, *white);
  REQUIRE(mapped);
  mapped->referenceHz *= 1.01;
  Result<doc::ScalaExport> mex = doc::scalaExportOf(*mapped, "");
  REQUIRE(mex);
  CHECK(mex->mapping.mapping == white->mapping);
  CHECK(mex->mapping.referenceKey == 69);
  CHECK(std::fabs(mex->mapping.referenceHz / (440.0 * 1.01) - 1.0) < 1e-12);
  doc::TuningDef mback = roundTrip(*mapped, "");
  Result<tuning::Tuning> a = doc::buildTuning(*mapped), b = doc::buildTuning(mback);
  REQUIRE(a);
  REQUIRE(b);
  for (int32_t key = 0; key < 128; ++key) {
    const std::optional<tuning::PitchId> pa = tuning::mapKey(*mapped->scale()->mapping, key, 7);
    const std::optional<tuning::PitchId> pb = tuning::mapKey(*mback.scale()->mapping, key, 7);
    REQUIRE(pa.has_value() == pb.has_value());
    if (pa) CHECK(std::fabs(tuning::resolveHzDouble(*pa, *a, {}).value() / tuning::resolveHzDouble(*pb, *b, {}).value() - 1.0) < 1e-12);
  }

  // A cents scale with an empty description takes the given one; one written with line breaks / '!' is cleaned.
  Result<tuning::ScalaScale> c = tuning::parseScl("\r\n2\r\n350.5\r\n1200.0\r\n");
  REQUIRE(c);
  Result<doc::TuningDef> cd = doc::makeScaleDef(*c, std::nullopt);
  REQUIRE(cd);
  CHECK(doc::scalaExportOf(*cd, "!Neutral\nthirds")->scale.description == "Neutral thirds");
  roundTrip(*cd, "Neutral");
}

TEST_CASE("Scala export: an invalid definition is refused") {
  doc::TuningDef d;
  d.referenceHz = -1.0;
  CHECK_FALSE(doc::writeScalaFiles(d, "x").ok());
}
