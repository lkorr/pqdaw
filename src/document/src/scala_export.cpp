#include "pq/document/scala_export.h"

#include <cmath>
#include <cstdint>
#include <utility>

#include "pq/tuning/mos_tuning.h"
#include "pq/tuning/scale_tuning.h"

namespace pq::doc {
namespace {

std::string cleanDescription(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) out.push_back(c == '\r' || c == '\n' ? ' ' : c);
  while (!out.empty() && out.front() == '!') out.erase(out.begin());
  return out;
}

// 2^k/1 for an unstretched whole number of octaves (k = 1 … 62), else nullopt.
std::optional<tuning::Rational> octavesRatio(double cents) {
  const double k = cents / 1200.0;
  if (!(k >= 1.0 && k <= 62.0) || k != std::floor(k)) return std::nullopt;
  return tuning::Rational(int64_t{1} << static_cast<int>(k));
}

}  // namespace

Result<ScalaExport> scalaExportOf(const TuningDef& def, std::string_view description) {
  Result<tuning::Tuning> built = buildTuning(def);
  if (!built) return std::move(built).error();
  ScalaExport out;
  out.mapping = tuning::KeyboardMapping::linear(60, 60, def.referenceHz);
  if (const tuning::Edo* e = built->edo()) {
    out.scale.description = cleanDescription(description);
    const uint32_t n = e->n();
    out.scale.pitches.reserve(n);
    for (uint32_t k = 1; k < n; ++k) out.scale.pitches.push_back(tuning::ScalaPitch::fromCents(e->centsOfStep(k)));
    if (std::optional<tuning::Rational> r = e->equaveRatio()) out.scale.pitches.push_back(tuning::ScalaPitch::fromRatio(*r));
    else out.scale.pitches.push_back(tuning::ScalaPitch::fromCents(e->equaveCents()));
  } else if (const tuning::Mos* m = built->mos()) {
    out.scale.description = cleanDescription(description);
    const int32_t size = m->size();
    out.scale.pitches.reserve(static_cast<size_t>(size));
    for (int32_t d = 1; d < size; ++d) out.scale.pitches.push_back(tuning::ScalaPitch::fromCents(m->centsOf(d, 0)));
    const double equave = m->centsOf(0, 1);
    const std::optional<tuning::Rational> r = m->params().octaveStretch == 0.0 ? octavesRatio(equave) : std::nullopt;
    out.scale.pitches.push_back(r ? tuning::ScalaPitch::fromRatio(*r) : tuning::ScalaPitch::fromCents(equave));
  } else {
    const ScaleDef& sd = *def.scale();
    const tuning::Scale& s = *built->scale();
    out.scale = sd.scale;
    if (out.scale.description.empty()) out.scale.description = cleanDescription(description);
    if (sd.mapping) {
      // The imported mapping, with its reference key's frequency as the tuning sounds it now (degree 0 = referenceHz).
      out.mapping = *sd.mapping;
      const std::optional<int64_t> refDegree = tuning::mapKeyToDegree(out.mapping, out.mapping.referenceKey);
      if (!refDegree) return Error{ErrorCode::InvalidArgument, "the keyboard mapping's reference key is unmapped", {}};
      out.mapping.referenceHz = def.referenceHz * std::exp2(s.centsOfDegree(*refDegree) / 1200.0);
    }
  }
  return out;
}

Result<ScalaFiles> writeScalaFiles(const TuningDef& def, std::string_view description, std::string_view fileName) {
  Result<ScalaExport> ex = scalaExportOf(def, description);
  if (!ex) return std::move(ex).error();
  Result<std::string> scl = tuning::writeScl(ex->scale, fileName);
  if (!scl) return std::move(scl).error();
  Result<std::string> kbm = tuning::writeKbm(ex->mapping);
  if (!kbm) return std::move(kbm).error();
  return ScalaFiles{std::move(*scl), std::move(*kbm)};
}

}  // namespace pq::doc
