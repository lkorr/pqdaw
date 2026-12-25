#pragma once

// VS.27: the edit that brings a stroke of the EQ brush into the document, made away from the UI thread: its bands (doc::StrokeFitJob; an eraser's: what is left of them, doc::EraseJob),
// the edit (ops::paintStroke), the document with it, that document's cable plan and the circuits' lowering of it. In a song of a hundred tracks these are most of
// what a landing costs, and a landing is a frame of the picture that somebody is painting in.
//
// makeStroke is a function of its StrokeJob, which holds everything it reads: a snapshot (one never changes once it is made), an
// IdSource of its own, the stroke as it was let go (nothing is painted into it any more), the device library (constant; the
// job is waited for before another one is set). What comes out counts only while the document is still the one it was made from
// (DocumentStore::takes): then it is what the same calls on the UI thread would give now, to the last id. Else it is made again.

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "eq_brush_gain.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/eq_eraser.h"
#include "pq/document/lower.h"
#include "pq/document/store.h"

namespace pq::views::visualizer {

// The bells of a stroke and what they were fitted over.
struct StrokeFound {
  doc::BrushFit fit;
  doc::StrokesUnder under;
  std::optional<doc::StrokesErased> erased;  // VS.41: an eraser's (then nothing else is here)
  bool folded = false;                       // VS.49: all bands were in use, and two that were painted became one to make room
};

// What the two threads tell each other while one is made.
struct StrokeWork {
  std::atomic<bool> stop{false};   // nobody waits for it any more
  std::atomic<bool> hurry{false};  // somebody does: what has to be in the document and no more (no plan, no lowering)
  std::atomic<bool> found{false};  // its bells are
};

// VS.49: a stroke that is heard while it is painted: the bands it takes, a step of it, or its end (pq/document/edit_eq_brush.h readyStroke, layBells,
// finishStroke).
struct StrokeHeard {
  bool last = false;                       // the button is up; else (then nothing else of the job is looked at but its document, and for `need` what is shown):
  doc::ops::StrokeNeed need;               // … any(): this is to be made …
  doc::ops::StrokeLike like;
  doc::Snapshot base;                      // … also in this document, where the next step starts from (null: that is the job's)
  std::vector<doc::LiveBells::Track> bells;  // … none: the lanes that are others since the last step
  doc::ops::StrokeReady made;              // what was made for it
  std::shared_ptr<const doc::PaintEq> now;  // the EQ as it is heard now, while it plays: at …
  double tick = 0.0;
  std::optional<double> thresholdDb;       // a dynamic one's, while it is painted
};

struct StrokeJob {
  doc::Snapshot document;
  doc::IdSource ids;  // a copy of the store's
  doc::PaintTarget target;
  std::shared_ptr<const GrowingStroke> stroke;
  std::optional<doc::PaintEq> eq;             // `target`'s in the document
  doc::BrushRest rest;                        // what the strokes in it left over
  std::shared_ptr<const StrokeFound> fit;     // for that EQ; null: to be found
  std::optional<std::vector<double>> thresholds;   // a dynamic stroke's; none: only the fit is wanted (they are read off the picture, by it)
  const doc::DeviceLibrary* devices = nullptr;
  std::shared_ptr<const doc::LoweredProject> shown;  // what the circuits show now (ViewContext::viewLoweringShown); null: none is shown
  std::shared_ptr<StrokeWork> work;
  std::optional<StrokeHeard> heard;  // (its end: then `document` is the one its steps start from, DocumentStore::stepBase)
};

struct StrokeMade {
  doc::Snapshot document;                    // that it was made from
  std::string noRoom;                        // no band is free there: why; nothing else is there then
  std::shared_ptr<const StrokeFound> fit;    // null: stopped, or no room
  std::optional<doc::ops::EditResult> edit;  // none: a dynamic stroke without its thresholds
  std::optional<doc::Applied> applied;       // none: there is nothing to apply, or it was refused (then `edit` says why)
  std::optional<doc::Applied> base;          // … the same in StrokeHeard::base
  std::shared_ptr<const doc::CablePlan> plan;  // of applied->after; none: there is no library, or it was in a hurry
  std::shared_ptr<const doc::LoweredProject> lowered;  // … for the circuits; none: `shown` was none
  double ms = 0.0;                           // how long it took
};

// Why no band is free for it on that EQ.
std::string noRoomFor(const std::optional<doc::PaintEq>& eq, const GrowingStroke& stroke);

// The edit that brings it into `p`, where the EQ is the one it was found for.
doc::ops::EditResult strokeEdit(const doc::Project& p, doc::IdSource& ids, const doc::PaintTarget& t, const StrokeFound& found, const std::optional<std::vector<double>>& thresholds,
                                const StrokeHeard* heard = nullptr);

// Any thread but the audio thread.
StrokeMade makeStroke(const StrokeJob& job);

}  // namespace pq::views::visualizer
