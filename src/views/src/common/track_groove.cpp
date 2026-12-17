// GL.2: one track's groove as the circuit's groove block edits it (track_groove.h).

#include "track_groove.h"

#include <algorithm>
#include <cmath>

#include "pq/core/grid.h"
#include "pq/document/commands.h"
#include "pq/document/edit_ops.h"
#include "pq/views/devices/knob_curve_menu.h"
#include "pq/views/view_context.h"

namespace pq::views::groove {

TrackGroove::TrackGroove(ViewContext& ctx, doc::TrackId track) : ctx_(ctx), track_(track) {
  // The edited layer: the one the section has when the groove's is off there.
  if (const doc::GrooveSection* r = section()) ctx_.followGrooveLayer(grooveId(), r->groove);
}

const doc::GrooveSlot* TrackGroove::groove() const {
  const doc::Snapshot& p = ctx_.doc();
  return p ? doc::trackGroove(*p, track_) : nullptr;
}

doc::GrooveId TrackGroove::grooveId() const {
  const doc::GrooveSlot* g = groove();
  return g != nullptr ? g->id : doc::GrooveId{};
}

const doc::GrooveSection* TrackGroove::section() const {
  const doc::GrooveSlot* g = groove();
  if (g == nullptr) return nullptr;
  if (start_)
    for (const doc::GrooveSection& r : g->sections)
      if (r.range.start == *start_) return &r;
  // Not (or no longer) there: the section under the playhead, else the groove's first.
  const Ticks at = ctx_.transport().playhead().tick;
  const doc::GrooveSection* first = nullptr;
  for (const doc::GrooveSection& r : g->sections) {
    if (first == nullptr) first = &r;
    if (at >= r.range.start && at < r.range.end) {
      first = &r;
      break;
    }
  }
  start_ = first != nullptr ? std::optional<Ticks>(first->range.start) : std::nullopt;
  return first;
}

doc::GrooveLayer TrackGroove::layer() const {
  const doc::GrooveSection* r = section();
  return ctx_.grooveLayer(grooveId(), r != nullptr ? &r->groove : nullptr);
}

void TrackGroove::setLayer(doc::GrooveLayer l) {
  if (l == layer()) return;
  if (gesture_) grooveEnd(true);
  ctx_.setGrooveLayer(grooveId(), l);
}

doc::Groove TrackGroove::layerDefault(doc::GrooveLayer l, Ticks at, const doc::GrooveLayers* section) const {
  const doc::Snapshot& p = ctx_.doc();
  if (!p) return groove::layerDefault(l, TimeSignature{}, 0, section);
  const TimeSigMap& sigs = p->timeline->sigMap;
  return groove::layerDefault(l, sigs.signatureAt(at), gridCell(referenceGrid(ctx_.grid(), sigs), at), section);
}

doc::GrooveLayers TrackGroove::shownLayers() const {
  const doc::GrooveSection* r = section();
  doc::GrooveLayers l = r != nullptr ? r->groove : doc::GrooveLayers{};
  if (gesture_ && gesture_->shown) doc::grooveLayer(l, layer()) = *gesture_->shown;
  return l;
}

doc::Groove TrackGroove::shownLayer() const {
  if (gesture_ && gesture_->shown) return *gesture_->shown;
  const doc::GrooveSection* r = section();
  if (r != nullptr)
    if (const doc::Groove& g = doc::grooveLayer(r->groove, layer()); g.period >= 2) return g;
  return layerDefault(layer(), r != nullptr ? r->range.start : 0, r != nullptr ? &r->groove : nullptr);
}

TickRange TrackGroove::createRange() const {
  const doc::Snapshot& p = ctx_.doc();
  if (!p) return {0, kTicksPerWhole};
  if (p->loop.enabled && p->loop.end > p->loop.start) return {std::max<Ticks>(0, p->loop.start), p->loop.end};
  Ticks end = 0;
  doc::forEachTrack(*p, [&](const doc::Track& t, const doc::Track*) {
    for (const doc::ClipSlot& c : t.clips) end = std::max(end, c.end());
  });
  // Rounded up to a bar line, at least 4 bars.
  const TimeSigMap& sigs = p->timeline->sigMap;
  const int64_t bars = std::max<int64_t>(4, sigs.ticksToBarBeat(std::max<Ticks>(end - 1, 0)).bar + 1);
  return {0, sigs.barToTicks(bars)};
}

bool TrackGroove::create() {
  if (section() != nullptr) return false;
  const doc::GrooveSlot* g = groove();
  if (g == nullptr) {
    ctx_.setStatus("Groove: this track's groove is Off (pick one with the groove chip)");
    return false;
  }
  doc::GrooveSection r;
  r.range = createRange();
  doc::grooveLayer(r.groove, layer()) = layerDefault(layer(), r.range.start);
  if (!storeEdit(ctx_, doc::ops::addGrooveSection(*ctx_.doc(), g->id, r), "Groove")) return false;
  start_ = r.range.start;
  return true;
}

bool TrackGroove::setMode(int32_t mode) {
  const doc::Groove g = shownLayer();
  if (section() == nullptr || !g.mos.on()) return false;
  const doc::Groove next = doc::grooveSetRotation(g, mode);
  if (next == g) return false;
  return store(next, "Groove Mode", false);
}

bool TrackGroove::store(const doc::Groove& g, std::string_view label, bool gesture) {
  const doc::GrooveSection* cur = section();
  if (cur == nullptr) return false;
  const doc::GrooveId self[1] = {grooveId()};
  const doc::ops::EditResult e = doc::ops::setGrooveLayer(*ctx_.doc(), self, *cur, layer(), g, std::string(label));
  return gesture ? gesture_->dispatch(ctx_, e) : storeEdit(ctx_, e, label);
}

void TrackGroove::grooveBegin(std::string label) {
  if (section() == nullptr) return;
  if (gesture_) grooveEnd(true);
  LayerGesture g;
  g.base = doc::normalizeGroove(shownLayer());
  g.label = std::move(label);
  gesture_ = std::move(g);
}

void TrackGroove::groovePreview(const doc::Groove& g) {
  if (!gesture_) return;
  const doc::Groove n = doc::normalizeGroove(g);
  if (gesture_->shown && *gesture_->shown == n) return;
  gesture_->shown = n;
  (void)store(n, gesture_->label, true);
}

void TrackGroove::grooveEnd(bool commit) {
  if (!gesture_) return;
  LayerGesture g = std::move(*gesture_);
  gesture_.reset();
  if (g.open) g.finish(ctx_, commit);
  else if (commit && g.shown) (void)store(*g.shown, g.label, false);  // the store was busy during the gesture: one plain step now
}

void TrackGroove::grooveApply(const doc::Groove& g, std::string_view label) { (void)store(g, label, false); }

void TrackGroove::grooveStatus(std::string text) { ctx_.setStatus(std::move(text)); }

void TrackGroove::grooveMidiItems(doc::ParamKind k, std::vector<ui::MenuItem>& items) {  // MM.1
  const doc::GrooveId g = grooveId();
  if (g.valid()) appendMidiLearnItems(items, ctx_, doc::ParamRef::groove(k, g, layer()));
}

void TrackGroove::grooveShowAutomation(doc::ParamKind k) {
  const doc::GrooveId g = grooveId();
  if (g.valid()) ctx_.showAutomation(track_, doc::ParamRef::groove(k, g, layer()));
}

}  // namespace pq::views::groove
