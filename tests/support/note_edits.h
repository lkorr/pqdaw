#pragma once

// A note moved or resized as a command (OPT K5: the app's builders hand UpdateNotes whole notes; so do tests). `n` is the
// note as the clip has it.

#include "pq/document/commands.h"

namespace pq::test_notes {

inline doc::UpdateNotes moveNote(const doc::ClipRef& clip, const doc::Note& n, Ticks start, const tuning::PitchId& pitch) {
  doc::Note to = n;
  to.start = start;
  to.pitch = pitch;
  return {clip, {doc::NoteUpdate{doc::keyOf(n), to}}};
}

inline doc::UpdateNotes resizeNote(const doc::ClipRef& clip, const doc::Note& n, Ticks length) {
  doc::Note to = n;
  to.length = length;
  return {clip, {doc::NoteUpdate{doc::keyOf(n), to}}};
}

}  // namespace pq::test_notes
