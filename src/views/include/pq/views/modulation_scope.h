#pragma once

// AQ.6: which of the song's modulated controls a host shows (a panel: its group's; an engine's face: its device's), as
// indexes into views::LiveModulation's targets: the host's own cache for LiveModulation::refresh(scope, key, mine).

#include <cstdint>
#include <vector>

namespace pq::views {

struct ModulationScope {
  uint64_t targets = 0, key = 0;  // the targets and the caller's key `own` was made for (targets 0: nothing yet)
  std::vector<uint32_t> own;
};

}  // namespace pq::views
