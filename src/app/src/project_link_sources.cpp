// VS.1: the Visualizer's sources through the playback link (pq/engine/source_taps.h, pq/app/visualizer_service.h): each
// track's source slot, the layouts' busView, the slots' latencies, and whether what was edited is what plays.

#include "pq/app/project_link.h"

#include "pq/engine/source_taps.h"

#include <algorithm>
#include <cstdlib>

namespace pq::app {

// A slot belongs to a track from the edit that adds it to the one that deletes it. A deleted track's slot is given out
// again only once every edit up to its deletion has landed (editsLanded): until then the audio thread may still run a
// topology in which the slot means the deleted track, whose sound would go to the new one.
void ProjectLink::syncSourceSlots(const doc::Project& p, bool reset) {  // UI thread, before the edit is published
  const bool landed = editsLanded();  // (of the edits before this one)
  std::lock_guard lock(mutex_);
  if (landed && !sourceRetired_.empty()) {
    sourceFree_.insert(sourceFree_.end(), sourceRetired_.begin(), sourceRetired_.end());
    sourceRetired_.clear();
    std::sort(sourceFree_.begin(), sourceFree_.end(), std::greater<>());  // the lowest is taken first (back)
  }
  std::unordered_map<uint32_t, uint32_t> next;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    if (!reset)  // (track ids restart per project)
      if (const auto it = sourceSlots_.find(t.id.value); it != sourceSlots_.end()) {
        next.emplace(t.id.value, it->second);
        sourceSlots_.erase(it);
        return;
      }
    uint32_t slot = engine::kNoSourceSlot;
    if (!sourceFree_.empty()) {
      slot = sourceFree_.back();
      sourceFree_.pop_back();
    } else if (sourceNext_ < engine::kMaxSourceSlots) {
      slot = sourceNext_++;
    } else {
      return;  // no source: never printed
    }
    next.emplace(t.id.value, slot);
  });
  for (const auto& [id, slot] : sourceSlots_) sourceRetired_.push_back(slot);
  sourceSlots_ = std::move(next);
}

uint32_t ProjectLink::sourceSlot(doc::TrackId id) const {
  std::lock_guard lock(mutex_);
  const auto it = sourceSlots_.find(id.value);
  return it != sourceSlots_.end() ? it->second : engine::kNoSourceSlot;
}

void ProjectLink::viewBuses(engine::ProjectLayout& layout) const {  // compile path: layout.busView
  layout.busView.assign(layout.busKey.size(), engine::kNoSourceSlot);
  std::lock_guard lock(mutex_);
  for (size_t b = 0; b < layout.busKey.size(); ++b) {
    const std::string& k = layout.busKey[b];
    if (k.size() <= 4 || !k.ends_with(":out")) continue;
    if (const auto it = sourceSlots_.find(static_cast<uint32_t>(std::strtoul(k.c_str(), nullptr, 10))); it != sourceSlots_.end())
      layout.busView[b] = it->second;
  }
}

void ProjectLink::sourceLatenciesLocked(const engine::ProjectLayout& layout, const std::vector<double>& busLatency, const std::vector<int32_t>& delays) {  // mutex_ held
  std::unordered_map<uint32_t, SourceTime> next;
  for (size_t b = 0; b < layout.busView.size() && b < busLatency.size(); ++b) {
    if (layout.busView[b] == engine::kNoSourceSlot) continue;
    const uint32_t unit = b < layout.busProducer.size() ? layout.busProducer[b] : engine::kNoUnit;
    const SourceTime t{busLatency[b], unit < delays.size() ? static_cast<double>(delays[unit]) : 0.0};
    if (!(t == SourceTime{})) next.emplace(layout.busView[b], t);
  }
  if (next == sourceLatency_) return;
  sourceLatency_ = std::move(next);
  sourceLatencySerial_.fetch_add(1, std::memory_order_release);
}

double ProjectLink::sourceLatency(uint32_t slot) const {
  std::lock_guard lock(mutex_);
  const auto it = sourceLatency_.find(slot);
  return it != sourceLatency_.end() ? it->second.latency : 0.0;
}

double ProjectLink::sourceDelay(uint32_t slot) const {
  std::lock_guard lock(mutex_);
  const auto it = sourceLatency_.find(slot);
  return it != sourceLatency_.end() ? it->second.delay : 0.0;
}

void ProjectLink::notePlayed() {
  const uint64_t last = compiled_.load(std::memory_order_relaxed);
  if (last == played_ || !deferred_.empty() || !jitHeld_.empty()) return;
  played_ = last;
  std::lock_guard lock(mutex_);
  playedDoc_ = loweredFrom_;
}

doc::Snapshot ProjectLink::playedDoc() const {
  std::lock_guard lock(mutex_);
  return playedDoc_;
}

uint64_t ProjectLink::landedUpTo() {  // UI thread
  // VS.54: of a compile that waits, runs or failed nothing is heard; the last one that worked plays on, unless something below says that it
  // is not there yet. That one is asked for first: a compile says what it leaves open before it says that it is done.
  uint64_t upTo = compiled_.load(std::memory_order_acquire);
  {
    std::lock_guard lock(mutex_);
    if (latencyReplan_) return 0;
    upTo = pending_ || busy_ ? std::min(upTo, asks_ - 1) : asks_;
  }
  if (anyDeferred_.load(std::memory_order_acquire)) return 0;
  {
    std::lock_guard lock(loadMutex_);
    if (loadsPending_ > 0) return 0;  // a sample on its way plays silence
  }
  {
    std::lock_guard lock(convMutex_);
    if (!convJobs_.empty() || convBusy_) return 0;
  }
  if (tables_ != nullptr && !tables_->idle()) return 0;  // (not waitIdle: it would end a drag's deferred build early)
  {
    // An edit held for its JIT image (LinkConfig::interpretBudget): the image before it plays on. (Never waited for: a
    // delivery that has the lock is itself something on its way; a compile says what it found held, and what it holds.)
    const std::unique_lock lock(compileMutex_, std::try_to_lock);
    if (!lock) upTo = std::min(upTo, heldMeanwhile_.load(std::memory_order_acquire));
    else if (!jitHeld_.empty()) upTo = std::min(upTo, played_);
  }
  const engine::ProjectProgram* program = engine_ != nullptr ? engine_->program() : nullptr;
  if (program == nullptr || program->topologyPending()) return 0;
  bool waits = false;
  for (uint32_t u = 0; u < program->numUnits() && !waits; ++u) waits = program->queued(u) != 0;
  // A JIT image that was built while the engine slept: its delivery, on another thread, may not wake it. Now it is taken in
  // silence, not at the next Play with a crossfade out of the old sound. (Once: there may be no device to wake.)
  const bool wake = waits && !imageWoken_ && engine_->asleep();
  imageWoken_ = waits && (imageWoken_ || wake);
  if (wake) engine_->wake();
  // At the end: what fails takes compiled_ back and says so here before it lets go of what was asked for above.
  if (compileBroken_.load(std::memory_order_acquire)) upTo = std::min({upTo, compiled_.load(std::memory_order_acquire), asks_ - 1});
  return waits ? 0 : upTo;
}

bool ProjectLink::editGrowing() const noexcept {
  const doc::LateEdits* const late = ctx_ != nullptr ? ctx_->store().lateEdits() : nullptr;
  return late != nullptr && late->growing();
}

void ProjectLink::setSourceWatch(SourceWatch* watch) { sourceWatch_ = watch; }

std::span<const doc::ParamRef> ProjectLink::overriddenAutomation() const noexcept {
  return ctx_ != nullptr ? ctx_->automationOverrides() : std::span<const doc::ParamRef>();
}

const std::vector<doc::TrackId>* ProjectLink::listening() const noexcept { return ctx_ != nullptr ? ctx_->listening() : nullptr; }

}  // namespace pq::app
