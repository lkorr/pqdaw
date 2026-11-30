#pragma once

// VP.4b (ARCHITECTURE "Plugin hosting" → "Main thread"): calls marshalled onto the main thread. A plugin's lifecycle
// (create, activate, state, deactivate, destroy) belongs on the main thread (VST3 / CLAP threading rules); an offline
// render (Export Audio's worker) owns plugin instances of its own, so its PluginPool runs those calls through here: the
// worker queues the call, wakes the main thread (the waker: the app's kPluginPump event) and waits; the main thread
// runs it in drain() (ProjectLink::pumpPlugins). A call made on the owner thread runs at once.
//
// Whoever owns the main thread must keep draining while it waits for a thread that may call (ExportService's
// destructor joins its worker with drainWhile).
//
// Not RT code.

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>

namespace pq::app {

class MainThreadCalls {
public:
  using Waker = void (*)(void* user) noexcept;
  MainThreadCalls() : owner_(std::this_thread::get_id()) {}  // the constructing thread is the main thread
  MainThreadCalls(const MainThreadCalls&) = delete;
  MainThreadCalls& operator=(const MainThreadCalls&) = delete;

  // Any thread: what wakes the main thread to drain (null: nothing; the main thread polls).
  void setWaker(Waker w, void* user) noexcept;
  bool onOwnerThread() const noexcept { return std::this_thread::get_id() == owner_; }
  // Any thread: runs `fn` on the main thread and returns once it ran (on the main thread itself: at once).
  void call(const std::function<void()>& fn);
  // Main thread: runs every queued call; how many ran.
  size_t drain();
  // Main thread: drains while `busy()` holds (polled every millisecond), then once more.
  void drainWhile(const std::function<bool()>& busy);

private:
  struct Pending {
    const std::function<void()>* fn = nullptr;
    bool done = false;
  };
  const std::thread::id owner_;
  std::mutex mu_;
  std::condition_variable ran_;
  std::deque<Pending*> queue_;
  Waker waker_ = nullptr;
  void* wakerUser_ = nullptr;
};

}  // namespace pq::app
