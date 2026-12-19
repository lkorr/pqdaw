#pragma once

// AL.1: Ableton Live Sets into pqdaw (pq/document/als_import.h does the reading and the edit). Entry points:
//   File → Import Ableton Set… (file.importAls) and an .als picked in the Open dialog: a new project holding the set
//     (ViewContext::newProject, then the import replacing its default tracks: one undo step);
//   an .als dropped on the arrangement: its tracks after the project's (the project's tempo kept when it has clips).
// Samples are probed through the context's FileProbes (synchronously, ≤ 10 s each). AL.3: VST3 plug-ins are looked up
// by class id in the context's plug-in catalog, and their stored states seeded into the new instances. The import
// report (what was skipped: Session clips, devices without a counterpart, missing samples and plug-ins, automation of
// other parameters) is logged (stderr) and offered on the status line ("Report": FileDialogs::showReport).
//
// UI thread only.

#include <string>
#include <string_view>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/model.h"

namespace pq::views {

class ViewContext;

inline bool isAlsPath(std::string_view path) noexcept {
  if (path.size() < 4) return false;
  std::string_view e = path.substr(path.size() - 4);
  return (e[0] == '.') && (e[1] == 'a' || e[1] == 'A') && (e[2] == 'l' || e[2] == 'L') && (e[3] == 's' || e[3] == 'S');
}

struct AlsImported {
  std::vector<doc::TrackId> tracks;   // the tracks made
  std::vector<std::string> report;    // AlsImportReport::lines()
  std::string status;                 // the status line's summary
};

// Imports the set at `path`. `asNewProject`: into a fresh project (the caller asked about unsaved changes first);
// else after `after` (invalid: the end).
Result<AlsImported> importAbletonSet(ViewContext& ctx, const std::string& path, bool asNewProject, doc::TrackId after = {});

}  // namespace pq::views
