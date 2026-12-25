#include "stroke_edit.h"

#include <utility>

namespace pq::views::visualizer {

std::string noRoomFor(const std::optional<doc::PaintEq>& eq, const GrowingStroke& stroke) {
  const doc::BrushWindow over = doc::brushWindow(stroke.mask);
  return doc::noStrokeRoom(eq, over.from, over.to, stroke.dynamic);
}

doc::ops::EditResult strokeEdit(const doc::Project& p, doc::IdSource& ids, const doc::PaintTarget& t, const StrokeFound& found, const std::optional<std::vector<double>>& thresholds) {
  if (found.erased) return doc::ops::eraseStrokes(p, ids, t, *found.erased);
  return doc::ops::paintStroke(p, ids, t, found.fit, thresholds ? *thresholds : std::vector<double>{}, found.under);
}

StrokeMade makeStroke(const StrokeJob& j) {
  constexpr double kLook = 5.0;  // ms between two looks at `stop`
  const auto stopped = [&] { return j.work->stop.load(std::memory_order_relaxed); };
  const auto enough = [&] { return stopped() || j.work->hurry.load(std::memory_order_relaxed); };
  StrokeMade out;
  out.document = j.document;
  out.fit = j.fit;
  if (out.fit == nullptr) {
    StrokeFound found;
    if (j.stroke->erases > 0.0) {
      doc::EraseJob find(j.document, j.eq, j.stroke->mask, j.stroke->erases);
      while (!find.step(kLook))
        if (stopped()) return out;
      found.erased = find.take();
    } else {
      doc::StrokeFitJob find(*j.document, j.eq, j.stroke->mask, j.stroke->dynamic, j.rest);
      if (!find.room()) {
        out.noRoom = noRoomFor(j.eq, *j.stroke);
        return out;
      }
      while (!find.step(kLook))
        if (stopped()) return out;
      found.fit = find.take(), found.under = find.under(), found.folded = find.folded();
    }
    out.fit = std::make_shared<const StrokeFound>(std::move(found));
  }
  j.work->found.store(true, std::memory_order_release);
  if (stopped() || (j.stroke->dynamic && !j.thresholds)) return out;
  doc::IdSource ids = j.ids;
  out.edit = strokeEdit(*j.document, ids, j.target, *out.fit, j.thresholds);
  if (!out.edit->ok() || (*out.edit)->empty()) return out;
  Result<doc::Applied> applied = doc::applyAway(j.document, (*out.edit)->command, j.ids, ids);
  if (!applied.ok()) {
    out.edit = doc::ops::EditResult(applied.error());
    return out;
  }
  out.applied = std::move(applied).value();
  if (j.devices == nullptr || enough()) return out;
  out.plan = std::make_shared<const doc::CablePlan>(*out.applied->after, *j.devices);
  if (j.shown == nullptr || !out.applied->changes.structural() || enough()) return out;
  if (Result<doc::LoweredProject> low = doc::lower(*out.applied->after, doc::viewLowerOptions(j.devices), j.shown.get(), out.plan.get()); low.ok())
    out.lowered = std::make_shared<const doc::LoweredProject>(std::move(low).value());
  return out;
}

}  // namespace pq::views::visualizer
