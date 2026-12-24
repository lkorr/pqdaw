#pragma once

// AF.3, CP.11 (docs/plans/AF.md "Rules"): which track falls asleep next. Pure: the clock, the costs and the project's load
// come from outside (ProjectLink::pumpAutoSleep, once a second; tests: a clock of their own). UI thread.
//
//   muted, or its group is (CP.6b)  kMutedAfter muted and untouched, from half the track threshold on (0.15 %)
//   not heard: others are soloed    kSoloedAfter, the same (CP.6: a short solo does not render the rest of the song)
//   heard                           from the track threshold on (0.3 %), once it has PLAYED untouched for kPayback times the
//                                   audio there is to render, kPlayedLeast at least
//   a busy project                  kBusyAfter untouched, kBusyLeast: from the project threshold (40 %) on, until what
//                                   still runs costs under kBusyLeave of it (30 %)
//
// CP.11: a render costs what the track costs, for as long as the audio it renders. So it has paid for itself once the track
// slept for about that long, whatever the track costs; and what has played for a while will probably play for as long again.
// What the cost has to be worth is the memory: the live side stays loaded as well. The track threshold buys kThresholdBytes
// of recording (1 % of a core: 16 MB), and the recordings of a project take kTogether at most. In a busy project, where CPU is
// what is short, only the sum counts, and up to kTogetherBusy. The most CPU per byte goes first.
//
// One track per call. `load` is what the project would cost with EVERY track awake: decided by what runs now, a project would
// leave the busy state by falling asleep and come back by waking.
//
// Not again and again: a track that failed (its live side and its render disagree, no render, a slow disk), or that was
// woken within kSoon of falling asleep, waits kRetry, then twice as long each time, kRetryMost at most. An edit forgets
// that: the track is another one now. So does a sleep that lasted. One that is heard again (CP.6) finds its render the next
// time; when that was not finished, the wait doubles. CP.11: a track somebody works on is not rendered after every edit: from
// the second edit in a row that ends a sleep before it was worth its render, every wait above is twice as long each time.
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
  static constexpr double kMutedAfter = 3.0, kSoloedAfter = 20.0, kPlayedLeast = 30.0, kBusyAfter = 15.0;  // s
  static constexpr double kPayback = 1.5;    // x the audio to render
  static constexpr float kMutedShare = 0.5f, kBusyLeave = 0.75f;
  static constexpr float kBusyLeast = 0.2f;  // % of a core: under it a render saves nothing worth a file
  static constexpr double kThresholdBytes = 4.8e6;        // of recording the track threshold is worth
  static constexpr uint64_t kTogether = 64'000'000, kTogetherBusy = 256'000'000;  // bytes
  static constexpr double kSoon = 60.0, kRetry = 120.0, kRetryMost = 1920.0;  // s
  static constexpr uint32_t kEditDoublings = 3;           // 8 x the wait at most

  struct Track {
    uint32_t id = 0;
    float cost = 0.0f;     // awake, % of a core
    float saves = 0.0f;    // what of the load goes when it sleeps
    bool may = false;      // nothing else keeps it awake
    bool unheard = false;
    bool muted = false;    // … by a Mute: its own, or its group's (Unheard::Muted)
    bool asked = false;    // it sleeps, or is on its way
    double render = 0.0;   // s of audio its render takes (every lap counts); 0: the last one still holds
    uint64_t bytes = 0;    // … and keeps in memory while it plays
  };

  float trackPercent = 0.3f, projectPercent = 40.0f;

  // The song has played for so long since the last call.
  void play(double seconds) noexcept { played_ += seconds; }
  // Selected, opened, armed, … (`edit`: what it plays changed).
  void touch(uint32_t id, double now, bool edit) {
    State& s = state(id, now);
    s.touched = now, s.played = played_;
    if (edit) s.tries = s.unfinished = 0, s.notBefore = 0.0;
  }
  // Another loop: the render is of no use any more, which is not the track's fault, and how long this one will play is not known.
  void restart(uint32_t id, double now) {
    touch(id, now, false);
    state(id, now).slept = -1.0;
  }
  void slept(uint32_t id, double now) {
    State& s = state(id, now);
    s.slept = now, s.unfinished = 0;
  }
  void ended(uint32_t id, double now, SleepEnd end) {
    State& s = state(id, now);
    const double slept = s.slept;
    s.slept = -1.0;
    if (slept >= 0.0 && now - slept >= std::max(kSoon, s.render)) s.edits = 0;  // it was worth its render
    if (end == SleepEnd::Edited) {
      ++s.edits;
      return touch(id, now, true);
    }
    if (end == SleepEnd::Heard) {
      s.unheard = -1.0;  // (the next mute may come before the next look)
      if (slept < 0.0) s.notBefore = now + std::min(kRetry, kMutedAfter * static_cast<double>(1u << std::min(s.unfinished++, 8u)));
      return;
    }
    if (end == SleepEnd::Woken) touch(id, now, false);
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
    uint64_t taken = 0;
    for (const Track& t : tracks)
      if (t.asked) runs -= t.saves, taken += t.bytes;
    const bool more = busy_ && runs > kBusyLeave * projectPercent;
    struct Ready {
      const Track* track;
      bool own;  // by itself; or only because the project is busy
    };
    std::vector<Ready> ready;
    for (const Track& t : tracks) {
      State& s = state(t.id, now);
      if (!t.unheard) s.unheard = -1.0;
      else if (s.unheard < 0.0) s.unheard = now;
      if (t.asked || !t.may || now < s.notBefore) continue;
      const double idle = now - s.touched, longer = static_cast<double>(1u << std::min(std::max(s.edits, 1u) - 1u, kEditDoublings));
      const bool waited = t.unheard ? std::min(idle, now - s.unheard) >= longer * (t.muted ? kMutedAfter : kSoloedAfter)
                                    : played_ - s.played >= longer * std::max(kPlayedLeast, kPayback * t.render);
      const double least = std::max(t.unheard ? static_cast<double>(kMutedShare) : 1.0, static_cast<double>(t.bytes) / kThresholdBytes);
      const bool own = waited && t.cost >= least * trackPercent;
      if (own || (more && idle >= longer * kBusyAfter && t.cost >= kBusyLeast)) ready.push_back({&t, own});
    }
    const auto perByte = [](const Track& t) { return t.cost / static_cast<double>(std::max<uint64_t>(1, t.bytes)); };
    std::sort(ready.begin(), ready.end(), [&](const Ready& a, const Ready& b) {
      const double x = perByte(*a.track), y = perByte(*b.track);
      return x != y ? x > y : a.track->id < b.track->id;
    });
    const Track* best = nullptr;
    due_.clear();
    for (const Ready& r : ready) {  // (AF.5: also those behind the best)
      if ((best != nullptr && !r.own) || taken + r.track->bytes > (busy_ ? kTogetherBusy : kTogether)) continue;
      taken += r.track->bytes;
      due_.push_back(r.track->id);
      if (best == nullptr) best = r.track;
    }
    if (best == nullptr) return std::nullopt;
    std::sort(due_.begin(), due_.end());
    state(best->id, now).render = best->render;
    return best->id;
  }
  // AF.5: the tracks whose turn has come (by id), the one `next` named among them: what waits while another is rendered. Of a
  // busy project only that one: whether the others have to go is known when it sleeps.
  const std::vector<uint32_t>& due() const noexcept { return due_; }
  bool busy() const noexcept { return busy_; }
  void clear() { states_.clear(), due_.clear(), busy_ = false; }

private:
  struct State {
    double touched = 0.0, notBefore = 0.0;
    double played = 0.0;  // played_ when it was touched
    double render = 0.0;  // Track::render when it was named
    double slept = -1.0;  // since when it sleeps; < 0: it does not
    double unheard = -1.0;  // since when it is not heard; < 0: it is
    uint32_t tries = 0, unfinished = 0;  // renders in a row that it was heard again before the end of
    uint32_t edits = 0;   // edits in a row that ended a request to sleep before it was worth it
  };
  State& state(uint32_t id, double now) { return states_.try_emplace(id, State{.touched = now, .played = played_}).first->second; }
  double played_ = 0.0;  // s the song has played
  std::map<uint32_t, State> states_;
  std::vector<uint32_t> due_;
  bool busy_ = false;
};

}  // namespace pq::app
