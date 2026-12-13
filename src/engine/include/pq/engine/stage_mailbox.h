#pragma once

// AP.2b / DR.3: new read-only data for a RUNNING note stage (the arpeggiator's degree tables, the Drum Sequencer's
// figures and kit: an edit that must not republish the chain — the pattern keeps its place). One publisher (non-RT:
// post, collect) and the stage's audio thread (take, at a block start). Lock-free: the audio thread keeps the object
// it read last block valid through the block it takes a new one (the arp re-resolves its held notes from the old to
// the new tables) and retires it at its next take into a free retired slot; post and collect free the retired ones
// (nothing is freed on the audio thread, an object is never freed while it reads it). AP.8a (review M1): the retired
// objects are kRetiredSlots slots, so a post racing a take can never leave a newer one untaken until a later edit;
// ProjectLink::collect also frees them, so the slots never fill while edits stop.

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace pq::engine {

template <class T>
class StageMailbox {
public:
  static constexpr uint32_t kRetiredSlots = 4;
  StageMailbox() = default;
  StageMailbox(const StageMailbox&) = delete;
  StageMailbox& operator=(const StageMailbox&) = delete;
  ~StageMailbox() {
    delete pending_.load();
    for (auto& r : retired_) delete r.load();
    delete prev_;
    delete current_;
  }
  // Non-RT (frees the retired / an untaken object).
  void post(std::unique_ptr<T> next) {
    collect();
    delete pending_.exchange(next.release(), std::memory_order_acq_rel);  // never taken: nobody read it
  }
  // Non-RT: frees the retired objects (the audio thread no longer reads them).
  void collect() {
    for (auto& r : retired_) delete r.exchange(nullptr, std::memory_order_acq_rel);
  }
  // RT-safe: the newest posted object (null: none, or no free retired slot: next block). The one it replaces stays
  // valid until the next take.
  const T* take() noexcept {
    if (pending_.load(std::memory_order_acquire) == nullptr) return nullptr;
    if (prev_ != nullptr) {  // the one replaced at the last take: not read since that block; into a free slot
      for (auto& r : retired_)
        if (r.load(std::memory_order_acquire) == nullptr) {
          r.store(prev_, std::memory_order_release);
          prev_ = nullptr;
          break;
        }
      if (prev_ != nullptr) return nullptr;  // every slot waits for collect(): next block
    }
    T* t = pending_.exchange(nullptr, std::memory_order_acq_rel);
    if (t == nullptr) return nullptr;
    prev_ = current_;  // still read in this block
    current_ = t;
    return t;
  }
  bool pending() const noexcept { return pending_.load(std::memory_order_acquire) != nullptr; }

private:
  std::atomic<T*> pending_{nullptr};
  std::array<std::atomic<T*>, kRetiredSlots> retired_{};
  T* current_ = nullptr;  // audio thread: the one played
  T* prev_ = nullptr;     // audio thread: the one it replaced (read in the block of the take)
};

}  // namespace pq::engine
