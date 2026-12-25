#pragma once

// The track in the circuit view, as a small node (IS, docs: DESIGN section 1 / PLAN section 6): what plays there, and the buttons
// one wants at hand. A Face the canvas hosts like a device panel (ProjectPatchView::makePanel).
//
//   header     in the track's colour: its number and name; M (the track activator: lit while the track plays), S, record arm. They do
//              what the track header's buttons do, through the mixer's controller: every selected track with M, Ctrl+click additive.
//   miniature  one clip (clip_miniature.h) with the playhead: the clip that plays; standing still the one at the insert marker, else
//              the track's first. Double-click opens it.
//   line       "5.2.4", "bar 5 – 9", "notes": where the playhead is (while it is in the clip), where the clip lies, what comes out.
//   small      less than kTrackSmallPx wide on screen: it looks the same, but nothing on it moves and its buttons take no press.
//
// Cost: standing still nothing runs (the transport's notice wakes one look). Playing: one compare per readout tick, and only when the
// playhead's pixel column moved the old and the new column (and the position, when its sixteenth changed) are painted again.

#include <functional>
#include <memory>
#include <span>
#include <string_view>

#include "pq/document/commands.h"
#include "pq/document/model.h"

namespace pq::views {
class ArrangementView;
class Face;
class ViewContext;
}

namespace pq::views::project_patch {

inline constexpr float kTrackNodeW = 232.0f, kTrackNodeH = 108.0f;  // world units
inline constexpr float kTrackSmallPx = 60.0f;                       // logical px

// The parts of the face (Face::hitTest).
enum TrackPart : int32_t { kTrackActivator = 0, kTrackSolo = 1, kTrackArm = 2, kTrackClip = 3 };

// What leaves a track node, down its right edge. The canvas makes the pins and draws them; Face::outputY says the same y.
struct TrackPin {
  std::string_view port;   // the graph's port ("notes", doc::kNoteOutputs' pins, "out")
  std::string_view label;
  float y = 0.0f;          // face-local
  bool always = false;     // false: only on hover, while a cable is dragged, and when wired
};
std::span<const TrackPin> trackPins(doc::TrackKind kind) noexcept;
constexpr bool trackPinShown(const TrackPin& p, bool wired, bool nodeHovered, bool cableDragged) noexcept {
  return p.always || wired || nodeHovered || cableDragged;
}

struct TrackFaceHooks {
  // The arrangement whose clip previews and layouts are shared (null, or none: clips without what is in them).
  std::function<ArrangementView*()> arrangement;
  // A double-click on the miniature.
  std::function<void(const doc::ClipRef&)> openClip;
};
// The face of an audio or a MIDI track. `ctx` outlives it.
std::unique_ptr<Face> makeTrackFace(ViewContext& ctx, doc::TrackId track, TrackFaceHooks hooks);

}  // namespace pq::views::project_patch
