#pragma once

// AU.2: the app's plugin wake-ups coalesced. Every HostRequests raise / edit calls the waker (a knob drag in a plugin
// editor: one per performEdit), and each wake used to queue its own kPluginPump event, i.e. a full pump per edit.
// Now at most one pump event is queued at a time: request() says whether to queue one, the pump clears the flag as it
// starts (a wake from another thread during the pump queues the next one). A wake made on the pumping thread inside
// the pump (a CLAP plugin calling request_callback from on_main_thread) queues nothing: the 50 ms plugin poll serves
// it, so such a plugin cannot keep the UI thread pumping without end.

#include <atomic>
#include <thread>

namespace pq::app {

class PluginWake {
public:
  // Any thread (the waker): true when the caller must queue the pump event.
  bool request() noexcept {
    if (pumping_.load(std::memory_order_acquire) && std::this_thread::get_id() == pumpThread_) return false;
    return !pending_.exchange(true, std::memory_order_acq_rel);
  }
  // The pumping thread, around its pump.
  void beginPump() noexcept {
    pumpThread_ = std::this_thread::get_id();
    pumping_.store(true, std::memory_order_release);
    pending_.store(false, std::memory_order_release);
  }
  void endPump() noexcept { pumping_.store(false, std::memory_order_release); }

private:
  std::atomic<bool> pending_{false};
  std::atomic<bool> pumping_{false};
  std::thread::id pumpThread_;  // written by the pumping thread before pumping_ is set (read only while it is)
};

}  // namespace pq::app
