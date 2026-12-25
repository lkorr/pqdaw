#pragma once

// VS.4 / VS.4b: what the EQs of the tracks (pq/document/paint_eq.h) do to the picture's sources: PrintPicture::Source::now from
// the document, at every edit, and ::then from what each print was heard through (VisualizerSource::paint).
//   which      every EQ of a track whose doing can be told (PaintEq::tells), not only the one that is painted on. What cannot be
//              told now, or could not then (a band with a cable into it, an Output with a lane), is left out of both: its part
//              of the print stays as it was heard, and the others are predicted all the same.
//   by hand    a lane that is overridden plays the knob (ViewContext::automationOverrides).
//   exact      where nothing but gains and filters follows an EQ. Before a compressor it is an estimate, and what was printed
//              before the edit counts as outdated too until it is played.
//   the same   an EQ that is the same in both is the same object in both, and cancels out: what was printed with the EQs as
//              they are now is drawn as it was printed, at no cost.
//   the fader  VS.34: volume, mute and pan are the last thing before the print, so they are a factor for each side of it whatever the chain does; in
//              both, as the EQs are (doc::PaintMixer). What was printed muted is not turned up, and what was panned away not brought back: there is
//              nothing there. What goes on under a lane is not told (yet).
//   together   of(): what a group's or the master's EQs do to what goes into them. The tracks are tapped before those, so
//              they are in no print of theirs, and there is no `then`. In what is printed after the chain (VS.12) they are: then().
//   the groups' mixers  VS.34: they are in no print of a track either, and dim and move it (doc::groupFaders): those between it and the container in
//              PrintPicture::Source::over, the container's (unless it is in then()) and those above it in overAll(), once for all.
//
// UI thread.

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include "pq/document/paint_eq.h"
#include "pq/views/visualizer_port.h"
#include "print_picture.h"
#include "row_gain.h"

namespace pq::views::visualizer {

class SourceEqs {
public:
  // Fills in .now, .then and .over of `out`, whose i-th source is all[which[i]]. Nothing for a port that does not say what was heard.
  // `container`: the group or the master they all go into together, or invalid; of() is about it.
  // VS.15: a source's gains are where they are heard in its print (VisualizerSource::late), the container's where its lanes are.
  // VS.27: `eqsOf`: doc::trackEqs of a track of `p` (ViewContext::trackEqs: others have read them already), asked where something of it may be new.
  using EqsOf = std::function<std::shared_ptr<const doc::TrackEqs>(doc::TrackId)>;
  void apply(const doc::Snapshot& p, const EqsOf& eqsOf, double sampleRate, std::span<const doc::ParamRef> overridden, std::span<const VisualizerSource> all,
             std::span<const uint32_t> which, doc::TrackId container, std::span<PrintPicture::Source> out);
  // `heard`: the container's own log, where a print after its chain is shown (VS.12): then() is what its EQs were in that one.
  void applyThen(std::shared_ptr<const PaintLog> heard);
  // (With then(), its fader too: it is in that print. What goes into them is seen as loud as it goes in.)
  const RowGainPtr& of() const noexcept { return container_.log != nullptr ? container_.now : container_.eqs; }
  const std::shared_ptr<const PrintedGains>& then() const noexcept { return container_.then; }
  // Valid after applyThen(): the mixers that are over all of them. As a gain (null: none), and the container's EQs with it (without then()), as far as it is
  // the same for both sides; what is not has to go to each of them (PrintPicture::Chain::sides).
  const doc::SideGains& overAll() const noexcept { return over_; }
  const RowGainPtr& outside() const noexcept { return outside_; }
  const RowGainPtr& together() const noexcept { return together_; }
  doc::SideGains panned() const noexcept { return over_.lean() != 0.0f ? over_ : doc::SideGains{}; }
  // VS.13: the EQs themselves of a track of the last apply(), or of its container: also those that make no gain (what a dynamic band
  // does is not known). For the marks (eq_marks.h).
  RowGainPtr marked(doc::TrackId track) const noexcept;
  // VS.34: what the EQs of a track of the last apply() do now, without its fader: over `then` its print is what comes into the mixer (band_level.h).
  // False: the fader cannot be told, and is in neither.
  bool behindEqs(doc::TrackId track, RowGainPtr& out) const noexcept;
  // Whether `p` may give one of them other EQs than the document of the last apply() (a few pointers each).
  bool moved(const doc::Project& p, std::span<const doc::ParamRef> overridden) const noexcept;

private:
  struct Shape {
    std::shared_ptr<const doc::PaintEq> eq;
    RowGainPtr gain;  // null: it does nothing, or it cannot be told
    RowGainPtr mark;  // of what is in the document: the same whether it can or not
  };
  using Shapes = std::vector<Shape>;
  struct Entry {
    const doc::Track* track = nullptr;  // doc_ holds it
    double rate = 0.0;
    LaneTime time;                      // of every gain here
    Shapes is;                          // in the document
    bool beyond = false;                // … and whether cables of other tracks had a say in that (doc::TrackEqs)
    RowGainPtr eqs, marks;              // … together
    doc::PaintMixer mixer;              // in the document
    RowGainPtr fader, now;              // it; with the EQs
    std::shared_ptr<const PaintLog> log;
    Shapes known;                       // every EQ of `log`, once each
    std::vector<std::vector<RowGainPtr>> parts;  // of `then`, one each
    std::vector<std::pair<doc::PaintMixer, RowGainPtr>> faders;  // every other one of `log`, once each
    std::shared_ptr<const PrintedGains> then;
  };
  static Shape shapeOf(std::shared_ptr<const doc::PaintEq> eq, double rate, const LaneTime& time);
  // False: its EQs and its fader are the ones they were. `again`: also when its track is the same.
  bool readNow(const doc::Project& p, const EqsOf& eqsOf, doc::TrackId track, double rate, const LaneTime& time, bool again, Entry& e) const;
  static void readThen(const PaintLog& log, Entry& e);
  doc::Snapshot doc_;
  std::vector<doc::ParamRef> overridden_;
  std::unordered_map<uint32_t, Entry> of_;  // by track id
  doc::TrackId whole_;
  Entry container_;
  bool containerMoved_ = false;
  doc::GroupFaders faders_;
  doc::SideGains over_;
  RowGainPtr outside_, together_, eqsIn_;  // (eqsIn_: the EQs that together_ was made of)
};

}  // namespace pq::views::visualizer
