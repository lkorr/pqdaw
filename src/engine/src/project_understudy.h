#pragma once

// AF.2: a unit's understudy (project_program.h "Understudies"). Included by project_program.cpp only, once Unit and Slot
// are known; what runs it: project_understudy.inl.

namespace pq::engine {

namespace {
// What two blocks have in common: a the live side, b the understudy's.
struct BlockMatch {
  double aa = 0.0, bb = 0.0, ab = 0.0, ee = 0.0;
};
}  // namespace

struct ProjectProgram::Understudy {
  Understudy() : unit(2) {}
  Unit unit;                                      // a plain unit whose one image is the understudy
  Slot slot;                                      // what it writes (`own`: a subset of the live unit's channels)
  std::vector<std::shared_ptr<BusStore>> stores;  // keeps every bus it reads or writes (a topology may drop one)
  AlignedBuffer<float> saved;                     // its block of every `own` channel while both sides run
  std::vector<uint8_t> savedSilent;               // ... per slot.ownStores entry
  uint64_t graphSeq = 0;                          // the first graph that lets the unit read what it reads
  // Asked by any thread, read by the block's preamble.
  std::atomic<uint8_t> want{static_cast<uint8_t>(SleepWant::Live)};
  std::atomic<uint32_t> calmWindows{kSleepCalmWindows};  // agreement a calm wake waits for
  // Who may touch the live side's image, voices and notes while it does not run: the audio thread (Rough: as they were
  // left; Clean: cleared) or clearSleeper (Clearing); Held: the audio thread's, also while it runs again (a clearSleeper
  // that saw the unit asleep and comes late finds nothing to take).
  enum : uint8_t { Rough, Clean, Clearing, Held };
  std::atomic<uint8_t> live{Rough};
  // Audio thread.
  std::optional<uint8_t> held;                    // what `live` was when hold() took it (none: not held)
  SleepPhase phase = SleepPhase::Live;
  uint32_t pos = 0, len = 1;                      // of a fade
  uint32_t ran = 0;                               // frames in this phase
  float rho = 1.0f;                               // the fade's correlation
  BlockMatch match;                               // the running window
  uint32_t matchFrames = 0;
  uint32_t windows = 0, agreed = 0, sounded = 0;  // measured in this phase; the last ones in a row that agree (and sound)
  float lastRho = 1.0f;
  uint32_t dry = 0;                               // frames for which its clips held less than kSleepAheadSeconds
  // Published.
  std::atomic<uint8_t> pubPhase{0};
  std::atomic<uint32_t> pubWindows{0}, pubAgreed{0}, pubSounded{0};
  std::atomic<float> pubDb{0.0f};                 // the last sounding window: difference / level
  std::atomic<uint32_t> pubEvicted{0};
  std::atomic<uint8_t> pubStarved{0};             // the audio thread's own Urgent (SleepInfo::starved)

  SleepWant wanted() const noexcept {  // RT-safe
    return pubStarved.load(std::memory_order_relaxed) != 0 ? SleepWant::Urgent : static_cast<SleepWant>(want.load(std::memory_order_acquire));
  }
  void enter(SleepPhase p) noexcept {  // RT-safe
    phase = p;
    ran = 0;
    match = {};
    matchFrames = windows = agreed = sounded = 0;
    pubWindows.store(0, std::memory_order_relaxed);
    pubAgreed.store(0, std::memory_order_relaxed);
    pubSounded.store(0, std::memory_order_relaxed);
    pubPhase.store(static_cast<uint8_t>(p), std::memory_order_release);
  }
  void fade(SleepPhase p, uint32_t frames, float r) noexcept {  // RT-safe
    enter(p);
    pos = 0;
    len = std::max(1u, frames);
    rho = r;
  }
  // The audio thread takes the live side (never waits): what it was, or nothing while it is being cleared.
  std::optional<uint8_t> claim() noexcept {  // RT-safe
    uint8_t s = live.load(std::memory_order_acquire);
    if (s != Clearing && live.compare_exchange_strong(s, Held, std::memory_order_acq_rel)) return s;
    return std::nullopt;
  }
  // A topology switch takes the live sides it touches before it changes anything; give() hands one back.
  bool hold() noexcept {  // RT-safe
    if (!held) held = claim();
    return held.has_value();
  }
  void give() noexcept {  // RT-safe
    if (held) live.store(*held, std::memory_order_release);
    held.reset();
  }
  bool bothRun() const noexcept { return phase != SleepPhase::Live && phase != SleepPhase::Asleep; }
};

}  // namespace pq::engine
