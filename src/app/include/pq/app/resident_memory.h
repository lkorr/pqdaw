#pragma once

// PF.9b: keeps the audio path's memory resident while an audio stream runs (ticket 2026-12-08_20-53-17, Q?-PF.9-a →
// option 2). Under machine memory pressure Windows trims a process's working set; a device thread that then touches
// a trimmed engine page waits on a page fault (the ticket: 94 ms between callbacks, working set 76.6 MB of 1450 MB
// private). While a (real) stream runs, AudioOutput's control thread gives the process a HARD working-set minimum
// (SetProcessWorkingSetSizeEx, QUOTA_LIMITS_HARDWS_MIN_ENABLE | QUOTA_LIMITS_HARDWS_MAX_DISABLE): the memory manager
// never trims it below that, so other processes page first.
//
// What the minimum does and does not do: it is a floor on the COUNT of resident pages, not a lock on given pages. It
// keeps whatever is resident; it brings nothing back. No pre-faulting is needed: the audio path's pages (the
// engine's program, arenas, tables, JIT code, the device buffers) are touched every period, so they are resident when
// the minimum is set at the stream's start, and within the process the trimmer takes the least recently used pages
// first: the hot ones go last. Pages trimmed while the stream was suspended fault back once on the first callbacks
// after a resume (as before) and then stay.
//
// Sizing (residentTarget): the working set when the stream starts + headroom, rounded up to kResidentStep, capped:
//   headroom = max(kResidentMinHeadroom (64 MB), working set / 8): a recompile builds the next program beside the
//              running one and a sample load or a larger project grows the engine between two checks; 64 MB is ≈ ¼ of
//              a fresh run's working set (≈ 275 MB), ⅛ scales it for big projects.
//   cap      = min(kResidentCapBytes (1 GiB), physical RAM / 8): a huge project cannot starve the machine (a 16 GB
//              machine gives ≤ 1 GiB to pqdaw's floor, an 8 GB one ≤ 1 GiB, a 4 GB one ≤ 512 MB). Above the cap the
//              hottest pages still stay (least recently used goes first).
// Re-sizing (residentNext, checked every kResidentCheckSeconds while the stream runs): raised when the working set
// has grown past the minimum (the project grew: a compile swapped in a larger engine, samples loaded); a trimmed
// process sits AT its minimum, never above it, so memory pressure alone never ratchets it up. Lowered (hysteresis)
// when the working set + 2 × headroom is below it (a smaller project). Released when the stream stops (suspend,
// device change, close): the soft limits come back, nothing is trimmed by the release.
//
// Failure (no SeIncreaseWorkingSetPrivilege, the system cannot guarantee the pages): logged once to stderr, the
// stream keeps running unprotected, retried every kResidentRetrySeconds while it runs.
//
// Threads: ResidentMemory's start / tick / release run on one thread (AudioOutput's control thread); state() from any.

#include <atomic>
#include <cstdint>

namespace pq::app {

inline constexpr uint64_t kResidentMiB = uint64_t{1} << 20;
inline constexpr uint64_t kResidentMinHeadroom = 64 * kResidentMiB;
inline constexpr uint64_t kResidentStep = 16 * kResidentMiB;
inline constexpr uint64_t kResidentCapBytes = 1024 * kResidentMiB;
inline constexpr uint64_t kResidentRamFraction = 8;      // cap ≤ physical RAM / 8
inline constexpr double kResidentCheckSeconds = 1.0;     // working-set checks while a stream runs
inline constexpr double kResidentRetrySeconds = 30.0;    // after a refused minimum

uint64_t residentHeadroom(uint64_t workingSet) noexcept;
// physicalRam 0 (unknown): the cap is half of kResidentCapBytes.
uint64_t residentCap(uint64_t physicalRam) noexcept;
uint64_t residentTarget(uint64_t workingSet, uint64_t physicalRam) noexcept;
// The minimum to hold given the one held now (0: none) and the working set now; == current: leave it.
uint64_t residentNext(uint64_t current, uint64_t workingSet, uint64_t physicalRam) noexcept;

// The OS seam (tests fake it). Off the audio thread only.
class WorkingSetApi {
public:
  virtual ~WorkingSetApi() = default;
  // The process's working set and the machine's physical RAM (bytes); false: unknown.
  virtual bool sample(uint64_t& workingSet, uint64_t& physicalRam) = 0;
  // Hard minimum `min` (max soft at `max`): 0 on success, else the OS error code.
  virtual uint32_t setHardMinimum(uint64_t min, uint64_t max) = 0;
  // Back to soft limits: minimum `min`, maximum `max` (never trims). 0 on success.
  virtual uint32_t setSoft(uint64_t min, uint64_t max) = 0;
  // The process's limits before we changed them (min, max). false: unknown.
  virtual bool limits(uint64_t& min, uint64_t& max, bool& hardMin) = 0;
};
WorkingSetApi& osWorkingSet();  // the real process (enables SeIncreaseWorkingSetPrivilege on its first use)

class ResidentMemory {
public:
  explicit ResidentMemory(WorkingSetApi& api) : api_(api) {}
  ResidentMemory(const ResidentMemory&) = delete;
  ResidentMemory& operator=(const ResidentMemory&) = delete;

  void start(double now);    // a stream started: sizes the minimum from the working set now
  void tick(double now);     // while it runs (any rate: checks every kResidentCheckSeconds)
  void release();            // the stream stopped: soft limits again

  struct State {
    bool active = false;     // a stream runs (start without release)
    uint64_t minimum = 0;    // the hard minimum held (0: none)
    uint64_t resizes = 0;    // successful sets since the process started
    uint32_t error = 0;      // the last refusal's OS error (0: none since the last success)
  };
  State state() const noexcept;

private:
  void apply(uint64_t target, double now);

  WorkingSetApi& api_;
  bool active_ = false;
  double nextCheck_ = 0.0;
  bool haveOriginal_ = false;
  uint64_t origMin_ = 0, origMax_ = 0;
  bool logged_ = false;
  std::atomic<bool> activeOut_{false};
  std::atomic<uint64_t> minimum_{0}, resizes_{0};
  std::atomic<uint32_t> error_{0};
};

}  // namespace pq::app
