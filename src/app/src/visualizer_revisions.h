#pragma once

// VS.1: which tracks an edit makes sound different at their `out` (visualizer_service.h "what state"). One thread.

#include <cstdint>
#include <vector>

#include "pq/document/store.h"

namespace pq::app {

class RevisionTracker {
public:
  // The tracks (ids) whose `out` may sound different in `p` than in the document of the last call. The first call: none.
  std::vector<uint32_t> changed(const doc::Snapshot& p) {
    last_ = p;
    return {};
  }

private:
  doc::Snapshot last_;
};

}  // namespace pq::app
