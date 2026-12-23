#pragma once

// Edits that are still being worked out (doc::LateEdits), without the brush that has them: each is a command that waits.

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/store.h"

namespace pq::test_support {

class FakeLateEdits final : public doc::LateEdits {
public:
  explicit FakeLateEdits(doc::DocumentStore& store) : store_(store) { store_.setLateEdits(this); }
  ~FakeLateEdits() override { store_.setLateEdits(nullptr); }
  FakeLateEdits(const FakeLateEdits&) = delete;
  FakeLateEdits& operator=(const FakeLateEdits&) = delete;

  void add(doc::Command c) { waiting_.push_back(std::move(c)); }
  bool land() {  // the first, as if its work were through
    const doc::Command c = std::move(waiting_.front());
    waiting_.erase(waiting_.begin());
    return store_.dispatchLate(c).ok();
  }
  int finished = 0;  // finishLate()'s calls

  size_t late() const noexcept override { return waiting_.size(); }
  std::string_view lateLabel() const noexcept override { return "Late"; }
  void finishLate() override {
    ++finished;
    while (!waiting_.empty()) (void)land();
  }
  void dropLate() override { waiting_.pop_back(); }

private:
  doc::DocumentStore& store_;
  std::vector<doc::Command> waiting_;
};

}  // namespace pq::test_support
