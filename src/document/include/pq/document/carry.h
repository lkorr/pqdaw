#pragma once

// TB.9 (docs/plans/TB.md section 4): copies that go into ANOTHER project. A copied block names samples by their id in its
// own project's table and a return track by its id; both mean something else elsewhere. The copy therefore carries the
// sample entries themselves (Carry), and a paste into another document takes them in (adoptSamples), then rewrites the
// blocks (rehomeBlocks). Files are referenced where they are, as a file dropped from the Explorer is (samples.h).
//
// TB.10: clips carry the tuning they were heard in the same way, by value (adoptTuning), and so does a groove (adoptGroove);
// both with their over-time curves (curvesOf), at the bars where they lie, as a groove's sections do.
//
// Inside one project none of this runs: ids stay as they are.
//
// Not RT code (UI thread).

#include <cstdint>
#include <functional>
#include <optional>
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

// The over-time curves of a groove or a tuning: the automation lanes of its parameters, sorted by parameter. They are not in
// its slot but on any track of the project, so every copy of a slot takes them along with these. Left out: lanes that drive
// nothing (no points; a tuning without a signal). The lanes are shared, not copied, and outlive `p`.
std::vector<LanePtr> curvesOf(const Project& p, GrooveId g);
std::vector<LanePtr> curvesOf(const Project& p, TuningId t);
// Whether two of those play the same (whose they are and the ids aside).
bool equalCurves(std::span<const LanePtr> a, std::span<const LanePtr> b) noexcept;
// `curves` again for the new groove / tuning with the raw id `owner`: AddAutomationLane on `on`, to run after what adds it.
std::vector<Command> curvesAgain(IdSource& ids, std::span<const LanePtr> curves, uint32_t owner, TrackId on);

// Whether the project's tuning `id` plays as `t` with `curves` (curvesOf) does: the same definition and the same curves.
bool playsAs(const Project& p, TuningId id, const TuningSlot& t, std::span<const LanePtr> curves);
// The project tuning that plays as `t` with `curves` (one of its name first), else a new entry for the table: `t` under its
// own name, "<name> (2)", … where that is taken. The curves of a new one: curvesAgain, on a track that plays in it.
struct AdoptedTuning {
  TuningId id;
  std::optional<TuningSlot> added;  // AddTuning it before what uses it
};
AdoptedTuning adoptTuning(const Project& target, IdSource& ids, const TuningSlot& t, std::span<const LanePtr> curves);

namespace ops {
// `g` of another project, with its `curves` (curvesOf), assigned to `tracks` here, in ONE step. `link`: the project's groove
// that plays the same (the same sections and curves, on or off alike), if there is one; else, and without `link`, a new one:
// `g` under its own name ("<name> (2)", … where that is taken; a Master takes the next free name), its curves on the first of
// `tracks`. Edit::grooves = the new one.
EditResult adoptGroove(const Project& target, IdSource& ids, const GrooveSlot& g, std::span<const LanePtr> curves,
                       std::span<const TrackId> tracks, bool link, std::string label);
// `edit`, built on withSamples(p, added), as an edit of `p`: the new entries first, one undo step.
Edit withSamplesFirst(Edit edit, std::span<const SampleRef> added);
}  // namespace ops
Result<Snapshot> withSamples(const Snapshot& p, std::span<const SampleRef> added);

}  // namespace pq::doc
