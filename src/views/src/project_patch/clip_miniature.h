#pragma once

// One track's clips over a stretch of the song, drawn into a rect, to be looked at and not edited: each clip's body, its
// MIDI notes (the moving ones along their curves) or its waveform under its fades. One drawing for a lane of the circuit
// view that is no editing surface (lane_window.cpp) and for the track node (track_face.cpp).
//
// Nothing is resolved or measured here: the notes are the arrangement's clip previews (arrangement::Model::preview, one per
// clip and tuning, shared by every view), the audio its layouts and the waveform overviews. Painting is limited to the
// columns of `clip`: a playhead's column costs that column, and allocates nothing once the previews are there.
//
// UI thread only.

#include <cstddef>
#include <cstdint>
#include <limits>

#include "pq/core/time.h"
#include "pq/document/model.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/text.h"
#include "pq/ui/theme.h"
#include "pq/ui/widget.h"

namespace pq::views {
class ViewContext;
namespace arrangement {
class Model;
}
}

namespace pq::views::project_patch {

enum class ClipLook : uint8_t {
  Lane,  // as in the arrangement: a body in the clip's colour, what is in it dark on that, a line where the clip starts
  Face,  // on a dark face: a tint of the clip's colour, what is in it in the colour itself
};

struct ClipStretch {
  ui::DrawList& dl;
  const ui::Theme& th;
  ViewContext& ctx;
  arrangement::Model* model = nullptr;      // null (no arrangement beside the view): the bodies alone
  const doc::Track& track;                  // of ctx.doc()
  const doc::TuningDef* tuning = nullptr;   // the track's (doc::effectiveTuning); a clip with one of its own has that
  ui::Rect body{};                          // device px, whole pixels: where [start, start + span) lies
  ui::IRect clip{};                         // device px: only this is painted
  double start = 0.0, span = 0.0;           // ticks
  bool sounds = true;                       // false: every clip grey, as a muted track's
  float scale = 1.0f;                       // UI scale
  ClipLook look = ClipLook::Lane;
  // The strip along the top with the clip's name (Lane): its height in device px, 0: none; the names need `text`.
  float titleH = 0.0f;
  const ui::PaintContext* text = nullptr;
  ui::FontId font = ui::kNoFont;
  float fontPx = 0.0f;
};
void paintClips(const ClipStretch& s);

// The clip a track node shows for a song position.
struct ShownClip {
  static constexpr size_t kNone = std::numeric_limits<size_t>::max();
  size_t index = kNone;       // into Track::clips; kNone: the track has none
  bool under = false;         // the position lies in it
  Ticks start = 0, end = 0;   // where it plays (an audio clip where its track's groove puts it)
  Ticks from = 0, to = 0;     // positions in [from, to) have this same answer: nobody asks again before
  bool operator==(const ShownClip&) const = default;
};
// The clip at `at` (of two, the one that starts later). None there: while it plays the next one to come, else the last;
// standing still the track's first.
ShownClip shownClip(arrangement::Model* model, const doc::Track& track, Ticks at, bool playing);

}  // namespace pq::views::project_patch
