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
};

struct StrokeMade {
  doc::Snapshot document;                    // that it was made from
  std::string noRoom;                        // no band is free there: why; nothing else is there then
  std::shared_ptr<const StrokeFound> fit;    // null: stopped, or no room
  std::optional<doc::ops::EditResult> edit;  // none: a dynamic stroke without its thresholds
  std::optional<doc::Applied> applied;       // none: there is nothing to apply, or it was refused (then `edit` says why)
  std::shared_ptr<const doc::CablePlan> plan;  // of applied->after; none: there is no library, or it was in a hurry
  std::shared_ptr<const doc::LoweredProject> lowered;  // … for the circuits; none: `shown` was none
};

// Why no band is free for it on that EQ.
std::string noRoomFor(const std::optional<doc::PaintEq>& eq, const GrowingStroke& stroke);

// The edit that brings it into `p`, where the EQ is the one it was found for.
doc::ops::EditResult strokeEdit(const doc::Project& p, doc::IdSource& ids, const doc::PaintTarget& t, const StrokeFound& found, const std::optional<std::vector<double>>& thresholds);

// Any thread but the audio thread.
StrokeMade makeStroke(const StrokeJob& job);

}  // namespace pq::views::visualizer
