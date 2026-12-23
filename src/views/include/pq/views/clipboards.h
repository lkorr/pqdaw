#pragma once

// TB.9 (docs/plans/TB.md section 4): what the views copied, one for all open projects (the app hands every ViewContext the
// same one), so a copy in one tab is pasted in another. Every entry says which document it came from
// (DocumentStore::serial): pasted there it goes in as it is; elsewhere with what it carries (pq/document/carry.h).
//
// Recordings of an UNSAVED project are deleted or moved when it is closed or saved. A copy that plays one keeps a link of
// its own to the file (a hard link: no time, no space; a copy where the drive has none), in `folder`.
//
// UI thread only.

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/carry.h"
#include "pq/document/model.h"

namespace pq::views {

// Blocks of a circuit / devices of the Device view (GU.2, AQ.7).
struct BlockClipboard {
  doc::DeviceSet set;          // with the ids they had
  uint64_t document = 0;       // DocumentStore::serial; 0: nothing copied
  std::vector<std::pair<doc::DeviceId, std::vector<uint8_t>>> plugins;  // TB.1: their live states at the copy
  std::vector<doc::CarriedSample> samples;
  std::vector<std::pair<uint32_t, float>> scales;  // the blocks drawn larger or smaller than 1 (PatchNudge::scale)
};

class Clipboards {
public:
  Clipboards() = default;
  ~Clipboards();  // its links go
  Clipboards(const Clipboards&) = delete;
  Clipboards& operator=(const Clipboards&) = delete;

  BlockClipboard blocks;

  // Where links to takes go; made when the first is needed. Empty (tests, scenes): none are kept.
  void setFolder(std::string dirUtf8) { folder_ = std::move(dirUtf8); }
  // The samples whose file lies in `unsavedRoot` get their own link (CarriedSample::take).
  void keepTakes(std::vector<doc::CarriedSample>& samples, std::string_view unsavedRoot);
  // The links nothing copied names any more go. Call it after an entry was replaced.
  void sweep();

private:
  std::string folder_;
  std::vector<std::string> links_;
  bool made_ = false;  // the folder
};

// Links (else copies) the file into `dirUtf8`, made if needed, under its own name or "name (2)", … The new path.
Result<std::string> linkOrCopy(std::string_view pathUtf8, std::string_view dirUtf8);
// `path` lies in `dir` or a folder below it (compared as Windows does).
bool insideFolder(std::string_view path, std::string_view dir);

}  // namespace pq::views
