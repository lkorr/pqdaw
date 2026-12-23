#pragma once

// VS.1: which tracks an edit makes sound different at their `out`, the point the Visualizer taps (visualizer_service.h
// "what state"). One thread (the analysis worker: a document is immutable, and the newest one is compared with the last
// one compared, so the steps of a drag that come in between cost nothing).
//
// What a MIDI or audio track gives its mixer is decided by the freeze service, for renders (pq/app/freeze_service.h:
// FreezeSource::unchangedIn, then freezeDocument + sameRenderDocument): names, colours, panels, unplayed takes, unused
// tunings and grooves do not count. (Nor does the group it stands in, which the freeze document names: a kept track holds
// its resolved tuning and groove itself, so its contribution is compared out of its groups.) Its render is taken BEFORE the
// mixer and the tap is after it, so this adds:
//   the mixer        volume, pan, its law, mute, Track Delay, their lanes, the cables into it. Not solo (an edit of what is
//                    listened to), not arm and monitoring beyond what the freeze document holds, not where it goes.
//   sums             a group, a return, the master: its own blocks, lanes, cables and mixer (compared by the same
//                    sameRenderDocument, as a document of that one track), and everything that reaches it: outdated when a
//                    contributor is, or when what contributes changed.
//   record inputs    a track monitoring another one (Monitor In with a cable) follows it.
//   plugins          a plugin whose own state moved (its editor, a preset) is not in the document: its track counts as edited.
// A tempo or signature edit outdates every track: notes, synced times and tails fall on other ticks.

#include <cstdint>
#include <optional>
#include <span>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "pq/app/freeze_service.h"
#include "pq/document/model.h"

namespace pq::app {

class RevisionTracker {
public:
  // The tracks (ids) whose `out` may sound different in `p` than in the document of the last call; `plugins`: the devices
  // whose own state moved since. The first call: none.
  std::vector<uint32_t> changed(const doc::Snapshot& p, std::span<const doc::DeviceId> plugins = {});

private:
  // (a contributor, the send it comes by: level, pre-fader, its lane)
  using Feed = std::tuple<uint32_t, float, bool, const doc::AutomationLane*>;
  struct Node {
    const doc::Track* track = nullptr;  // in last_
    bool active = true;                 // it and every group above it
    FreezeSource source;                // a MIDI / audio track's own contribution
    std::optional<doc::Project> own;
    doc::Project local;                 // its mixer; of a sum its blocks too
    std::vector<Feed> feeds;            // a sum's
  };
  doc::Snapshot last_;
  std::unordered_map<uint32_t, Node> nodes_;  // by track id
};

}  // namespace pq::app
