#pragma once

// VP.8: any tuning definition as a Scala scale (.scl) + keyboard mapping (.kbm) (SPEC §10 "export any tuning").
//
// Per kind:
//   EDO    n pitches: step k in cents (k · equave / n); the last one is the equave, as its exact ratio when the EDO was
//          given one (2/1, 3/1), else in cents.
//   MOS    its degrees (rotation, MODMOS alterations, generator sequence and octave stretch applied: Mos::centsOf) in
//          cents; the equave as an exact ratio 2^k/1 when it is an unstretched whole number of octaves.
//   Scale  its own .scl (ratios stay exact ratios, large ratios their digits) and its own .kbm, whose reference
//          frequency is rewritten from TuningDef::referenceHz (the reference is one continuous param that may have
//          moved since the import); without an imported mapping, the linear one below.
// The .kbm of an EDO / MOS / unmapped Scale is linear: key 60 = degree 0 at TuningDef::referenceHz (the reference key
// is 60), as the DAW's own note input maps keys (input_map.h "Keys"). JI context: there is no JI tuning kind yet
// (tuning.h); Ratio identities need no tuning to resolve.
//
// So parseScl(scl) + parseKbm(kbm) → makeScaleDef gives the same Hz for every degree (and, for a mapped Scale, every
// key) as `def`, up to the cents rounding of the written decimals (shortest round-trip form: exact doubles).
// Not RT code (allocates).

#include <string>
#include <string_view>

#include "pq/core/result.h"
#include "pq/document/model.h"
#include "pq/tuning/scala.h"

namespace pq::doc {

struct ScalaExport {
  tuning::ScalaScale scale;
  tuning::KeyboardMapping mapping;
};

// `description`: the .scl description line for EDO / MOS (a Scale keeps its own unless it is empty); line breaks
// become spaces and a leading '!' is dropped. Errors: as buildTuning (an invalid definition).
Result<ScalaExport> scalaExportOf(const TuningDef& def, std::string_view description);

struct ScalaFiles {
  std::string scl, kbm;
};
// The two files' text (writeScl / writeKbm; `fileName` labels the .scl header comment). Errors: as scalaExportOf.
Result<ScalaFiles> writeScalaFiles(const TuningDef& def, std::string_view description, std::string_view fileName = {});

}  // namespace pq::doc
