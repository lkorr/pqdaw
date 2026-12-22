#include "pq/core/thread_role.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace pq {

int threadRolePriority(ThreadRole role) noexcept {
  return role == ThreadRole::Stream ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_ABOVE_NORMAL;
}

void setThreadRole(ThreadRole role) noexcept { SetThreadPriority(GetCurrentThread(), threadRolePriority(role)); }

}  // namespace pq
