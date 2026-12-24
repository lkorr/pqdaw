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
#include "pq/document/edit_track_copy.h"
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

// TB.10: clips of the arrangement (copies, starts relative to the copied range) and the rows they came from, as offsets
// among the clip rows (MIDI and audio tracks; T5.6: a clip pastes only onto a track of its kind).
struct ClipClipboard {
  struct Entry {
    uint32_t rowOffset = 0;
    doc::ClipSlot clip;  // start = offset from the clipboard's origin
    doc::TrackId track;  // LK.1: the track it was copied from, and its start there (a paste onto that track brings the
    Ticks from = 0;      //        envelopes of that range unless Project::lockEnvelopes)
    doc::TuningSlotPtr tuning;  // what it was heard in; null: nothing in it asks for a tuning
    std::vector<doc::LanePtr> tuningCurves;  // that tuning's over-time curves (doc::curvesOf)
  };
  std::vector<Entry> clips;
  Ticks length = 0;       // the copied span (a range, or the clips' extent)
  uint64_t document = 0;  // DocumentStore::serial
  std::vector<doc::CarriedSample> samples;
};

// BR25.B: whole tracks. They go back into the project they are from.
struct TrackClipboard {
  doc::ops::TrackSet set;
  uint64_t document = 0;  // DocumentStore::serial
  std::vector<std::pair<doc::DeviceId, std::vector<uint8_t>>> plugins;  // their live states at the copy
};

// TB.10: notes of the clip view. They name nothing of their project: a degree is read in the tuning of the clip they land in.
struct NoteClipboard {
  std::vector<doc::Note> notes;            // starts relative to the earliest one
  std::vector<doc::NoteCurves> curves;     // T7.4: their pitch curves (keyed by the source ids)
  std::vector<doc::JiGroup> groups;        // T7.13: the JI groups whose anchor was copied (source ids)
  std::vector<doc::NoteWritten> written;   // and the copied members' written identities
};

// GU3: the grooves of a stretch of bars, a row per track, their over-time curves included; by value.
struct GrooveRangeClipboard {
  struct Curve {
    doc::ParamKind kind;
    doc::GrooveLayer layer;
    std::vector<doc::Breakpoint> points;  // from the item's start
  };
  struct Item {
    doc::GrooveSection section;  // from the copied range's start
    std::vector<Curve> curves;
  };
  std::vector<std::vector<Item>> rows;
  Ticks length = 0;
};

// GL.5: a named groove, copied on a groove block (ViewContext::grooveClipboard).
struct GrooveClipboard {
  doc::GrooveSlotPtr groove;  // as it was at the copy
  std::vector<doc::LanePtr> curves;  // and its over-time curves (doc::curvesOf)
  uint64_t document = 0;
};

class Clipboards {
public:
  Clipboards() = default;
  ~Clipboards();  // its links go
  Clipboards(const Clipboards&) = delete;
  Clipboards& operator=(const Clipboards&) = delete;

  BlockClipboard blocks;
  // Of these three the arrangement pastes the one copied last: grooves if there are any, then tracks; copying clips or
  // tracks empties the others.
  ClipClipboard clips;
  TrackClipboard tracks;
  GrooveRangeClipboard grooveRange;
  NoteClipboard notes;
  GrooveClipboard groove;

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
