#pragma once

// AF.2 / AF.3: how project_link_sleep.cpp and project_link_autosleep.cpp read the reasons of readTrackAwake.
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
// Nothing of the track's mixer is heard whatever plays: it is muted (and no lane moves that), or others are soloed. A
// Send X block feeds its bus before the mixer, through a mute (FZ.6): StayLive::Cable, in kNeverReasons, keeps it awake.
// VS.19: who is only listened to (ProjectLink::listening) is heard; whom that silences counts as if it were not.
bool trackUnheard(const doc::Project& p, const doc::Track& t, const std::vector<doc::TrackId>* listening);

}  // namespace pq::app
