#pragma once

// app-8: a stand-in for the Recycle Bin (pq::app::RecycleFn): what is put into it is moved to `dir`/<n>. No test touches the user's.

#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "pq/core/result.h"

namespace pq::test_support {

struct FakeBin {
  struct State {
    std::filesystem::path dir;
    bool refuse = false;                       // off, or too small: nothing is taken
    int calls = 0;
    std::vector<std::filesystem::path> items;  // what came, by its old path
    std::vector<std::filesystem::path> now;    // ... and where it is
  };
  std::shared_ptr<State> state = std::make_shared<State>();
  explicit FakeBin(std::filesystem::path dir) { state->dir = std::move(dir); }
  State* operator->() const { return state.get(); }
  Status operator()(const std::vector<std::filesystem::path>& items) const {
    ++state->calls;
    if (state->refuse) return Error{ErrorCode::Io, "the Recycle Bin is turned off", {}};
    for (const std::filesystem::path& p : items) {
      const std::filesystem::path to = state->dir / std::to_string(state->items.size());
      std::error_code ec;
      std::filesystem::create_directories(to, ec);
      std::filesystem::rename(p, to / p.filename(), ec);
      if (ec) return Error{ErrorCode::Io, ec.message(), {}};
      state->items.push_back(p);
      state->now.push_back(to / p.filename());
    }
    return Ok{};
  }
  size_t named(const std::filesystem::path& name) const {
    size_t n = 0;
    for (const std::filesystem::path& p : state->items) n += p.filename() == name ? 1 : 0;
    return n;
  }
};

}  // namespace pq::test_support
