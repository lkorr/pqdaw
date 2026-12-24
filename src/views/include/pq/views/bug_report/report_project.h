#pragma once

// BR26: the project a bug report takes along (bug_report.h Draft): the document at the first shot with the recordings only
// this song has, or only the tracks the user is on, without the rest of the song and its recordings.
//
// Recordings of a song that was never saved lie in the Unsaved folder and go when it is closed without saving, so a copy of
// the document alone would name files that are gone. They go into the report folder (recordings/<their path in the Unsaved
// folder>) as hard links: the same bytes on the disk under a second name, however many reports of a session have them, and
// still there when the song's own go. On another drive: copies. Other samples stay where they are, by absolute path.
//
// UI thread; runs at F12 only.

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/model.h"
#include "pq/document/serialize.h"
#include "pq/views/bug_report/bug_report.h"

namespace pq::views::bugreport {

// `p` as a report's project.pqd: sample paths made absolute (relative ones against `projectDir`), those inside
// `unsavedRoot` whose file is there named by where the report keeps them. An empty `unsavedRoot`: none do.
Result<ProjectCopy> copyProject(doc::Project p, const doc::ViewState& view, std::string_view projectDir,
                                std::string_view unsavedRoot);

// The project with only `tracks`: each with its members and the groups it is in, the return tracks, the master, and the
// curves over time of tunings and grooves (they lie on any track). Of the sample table only what it plays. Ids stay.
struct OnlyTracks {
  doc::Snapshot project;         // null: there is nothing to choose (none of them is in the track list, or no other track is)
  std::string label;             // “4 Audio”, or "3 tracks"
  std::vector<std::string> cut;  // the tracks left out that one of these had a cable or its output to, or a cable from
};
Result<OnlyTracks> onlyTracks(const doc::Snapshot& whole, std::span<const doc::TrackId> tracks);

// Has Windows keep the file compressed (LZX, what `compact /exe:lzx` does): it reads as before, and a project's text takes an
// eighth to a ninth of the room. Only for a file nobody writes to again: a write unpacks it. Where the drive can't, or it would
// not get smaller, it stays as it is. Returns the bytes it takes on the disk (0: unknown). About 0.1 s per MB: not on the UI
// thread.
uint64_t packFile(const std::filesystem::path& file);

// The tracks the user is on: those the circuit view shows when it is open and shows some, else the selected ones.
std::vector<doc::TrackId> tracksInView(Shell& shell);

}  // namespace pq::views::bugreport
