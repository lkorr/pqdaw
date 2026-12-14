// GL.2: one track's groove as the circuit's groove block edits it (track_groove.h).

#include "track_groove.h"

#include <algorithm>
#include <cmath>

#include "pq/core/grid.h"
#include "pq/document/commands.h"
#include "pq/document/edit_ops.h"
#include "pq/views/view_context.h"

namespace pq::views::groove {

TrackGroove::TrackGroove(ViewContext& ctx, doc::TrackId track) : ctx_(ctx), track_(track) {
  // The edited layer: the one the section has when it has only one (else the beat layer).
  if (const doc::GrooveRegion* r = section())
    if (r->groove.beat.period < 2 && r->groove.bar.period >= 2) layer_ = doc::GrooveLayer::Bar;
}

const doc::GrooveRegion* TrackGroove::section() const {
  const doc::Snapshot& p = ctx_.doc();
  if (!p) return nullptr;
  const std::vector<doc::GrooveRegion>& regs = p->timeline->grooveRegions;
  if (start_)
    for (const doc::GrooveRegion& r : regs)
      if (r.target == track_ && r.range.start == *start_) return &r;
  // Not (or no longer) there: the section under the playhead, else the track's first.
  const Ticks at = ctx_.transport().playhead().tick;
  const doc::GrooveRegion* first = nullptr;
  for (const doc::GrooveRegion& r : regs) {
    if (r.target != track_) continue;
    if (first == nullptr) first = &r;
    if (at >= r.range.start && at < r.range.end) {
      first = &r;
      break;
    }
  }
  start_ = first != nullptr ? std::optional<Ticks>(first->range.start) : std::nullopt;
  return first;
}

void TrackGroove::setLayer(doc::GrooveLayer l) {
  if (l == layer_) return;
  if (gesture_) grooveEnd(true);
  layer_ = l;
}

doc::Groove TrackGroove::layerDefault(doc::GrooveLayer l, Ticks at) const {
  const doc::Snapshot& p = ctx_.doc();
  const TimeSignature sig = p ? p->timeline->sigMap.signatureAt(at) : TimeSignature{};
  return l == doc::GrooveLayer::Bar ? doc::grooveDivide(ticksPerBar(sig), 8) : doc::grooveDivide(ticksPerBeat(sig), 4);
}

doc::GrooveLayers TrackGroove::shownLayers() const {
  const doc::GrooveRegion* r = section();
  doc::GrooveLayers l = r != nullptr ? r->groove : doc::GrooveLayers{};
  if (gesture_ && gesture_->shown) doc::grooveLayer(l, layer_) = *gesture_->shown;
  return l;
}

doc::Groove TrackGroove::shownLayer() const {
  if (gesture_ && gesture_->shown) return *gesture_->shown;
  const doc::GrooveRegion* r = section();
  if (r != nullptr)
    if (const doc::Groove& g = doc::grooveLayer(r->groove, layer_); g.period >= 2) return g;
  return layerDefault(layer_, r != nullptr ? r->range.start : 0);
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
  doc::GrooveRegion r;
  r.range = createRange();
  r.target = track_;
  doc::grooveLayer(r.groove, layer_) = layerDefault(layer_, r.range.start);
  const doc::ops::EditResult e = doc::ops::addGrooveRegion(*ctx_.doc(), r);
  if (!e) {
    ctx_.setStatus("Groove: " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  if (Status s = ctx_.store().dispatch(e->command); !s) {
    ctx_.setStatus("Groove: " + s.error().message);
    return false;
  }
  start_ = r.range.start;
  return true;
}

bool TrackGroove::setMode(int32_t mode) {
  const doc::GrooveRegion* cur = section();
  const doc::Groove g = shownLayer();
  if (cur == nullptr || !g.mos.on()) return false;
  const doc::Groove next = doc::grooveSetRotation(g, mode);
  if (next == g) return false;
  return store(withLayer(*cur, next), "Groove Mode", false);
}

doc::GrooveRegion TrackGroove::withLayer(const doc::GrooveRegion& cur, const doc::Groove& g) const {
  doc::GrooveRegion r = cur;
  doc::grooveLayer(r.groove, layer_) = doc::normalizeGroove(g);
  r.groove = doc::normalizeGrooveLayers(std::move(r.groove));
  if (const Ticks per = doc::grooveLayersPeriod(r.groove); per >= 2 && per != doc::grooveLayersPeriod(cur.groove)) {
    const Ticks len = cur.range.end - cur.range.start;
    const Ticks cycles = std::max<Ticks>(1, static_cast<Ticks>(std::llround(static_cast<double>(len) / static_cast<double>(per))));
    r.range.end = r.range.start + cycles * per;
  }
  return r;
}

bool TrackGroove::store(const doc::GrooveRegion& r, std::string_view label, bool replacing) {
  const doc::GrooveRegion* cur = section();
  if (cur == nullptr || r == *cur) return false;
  const doc::TrackId self[1] = {track_};
  const doc::ops::EditResult e = doc::ops::setGrooveSections(*ctx_.doc(), self, cur->range.start, r, self, std::string(label));
  if (!e) {
    ctx_.setStatus(std::string(label) + ": " + e.error().message);
    return false;
  }
  if (e->empty()) return false;
  start_ = r.range.start;
  doc::DocumentStore& st = ctx_.store();
  const Status s = replacing ? st.dispatchReplacing(e->command) : st.dispatch(e->command);
  if (!s) {
    ctx_.setStatus(std::string(label) + ": " + s.error().message);
    return false;
  }
  return true;
}

void TrackGroove::grooveBegin(std::string label) {
  if (section() == nullptr) return;
  if (gesture_) grooveEnd(true);
  gesture_ = Gesture{doc::normalizeGroove(shownLayer()), std::nullopt, std::move(label), false};
}

void TrackGroove::groovePreview(const doc::Groove& g) {
  if (!gesture_) return;
  const doc::Groove n = doc::normalizeGroove(g);
  if (gesture_->shown && *gesture_->shown == n) return;
  gesture_->shown = n;
  const doc::GrooveRegion* cur = section();
  if (cur == nullptr) return;
  doc::DocumentStore& st = ctx_.store();
  if (!gesture_->open) {
    if (st.inGesture() || !st.beginGesture(gesture_->label)) return;  // another gesture holds the store: the end stores it
    gesture_->open = true;
  }
  (void)store(withLayer(*cur, n), gesture_->label, true);
}

void TrackGroove::grooveEnd(bool commit) {
  if (!gesture_) return;
  const Gesture g = std::move(*gesture_);
  gesture_.reset();
  doc::DocumentStore& st = ctx_.store();
  if (g.open) {
    if (st.inGesture()) (void)(commit ? st.commitGesture() : st.cancelGesture());  // ONE undo step (or none)
  } else if (commit && g.shown) {
    if (const doc::GrooveRegion* cur = section()) (void)store(withLayer(*cur, *g.shown), g.label, false);
  }
}

void TrackGroove::grooveApply(const doc::Groove& g, std::string_view label) {
  if (const doc::GrooveRegion* cur = section()) (void)store(withLayer(*cur, g), label, false);
}

void TrackGroove::grooveStatus(std::string text) { ctx_.setStatus(std::move(text)); }

}  // namespace pq::views::groove
