#pragma once

// GL.2 (docs/plans/BR13.md "GL.2"): ONE track's groove as the circuit's groove block edits it — the section it shows,
// the layer it edits, its edits. The same document regions and the same op the arrangement's groove strip writes
// (GL.5: the groove the track uses, doc::ops::setGrooveLayer), so the block and the strip are two views of one groove: an
// edit in either shows in the other at once.
//
//   section  the track's section holding the playhead (stopped: where play resumes) when the block is made, else its
//            first one; kept (by its start) while it exists, so an edit that moves nothing else keeps the block on it.
//   layer    GL.1's two layers: the edited one is the TRACK's (GL.4: ViewContext::grooveLayer, shared with the
//            arrangement's strip and rows and the piano roll's Groove lane); an off layer shows its default
//            (groove_layer.h layerDefault: a MOS at 1:1, the grid's cells over a bar / a beat) and comes on with the first
//            edit, the section's range then re-snapped to whole section periods (doc::ops::setGrooveLayer).
//   create   a track without a section: one over the arrangement loop while it is on, else over the whole song (bar 1 to
//            the last clip's end rounded up to a bar, at least 4 bars), its edited layer at its default.
//   edits    one undo step each, all through doc::ops::setGrooveLayer; a gesture (a value drag, a ring drag through
//            the modes) is one undo step of SetGroove replaced on every preview, Cancel puts the document back.
//
// Implements groove::ControlsHost (the shared header controls). UI thread only.

#include <optional>
#include <string>
#include <string_view>

#include "groove_controls.h"
#include "groove_layer.h"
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
  // GL.5: the groove the track uses (null: Off) — shared with every track using it — and the section shown (null:
  // the groove has none).
  const doc::GrooveSlot* groove() const;
  doc::GrooveId grooveId() const;
  const doc::GrooveSection* section() const;
  // The edited layer (the track's: ViewContext::grooveLayer) and a switch of it (a running gesture is stored first).
  doc::GrooveLayer layer() const;
  void setLayer(doc::GrooveLayer l);
  // The section's layers as shown (the gesture's proposal in the edited layer), and the edited layer (its default when
  // off). Without a section: the defaults at bar 1.
  doc::GrooveLayers shownLayers() const;
  doc::Groove shownLayer() const;
  // A layer's default at `at` (groove_layer.h layerDefault over the shared grid at its reference zoom).
  doc::Groove layerDefault(doc::GrooveLayer l, Ticks at, const doc::GrooveLayers* section = nullptr) const;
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
  bool grooveCanAutomate() const override { return grooveId().valid(); }
  void grooveShowAutomation(doc::ParamKind k) override;  // GL.7: under this track
  ViewContext* grooveContext() const override { return &ctx_; }  // MM.1
  std::optional<doc::ParamRef> grooveParam(doc::ParamKind k) const override;

private:
  // The edited layer of the shown section set to `g` (doc::ops::setGrooveLayerHeard): one plain step, or (`gesture`) the
  // running gesture's replacing step.
  bool store(const doc::Groove& g, std::string_view label, bool gesture);

  ViewContext& ctx_;
  doc::TrackId track_;
  mutable std::optional<Ticks> start_;  // the section shown, by its start
  std::optional<LayerGesture> gesture_;
};

}  // namespace pq::views::groove
