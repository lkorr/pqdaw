#pragma once

// AQ.22: what memory reads as that nobody may read, in executables with the replacement operators (pq_alloc_trap: every
// test). Both cost a memset per block (its first MiB: a larger one goes back to the system when freed) and keep nothing,
// so a whole suite runs under them; alloc_trap::PoisonFrees also keeps the blocks, for a few cases at a time.
//
// The shared test main fills freed blocks always (PQ_FILL_FREED=0: not), new ones when PQ_FILL_NEW=1 asks for it. Without
// the first, a use after free mostly read what was still there and passed; now and then another thread had taken the
// memory, and a test that had nothing to do with it crashed.

#include <cstddef>

namespace pq::alloc_trap {

// Blocks freed through operator delete are overwritten with 0xDD, blocks new from operator new with 0xCD (never null, a
// huge size, no plausible number). Set before other threads run.
void fillFreed(bool on) noexcept;
void fillNew(bool on) noexcept;

namespace detail {
void* filledNew(void* p, std::size_t size) noexcept;  // called by operator new; returns p (which may be null)
}

}  // namespace pq::alloc_trap
