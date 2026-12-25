#include "stroke_edit.h"

#include <chrono>
#include <utility>

namespace pq::views::visualizer {

std::string noRoomFor(const std::optional<doc::PaintEq>& eq, const GrowingStroke& stroke) {
  const doc::BrushWindow over = doc::brushWindow(stroke.mask);
  return doc::noStrokeRoom(eq, over.from, over.to, stroke.dynamic);
}

doc::ops::EditResult strokeEdit(const doc::Project& p, doc::IdSource& ids, const doc::PaintTarget& t, const StrokeFound& found, const std::optional<std::vector<double>>& thresholds, const StrokeHeard* heard) {
  if (found.erased) return doc::ops::eraseStrokes(p, ids, t, *found.erased);
  if (heard != nullptr)
    return doc::ops::finishStroke(p, ids, t, found.fit, thresholds ? *thresholds : std::vector<double>{}, found.under, heard->made, heard->now.get(), heard->tick);
  return doc::ops::paintStroke(p, ids, t, found.fit, thresholds ? *thresholds : std::vector<double>{}, found.under);
}

namespace {
StrokeMade made(const StrokeJob& j) {
  constexpr double kLook = 5.0;  // ms between two looks at `stop`
  const auto stopped = [&] { return j.work->stop.load(std::memory_order_relaxed); };
  const auto enough = [&] { return stopped() || j.work->hurry.load(std::memory_order_relaxed); };
  const bool whole = !j.heard || j.heard->last, reserve = !whole && j.heard->need.any();  // (else a step: its bells are there)
  StrokeMade out;
  out.document = j.document;
  out.fit = j.fit;
  if (whole && out.fit == nullptr) {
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
  if (stopped() || (whole && j.stroke->dynamic && !j.thresholds)) return out;
  doc::IdSource ids = j.ids;
  if (whole) out.edit = strokeEdit(*j.document, ids, j.target, *out.fit, j.thresholds, j.heard ? &*j.heard : nullptr);
  else if (reserve) out.edit = doc::ops::readyStroke(j.heard->base != nullptr ? *j.heard->base : *j.document, ids, j.target, j.heard->need, j.heard->like);
  else out.edit = doc::ops::layBells(*j.document, ids, j.target, j.heard->bells, j.heard->thresholdDb);
  if (!out.edit->ok() || (*out.edit)->empty()) return out;
  Result<doc::Applied> applied = doc::applyAway(j.document, (*out.edit)->command, j.ids, ids);
  if (!applied.ok()) {
    out.edit = doc::ops::EditResult(applied.error());
    return out;
  }
  if (reserve && j.heard->base != nullptr) {
    Result<doc::Applied> under = doc::applyAway(j.heard->base, (*out.edit)->command, j.ids, ids);
    if (!under.ok()) {
      out.edit = doc::ops::EditResult(under.error());
      return out;
    }
    out.base = std::move(under).value();
  }
  out.applied = std::move(applied).value();
  if ((!whole && !reserve) || j.devices == nullptr || enough()) return out;  // (a step is points of lanes: nobody asks for its plan)
  out.plan = std::make_shared<const doc::CablePlan>(*out.applied->after, *j.devices);
  if (j.shown == nullptr || !out.applied->changes.structural() || enough()) return out;
  if (Result<doc::LoweredProject> low = doc::lower(*out.applied->after, doc::viewLowerOptions(j.devices), j.shown.get(), out.plan.get()); low.ok())
    out.lowered = std::make_shared<const doc::LoweredProject>(std::move(low).value());
  return out;
}
}  // namespace

StrokeMade makeStroke(const StrokeJob& job) {
  const auto from = std::chrono::steady_clock::now();
  StrokeMade out = made(job);
  out.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
  return out;
}

}  // namespace pq::views::visualizer
