#pragma once

// AF.2 / AF.3: how project_link_sleep.cpp and project_link_autosleep.cpp read the reasons of readTrackAwake.
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "pq/app/project_link.h"

namespace pq::app {

constexpr uint32_t bit(StayLive s) noexcept { return 1u << static_cast<uint32_t>(s); }
constexpr uint32_t kCalmReasons = bit(StayLive::Armed) | bit(StayLive::Monitored) | bit(StayLive::Watched) | bit(StayLive::Shown);
// Also of a muted track: a plugin's render would need its instance, a merged unit is two tracks'.
constexpr uint32_t kNeverReasons = ~kSongReasons | bit(StayLive::Plugin) | bit(StayLive::LiveInput);
// What keeps a track live for as long as it is made like this: not what passes (selected, armed, a knob turned over its
// lane), nor frozen by hand.
constexpr uint32_t kLastingReasons = ((1u << static_cast<uint32_t>(StayLive::Count)) - 1u) & ~(kCalmReasons | bit(StayLive::Override) | bit(StayLive::Frozen));
// The first of them for the user, to follow "Not flattened: " (toText's words are the survey's and the tests'). "": none.
std::string_view whyNever(uint32_t why) noexcept;
// Whether nothing of the track's mixer is heard whatever plays.
//   Muted    its own Mute (no lane moves it), or CP.6b: every way from its mixer to the master ends at a mute: its group's, its
//            returns', a group's further on. A cable and a Send X block take the sound before the mixer, through a mute (FZ.6):
//            its own are StayLive::Cable, in kNeverReasons; one out of a group or a return on the way is a way on.
//   Soloed   others are soloed. VS.19: who is only listened to (ProjectLink::listening) is heard; whom that silences counts as if
//            it were not.
enum class Unheard : uint8_t { No, Muted, Soloed };
Unheard whyUnheard(const doc::Project& p, const doc::Track& t, const std::vector<doc::TrackId>* listening);
inline bool trackUnheard(const doc::Project& p, const doc::Track& t, const std::vector<doc::TrackId>* listening) {
  return whyUnheard(p, t, listening) != Unheard::No;
}

// What takes a sound before a mute, by the document's cables; gathered when first asked for.
struct WaysPastMute {
  std::optional<std::vector<uint32_t>> taken;  // the tracks whose mixer output an Audio In takes, ascending
  std::map<uint32_t, bool> inside;             // by group or return: something takes what sounds in it
  uint64_t walks = 0;                          // over every cable
};
// whyUnheard, kept for one version of the document and one choice of listened-to tracks: every sleeper is asked about ten times
// a second and at every edit, and a song has thousands of cables. A version costs its walks once, however many tracks ask.
class UnheardTracks {
public:
  Unheard why(const doc::Snapshot& p, const doc::Track& t, const std::vector<doc::TrackId>* listening);
  uint64_t walks() const noexcept { return ways_.walks; }

private:
  std::weak_ptr<const doc::Project> of_;  // (weak: an old version is not held)
  std::optional<std::vector<doc::TrackId>> to_;
  std::map<uint32_t, Unheard> known_;
  WaysPastMute ways_;
};

}  // namespace pq::app
