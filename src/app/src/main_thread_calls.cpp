// VP.4b: calls marshalled onto the main thread (pq/app/main_thread_calls.h).
#include "pq/app/main_thread_calls.h"

#include <chrono>

namespace pq::app {

void MainThreadCalls::setWaker(Waker w, void* user) noexcept {
  std::lock_guard lock(mu_);
  waker_ = w;
  wakerUser_ = user;
}

void MainThreadCalls::call(const std::function<void()>& fn) {
  if (onOwnerThread()) {
    fn();
    return;
  }
  Pending p{&fn, false};
  Waker w = nullptr;
  void* user = nullptr;
  {
    std::lock_guard lock(mu_);
    queue_.push_back(&p);
    w = waker_;
    user = wakerUser_;
  }
  if (w != nullptr) w(user);
  std::unique_lock lock(mu_);
  ran_.wait(lock, [&] { return p.done; });
}

size_t MainThreadCalls::drain() {
  size_t n = 0;
  for (;;) {
    Pending* p = nullptr;
    {
      std::lock_guard lock(mu_);
      if (queue_.empty()) break;
      p = queue_.front();
      queue_.pop_front();
    }
    (*p->fn)();
    ++n;
    {
      std::lock_guard lock(mu_);
      p->done = true;
    }
    ran_.notify_all();
  }
  return n;
}

void MainThreadCalls::drainWhile(const std::function<bool()>& busy) {
  while (busy()) {
    (void)drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  (void)drain();
}

}  // namespace pq::app
