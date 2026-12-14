#pragma once

// GL.2 (docs/plans/BR13.md "GL.2"): ONE track's groove as the circuit's groove block edits it — the section it shows,
// the layer it edits, its edits. The same document regions and the same op the arrangement's groove strip writes
// (Timeline::grooveRegions, doc::ops::setGrooveSections), so the block and the strip are two views of one groove: an
// edit in either shows in the other at once.
//
//   section  the track's section holding the playhead (stopped: where play resumes) when the block is made, else its
//            first one; kept (by its start) while it exists, so an edit that moves nothing else keeps the block on it.
//   layer    GL.1's two layers: the edited one (Bar | Beat; an off layer shows its default — straight, 8 steps over a
//            bar / 4 over a beat — and comes on with the first edit, the section's range then re-snapped to whole
//            section periods).
//   create   a track without a section: one over the arrangement loop while it is on, else over the whole song (bar 1 to
//            the last clip's end rounded up to a bar, at least 4 bars), its edited layer at its default.
//   edits    one undo step each; a gesture (a value drag, a ring drag through the modes) is one undo step of
//            SetGrooveRegions replaced on every preview, Cancel puts the document back.
//
// Implements groove::ControlsHost (the shared header controls). UI thread only.

#include <optional>
#include <string>
#include <string_view>

#include "groove_controls.h"
#include "pq/core/time.h"
#include "pq/document/groove.h"
#include "pq/document/model.h"

namespace pq::views {
class ViewContext;
}

namespace pq::views::groove {

class TrackGroove final : public ControlsHost {
public:
  TrackGroove(ViewContext& ctx, doc::TrackId track);

  doc::TrackId track() const noexcept { return track_; }
  // The section shown (null: the track has none).
  const doc::GrooveRegion* section() const;
  doc::GrooveLayer layer() const noexcept { return layer_; }
  void setLayer(doc::GrooveLayer l);
  // The section's layers as shown (the gesture's proposal in the edited layer), and the edited layer (its default when
  // off). Without a section: the defaults at bar 1.
  doc::GrooveLayers shownLayers() const;
  doc::Groove shownLayer() const;
  // A layer's default at `at` (straight; 8 steps over a bar, 4 over a beat of the signature there).
  doc::Groove layerDefault(doc::GrooveLayer l, Ticks at) const;
  // The range a new section would get (the loop while on, else the whole song).
  TickRange createRange() const;
  bool create();
  // The edited layer's MOS mode (GL.2: GrooveMos::rotation, brightest = 0) set (one step; false: no MOS / no change).
  bool setMode(int32_t mode);

  // ---- ControlsHost ----
  bool grooveEditable() const override { return section() != nullptr; }
  doc::Groove grooveShown() const override { return shownLayer(); }
  void grooveBegin(std::string label) override;
  bool grooveGestureOpen() const override { return gesture_.has_value(); }
  doc::Groove grooveBase() const override { return gesture_ ? gesture_->base : doc::Groove{}; }
  void groovePreview(const doc::Groove& g) override;
  void grooveEnd(bool commit) override;
  void grooveApply(const doc::Groove& g, std::string_view label) override;
  void grooveStatus(std::string text) override;

private:
  // `cur` with the edited layer set to `g` (normalised), the range re-snapped to whole section periods.
  doc::GrooveRegion withLayer(const doc::GrooveRegion& cur, const doc::Groove& g) const;
  // The edit of the shown section to `r` (one SetGrooveRegions on this track).
  bool store(const doc::GrooveRegion& r, std::string_view label, bool replacing);

  ViewContext& ctx_;
  doc::TrackId track_;
  doc::GrooveLayer layer_ = doc::GrooveLayer::Beat;
  mutable std::optional<Ticks> start_;  // the section shown, by its start
  struct Gesture {
    doc::Groove base;
    std::optional<doc::Groove> shown;
    std::string label;
    bool open = false;  // the store gesture began
  };
  std::optional<Gesture> gesture_;
};

}  // namespace pq::views::groove
