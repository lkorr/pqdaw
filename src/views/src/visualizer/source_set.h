#pragma once

// VS.2: which sources the Visualizer shows (pure functions; UI thread).
//   nothing soloed          the top-level groups and tracks, and the returns that sound
//   exactly one group solo  its members
//   else                    the soloed tracks (the outermost: what is in a soloed group is in the group's sound)
// A double-click on a group's name splits it (its members instead, without soloing), a click on a name shows only that
// source, Esc or the way back undoes the last of these; a change of the solo state ends them, but for a group all of it is in.
// VS.34: what is heard is what is shown there too: of a group's members, or of several tracks, those that are soloed or have it in them
// (one group alone: its members), as long as one is and nobody is looked at alone.
// VS.33: selected() is the pick that shows what is selected in the arrangement, by the same rule as a solo; several tracks stay just those.
// VS.4b: reveal() shows a track alone, or everything, wherever the picture was and whatever is soloed. paintedOn(): whose EQ
// the EQ tools draw on: you paint on what you look at.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "pq/views/visualizer_port.h"

namespace pq::views::visualizer {

class SourcePick {
public:
  // Clicked: only this one; clicked again: all of them.
  void toggleOnly(doc::TrackId t);
  void split(doc::TrackId group);
  // This one alone (invalid: everything there is). False: it is not in `all`, nothing changes.
  bool reveal(std::span<const VisualizerSource> all, std::span<const doc::TrackId> soloed, doc::TrackId t);
  // What `tracks` (the selection) say is to be shown, whatever was picked before: one track alone, a group's members, several tracks
  // just those (the outermost), and none, or none that is in `all` (the master, a track without a sound): as if nothing was picked.
  static SourcePick selected(std::span<const VisualizerSource> all, std::span<const doc::TrackId> soloed, std::span<const doc::TrackId> tracks);
  // The solo went from `was` to `now`: that ends the pick, but for a group (or several tracks) all of the solo is in, or was in before it ended.
  void resolo(std::span<const VisualizerSource> all, std::span<const doc::TrackId> was, std::span<const doc::TrackId> now);
  void inSpiteOfSolo() noexcept { everything_ = true; }
  // Undoes the last pick; false: there is none.
  bool back();
  doc::TrackId only() const noexcept { return only_; }
  doc::TrackId splitGroup() const noexcept { return split_.empty() ? doc::TrackId{} : split_.back(); }
  const std::vector<doc::TrackId>& several() const noexcept { return several_; }  // just these; empty: no such pick
  bool everything() const noexcept { return everything_; }  // of the group or of the song, in spite of what is soloed
  bool narrows() const noexcept { return only_.valid() || !split_.empty() || !several_.empty(); }
  friend bool operator==(const SourcePick&, const SourcePick&) noexcept = default;
  // Drops what is gone from `all` (a deleted track, a group without members).
  void prune(std::span<const VisualizerSource> all);

private:
  std::vector<doc::TrackId> split_;  // outermost first
  std::vector<doc::TrackId> several_;
  doc::TrackId only_;
  bool everything_ = false;
};

inline constexpr size_t kMaxShown = 64;

// Indices into `all`, in its order, kMaxShown at most. `soloed`: the soloed tracks of the document. What only()
// leaves out is still in the list (the names keep their places; it just is not drawn). `cut`: there are more than kMaxShown.
std::vector<uint32_t> shownSources(std::span<const VisualizerSource> all, std::span<const doc::TrackId> soloed, const SourcePick& pick, bool* cut = nullptr);
bool hasMembers(std::span<const VisualizerSource> all, doc::TrackId group) noexcept;

// Whose sound is in the picture when `drawn` is: one source: its own; all members of a group (as many as are shown at most):
// the group's; everything there is: the master's. (A single one is itself, also when it is all there is, unless the `master` is
// asked for.)
struct PaintedOn {
  enum class What : uint8_t { Nothing, One, Group, Master };
  What what = What::Nothing;
  doc::TrackId track;   // One, Group
  std::string refusal;  // Nothing: why
};
PaintedOn paintedOn(std::span<const VisualizerSource> all, std::span<const uint32_t> drawn, bool master = false);

}  // namespace pq::views::visualizer
