#pragma once

// TB.9 (docs/plans/TB.md section 4): copies that go into ANOTHER project. A copied block names samples by their id in its
// own project's table and a return track by its id; both mean something else elsewhere. The copy therefore carries the
// sample entries themselves (Carry), and a paste into another document takes them in (adoptSamples), then rewrites the
// blocks (rehomeBlocks). Files are referenced where they are, as a file dropped from the Explorer is (samples.h).
//
// Inside one project none of this runs: ids stay as they are.
//
// Not RT code (UI thread).

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/edit_core.h"
#include "pq/document/model.h"
#include "pq/document/samples.h"

namespace pq::doc {

struct CarriedSample {
  SampleRef ref;      // its path absolute; the id it had
  bool take = false;  // a recording of an unsaved project: `ref.path` is the copy's own link to it (the project may go)
  friend bool operator==(const CarriedSample&, const CarriedSample&) = default;
};
using SampleMap = std::vector<std::pair<uint32_t, uint32_t>>;  // an id there → the id here

// The samples `ids` names (any order, twice allowed; unknown ids left out), as entries of their own. `resolved` says where
// each file is now (resolveSamples); one that is missing keeps the path it had.
std::vector<CarriedSample> carrySamples(const Project& p, std::span<const uint32_t> ids, std::span<const SampleResolution> resolved,
                                        std::string_view projectDir);

struct AdoptedSamples {
  std::vector<SampleRef> added;  // new entries of the target's table
  SampleMap ids;                 // of every carried one
};
// The target's entry for each carried sample: the same file, or one with the same name, size and content hash (a take: only
// the very same file, SampleRef::contentHash does not see all of it), else a new one.
// `placeTake` puts a take into the target's own recordings and gives the new path (called only for a new entry).
// Errors: a take that could not be placed.
Result<AdoptedSamples> adoptSamples(const Project& target, IdSource& ids, std::span<const CarriedSample> carried,
                                    std::span<const SampleResolution> resolved, std::string_view projectDir,
                                    const std::function<Result<std::string>(const std::string& path)>& placeTake);

// `set` for another project: its modules' samples by `samples`, its Send X / Return X naming no return track, its plugins
// naming no saved state (a file of the project it came from; the live state goes with the copy). Ids stay, so what names
// a block of the set still finds it. `unbound` (may be null): how many Send / Return blocks lost their track.
BlockSet rehomeBlocks(const BlockSet& set, const SampleMap& samples, uint32_t* unbound);

namespace ops {
// `edit`, built on withSamples(p, added), as an edit of `p`: the new entries first, one undo step.
Edit withSamplesFirst(Edit edit, std::span<const SampleRef> added);
}  // namespace ops
Result<Snapshot> withSamples(const Snapshot& p, std::span<const SampleRef> added);

}  // namespace pq::doc
