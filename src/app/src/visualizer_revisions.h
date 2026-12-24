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
//   record inputs    a track monitoring another one (Monitor In with a cable) follows it, and outdates when the cable comes or goes.
//   Send X, Return X the cables they stand for (doc::busCables), likewise: a block that is gone names nobody any more.
//   plugins          a plugin whose own state moved (its editor, a preset) is not in the document: its track counts as edited.
// A tempo or signature edit outdates every track: notes, synced times and tails fall on other ticks.
//
// VS.4: an edit of an EQ alone whose doing is known exactly (pq/document/paint_eq.h PaintEq::exact, the user's own ones too)
// changes the sound in a way that can be told without playing. Such tracks are named apart: compared once more without those
// EQs they are the same. Not what else hears them: a group's sum has changed by something that is not its own EQ.
// VS.34: so does an edit of the track's volume, its mute or its pan, the last things before its `out` (pq/document/paint_mixer.h). What is said of exact EQs
// here is said of them, too.
//
// VS.12: the master, which is in no list of tracks, is asked for by itself: takeMaster(). What hears a track whose exact EQs alone
// moved (its group, a return, the master) has changed too, but it is again what it was once they are: such ones are named apart
// (takeFed), and who is heard in what: edges().

#include <cstdint>
#include <optional>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "pq/app/freeze_service.h"
#include "pq/document/model.h"

namespace pq::app {

class RevisionTracker {
public:
  // The tracks (ids) whose `out` may sound different in `p` than in the document of the last call; `plugins`: the devices
  // whose own state moved since. The first call: none.
  std::vector<uint32_t> changed(const doc::Snapshot& p, std::span<const doc::DeviceId> plugins = {});
  // Those of them of which only exact EQs moved (sorted). Taken: a second call has none.
  std::vector<uint32_t> takePaintOnly() noexcept { return std::exchange(paintOnly_, {}); }
  // Those of them (sorted) that changed by nothing but exact EQs, at least one of them on a track that is heard in them. Taken too.
  std::vector<uint32_t> takeFed() noexcept { return std::exchange(fed_, {}); }
  // Whether the last call changed what the master puts out, and whether only by its own exact EQs, or by those of others (too).
  enum class Master : uint8_t { Same, PaintOnly, Fed, Changed };
  Master takeMaster() noexcept { return std::exchange(master_, Master::Same); }
  // (from, to), the ids: `from` is heard in `to`, by its output, a send or a cable. Of the last document.
  using Edges = std::vector<std::pair<uint32_t, uint32_t>>;
  const Edges& edges() const noexcept { return edges_; }
  const doc::Snapshot& last() const noexcept { return last_; }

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
    doc::WireVec heard;                 // the cables into it that neither document above tells: changed()
  };
  doc::Snapshot last_;
  std::unordered_map<uint32_t, Node> nodes_;  // by track id
  std::vector<uint32_t> paintOnly_, fed_;
  Edges edges_;
  Master master_ = Master::Same;
};

}  // namespace pq::app
