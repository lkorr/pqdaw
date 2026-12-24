#pragma once

// AF.3 (docs/plans/AF.md "Rules"): which track falls asleep next. Pure: the clock, the costs and the project's load come
// from outside (ProjectLink::pumpAutoSleep, once a second; tests: a clock of their own). UI thread.
//
//   muted, or its group is (CP.6b)  kMutedAfter muted and untouched, a quarter of the track threshold (0.5 %)
//   not heard: others are soloed    kSoloedAfter, the same (CP.6: a short solo does not render the rest of the song)
//   any track                       kAfter untouched, the track threshold (2 %)
//   a busy project                  kBusyAfter untouched, kBusyLeast: from the project threshold (40 %) on, until what
//                                   still runs costs under kBusyLeave of it (30 %)
// The dearest first, one per call. `load` is what the project would cost with EVERY track awake: decided by what runs now,
// a project would leave the busy state by falling asleep and come back by waking.
//
// Not again and again: a track that failed (its live side and its render disagree, no render, a slow disk), or that was
// woken within kSoon of falling asleep, waits kRetry, then twice as long each time, kRetryMost at most. An edit forgets
// that: the track is another one now. So does a sleep that lasted. One that is heard again (CP.6) finds its render the next
// time; when that was not finished, the wait doubles.
#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace pq::app {

// How a request to sleep ended (ProjectLink::TrackSleep::end).
enum class SleepEnd : uint8_t {
  Woken,   // selected, armed, watched, asked to wake, …
  Edited,  // … by an edit of what it plays
  Heard,   // CP.6: … because it is heard again, and only an unheard track may sleep as it does (chance, a free LFO)
  Failed,  // it could not sleep
};

class SleepPolicy {
public:
  static constexpr double kMutedAfter = 3.0, kSoloedAfter = 20.0, kAfter = 120.0, kBusyAfter = 15.0;  // s
  static constexpr float kMutedShare = 0.25f, kBusyLeave = 0.75f;
  static constexpr float kBusyLeast = 0.2f;  // % of a core: under it a render saves nothing worth a file
  static constexpr double kSoon = 60.0, kRetry = 120.0, kRetryMost = 1920.0;  // s

  struct Track {
    uint32_t id = 0;
    float cost = 0.0f;     // awake, % of a core
    float saves = 0.0f;    // what of the load goes when it sleeps
    bool may = false;      // nothing else keeps it awake
    bool unheard = false;
    bool muted = false;    // … by a Mute: its own, or its group's (Unheard::Muted)
    bool asked = false;    // it sleeps, or is on its way
  };

  float trackPercent = 2.0f, projectPercent = 40.0f;

  // Selected, opened, armed, … (`edit`: what it plays changed).
  void touch(uint32_t id, double now, bool edit) {
    State& s = state(id, now);
    s.touched = now;
    if (edit) s.tries = s.unfinished = 0, s.notBefore = 0.0;
  }
  void slept(uint32_t id, double now) {
    State& s = state(id, now);
    s.slept = now, s.unfinished = 0;
  }
  void ended(uint32_t id, double now, SleepEnd end) {
    State& s = state(id, now);
    const double slept = s.slept;
    s.slept = -1.0;
    if (end == SleepEnd::Edited) return touch(id, now, true);
    if (end == SleepEnd::Heard) {
      s.unheard = -1.0;  // (the next mute may come before the next look)
      if (slept < 0.0) s.notBefore = now + std::min(kRetry, kMutedAfter * static_cast<double>(1u << std::min(s.unfinished++, 8u)));
      return;
    }
    if (end == SleepEnd::Woken) s.touched = now;
    if (end == SleepEnd::Failed || (slept >= 0.0 && now - slept < kSoon)) {
      s.notBefore = now + std::min(kRetryMost, kRetry * static_cast<double>(1u << std::min(s.tries, 8u)));
      ++s.tries;
    } else if (slept >= 0.0) {
      s.tries = 0;
    }
  }

  // The track to ask next (nullopt: none is due). `load` in the CPU meter's %, < 0: not known. Tracks that are not in
  // `tracks` any more are forgotten; one seen for the first time counts as touched now.
  std::optional<uint32_t> next(double now, double load, std::span<const Track> tracks) {
    std::erase_if(states_, [&](const auto& e) { return std::none_of(tracks.begin(), tracks.end(), [&](const Track& t) { return t.id == e.first; }); });
    if (load < 0.0 || load < kBusyLeave * projectPercent) busy_ = false;
    else if (load > projectPercent) busy_ = true;
    double runs = load;
    for (const Track& t : tracks)
      if (t.asked) runs -= t.saves;
    const bool more = busy_ && runs > kBusyLeave * projectPercent;
    const Track* best = nullptr;
    due_.clear();
    for (const Track& t : tracks) {
      State& s = state(t.id, now);
      if (!t.unheard) s.unheard = -1.0;
      else if (s.unheard < 0.0) s.unheard = now;
      if (t.asked || !t.may || now < s.notBefore) continue;
      const double idle = now - s.touched, quiet = std::min(idle, now - s.unheard);
      const bool own = (t.unheard && quiet >= (t.muted ? kMutedAfter : kSoloedAfter) && t.cost >= kMutedShare * trackPercent) ||
                       (idle >= kAfter && t.cost >= trackPercent);
      if (own) due_.push_back(t.id);  // (AF.5: also one that is cheaper than the best)
      if ((own || (more && idle >= kBusyAfter && t.cost >= kBusyLeast)) && (best == nullptr || t.cost > best->cost)) best = &t;
    }
    if (best != nullptr && std::find(due_.begin(), due_.end(), best->id) == due_.end()) due_.push_back(best->id);
    return best != nullptr ? std::optional(best->id) : std::nullopt;
  }
  // AF.5: the tracks whose turn has come, the one `next` named among them: what waits while another is rendered. Of a busy
  // project only that one: whether the others have to go is known when it sleeps.
  const std::vector<uint32_t>& due() const noexcept { return due_; }
  bool busy() const noexcept { return busy_; }
  void clear() { states_.clear(), due_.clear(), busy_ = false; }

private:
  struct State {
    double touched = 0.0, notBefore = 0.0;
    double slept = -1.0;  // since when it sleeps; < 0: it does not
    double unheard = -1.0;  // since when it is not heard; < 0: it is
    uint32_t tries = 0, unfinished = 0;  // renders in a row that it was heard again before the end of
  };
  State& state(uint32_t id, double now) { return states_.try_emplace(id, State{.touched = now}).first->second; }
  std::map<uint32_t, State> states_;
  std::vector<uint32_t> due_;
  bool busy_ = false;
};

}  // namespace pq::app
