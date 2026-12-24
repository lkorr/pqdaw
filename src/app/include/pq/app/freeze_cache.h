#pragma once

// The unused renders of a project's `cache/freeze` (pq/app/freeze_service.h "Cache"): those of tracks that were unfrozen,
// flattened or deleted. While the project is open an undo may play them again, so nothing here runs then: a project that was
// just opened has no undo history, and FreezeService::trimUnused looks through its folder once.
//
// What may go is a track's whole set of files, and only when all of this holds (whatever cannot be found out: it stays):
//   the app's     `<id>.json`, `<id>-<rate>-<16 hex>.wav` and their `.part`, plain files right in `cache/freeze`, on a local
//                 disk, no link anywhere on the way; the `.json` reads as the app's own, for that track. Takes, bounces and
//                 flattened audio are in `samples/` and are never looked at.
//   not needed    the track is frozen neither in the opened document (nor any it became since) nor in the saved
//                 `project.pqd`, and none of them names one of the files as a sample. An autosave of the project (another
//                 session's, a crash's) or a second project file in its folder (`project.before-repair.pqd`, a copy)
//                 keeps everything, as they are not read.
//   nobody else   no other open project uses the folder or a file in it, and no other pqdaw runs.
//   old           last used `oldest` ago; or, the least recently used first, while the unused ones take more than `limit`
//                 (but never one used within `newest`). Used: rendered, or found when its project was opened.
//
// Strays (sweepStrayRenders): a render no `.json` names and interrupted writes, of any track. A crash leaves them, and so does
// a write that runs, of another pqdaw: the same holds for them, but they are old after an hour (`stray`), and
// what another open project's document names is not asked.

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string_view>

#include "pq/document/model.h"

namespace pq::app {

struct FreezeCacheRules {
  std::chrono::seconds oldest = std::chrono::hours(7 * 24);
  std::chrono::seconds newest = std::chrono::hours(24);
  uint64_t limit = 1ull << 30;
  std::chrono::seconds stray = std::chrono::hours(1);
  std::filesystem::path unsavedRoot;     // where the sessions' autosaves are (empty: not known, so everything stays)
  std::function<bool()> otherInstance;   // null: otherInstanceRuns
  std::function<bool(uint32_t track)> inUse;  // asked right before a track's files go. May be null.
};

// Any thread but the UI's and the audio's (it reads folders, and the project file when something is old enough). Returns the
// number of files deleted.
uint64_t trimUnusedRenders(const std::filesystem::path& projectDir, std::span<const doc::Snapshot> docs, const FreezeCacheRules& rules);

// The strays of `dir`: a project's `cache/freeze` (`projectDir` and `docs` as above), or the folder all projects share for
// their sleeping tracks (`projectDir` empty: no project names a file in it). `remove` deletes one, unless somebody uses it;
// true: it is gone. Returns how many went.
uint64_t sweepStrayRenders(const std::filesystem::path& dir, const std::filesystem::path& projectDir, std::span<const doc::Snapshot> docs,
                           const FreezeCacheRules& rules, const std::function<bool(const std::filesystem::path&)>& remove);

// The track a file of `cache/freeze` belongs to; 0: not a name the app gives.
uint32_t freezeFileTrack(std::string_view name) noexcept;
// The track of a render or of an interrupted write (also a sleeping track's: its laps `.a.part`, `.b.part`); else 0.
uint32_t strayFileTrack(std::string_view name);

// Whether another process runs this program (a file whose name begins with `pqdaw`, or has this one's name). True when that cannot be told.
bool otherInstanceRuns();

}  // namespace pq::app
