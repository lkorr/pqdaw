#pragma once

// The app's UI poster for a test (views::ViewContext::setUiPoster): what is posted, from any thread, runs when the test pumps.
// Make it before the context: workers post until that is gone.

#include <chrono>
#include <cstddef>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace pq::test_support {

class UiQueue {
public:
  std::function<void(std::function<void()>)> poster() {
    return [this](std::function<void()> f) {
      std::lock_guard lock(m_);
      q_.push_back(std::move(f));
    };
  }
  // Runs what was posted so far; how many.
  size_t pump() {
    std::vector<std::function<void()>> now;
    {
      std::lock_guard lock(m_);
      now.swap(q_);
    }
    for (const auto& f : now) f();
    return now.size();
  }
  // Pumps until `done()`; false after `seconds`.
  template <class Done>
  bool until(const Done& done, double seconds = 30.0) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (!done()) {
      if (std::chrono::steady_clock::now() > end) return false;
      if (pump() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
  }

private:
  std::mutex m_;
  std::vector<std::function<void()>> q_;
};

}  // namespace pq::test_support
