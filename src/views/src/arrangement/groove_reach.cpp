// BR25.C: the groove window's line (GrooveStrip::reach): what of the selection the grooves move and how far, or why nothing
// does and the click that helps; and the steps a beat's pattern starts with (doc::grooveSteps). The counting is
// pq/document/groove_reach.h, once per document change; the hits are those the playback analysed (none: nothing waits).

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <utility>

#include "groove_strip.h"
#include "groove_window.h"
#include "internal.h"
#include "pq/core/grid.h"
#include "pq/document/edit_clips.h"
#include "pq/media/transients.h"

namespace pq::views::arrangement {

namespace {

doc::SampleHits hitsOf(const ViewContext& ctx, const doc::Project& p) {
  return [&ctx, &p](doc::SampleId id) -> std::shared_ptr<const std::vector<double>> {
    const doc::SampleRef* s = doc::findSample(p, id);
    const media::TransientsPtr t = s != nullptr ? media::transientCache().find(s->contentHash, s->frames, ctx.sampleTime(id)) : nullptr;
    return t != nullptr ? std::shared_ptr<const std::vector<double>>(t, &t->onsets) : nullptr;
  };
}

std::string of(uint32_t moved, uint32_t all, const char* what) {
  return (moved == all ? std::to_string(all) : std::to_string(moved) + " of " + std::to_string(all)) + " " + what + (all == 1 ? "" : "s");
}

constexpr double kFirstSwing = 50.0;  // percent: heard at once, not a caricature

}  // namespace

void GrooveStrip::findSteps(const doc::Project& p, Ticks start) {
  const TimeSigMap& sigs = p.timeline->sigMap;
  const Ticks beat = ticksPerBeat(sigs.signatureAt(start));
  const Ticks cell = groove::gridCell(Grid(view_.context().grid(), sigs, view_.pxPerTick()), start);
  steps_ = doc::grooveSteps(p, tracks_, {start, want_.end}, beat, groove::gridDivisions(beat, cell), hitsOf(view_.context(), p));
}

GrooveStrip::Reach GrooveStrip::reach() const {
  Reach out;
  const doc::Snapshot& p = view_.context().doc();
  if (!p || tracks_.empty()) return out;
  if (counted_.doc != p || counted_.tracks != tracks_ || !(counted_.range == want_))
    counted_ = {p, tracks_, want_, doc::grooveReach(*p, tracks_, want_, hitsOf(view_.context(), *p))};
  const doc::GrooveReach& r = counted_.reach;
  if (r.all() == 0) {
    out.text = "Nothing to move: these bars hold no notes and no audio clips";
    return out;
  }
  if (!r.grooved) {
    out.text = shown().mos.on() ? "Straight, so nothing moves yet: drag Hardness or Swing"
                                : "Straight, so nothing moves yet: drag Swing or pick a pattern";  // (Even: no hardness)
    if (region() != nullptr) {
      out.act = Reach::Act::Swing;
      out.button = "Add Swing";
      out.help = "Swings this pattern by 50 %: every second step plays late. Change it with the Swing slider.";
    }
    return out;
  }
  const size_t held = r.held.size(), still = r.unwarped.size();
  std::string why, brief;  // (brief: behind what does move)
  if (held != 0) {
    why = std::to_string(held) + (held == 1 ? " audio clip keeps the groove it was recorded with" : " audio clips keep the groove they were recorded with");
    brief = std::to_string(held) + (held == 1 ? " clip keeps its recorded groove" : " clips keep their recorded groove");
  } else if (still != 0) {
    why = "Warp is off on " + std::to_string(still) + (still == 1 ? " audio clip, so only its start can" : " audio clips, so only their starts can");
    brief = std::to_string(still) + (still == 1 ? " clip has Warp off" : " clips have Warp off");
  }
  if (r.moved() != 0) {
    out.text = "Moves ";
    if (r.notes != 0) out.text += of(r.notesMoved, r.notes, "note");
    if (r.clips != 0) out.text += (r.notes != 0 ? ", " : "") + of(r.clipsMoved, r.clips, "audio clip");
    if (r.sequencers != 0) out.text += std::string(r.notes + r.clips != 0 ? ", " : "") + (r.sequencers == 1 ? "the Drum Sequencer" : std::to_string(r.sequencers) + " Drum Sequencers");
    if (r.notesMoved + r.clipsMoved != 0) {
      char ms[32];
      std::snprintf(ms, sizeof ms, r.maxMs < 10.0 ? ", up to %.1f ms" : ", up to %.0f ms", r.maxMs);
      out.text += ms;
    }
    if (!why.empty()) out.text += ". " + brief;
  } else if (!why.empty()) {
    out.text = "Nothing moves: " + why;
  } else {
    const doc::Groove& g = shown();
    const bool beat = region() != nullptr && layer() == doc::GrooveLayer::Beat && groups_.size() == 1;
    out.text = beat ? "Nothing moves: all of it starts on the beat. Pattern Bar moves the beats" : "Nothing moves: all of it starts where this groove stays in time";
    if (beat && g.divisions > 2) {
      const int64_t n = doc::grooveSteps(*p, tracks_, {start_, want_.end}, g.period, g.divisions, hitsOf(view_.context(), *p));
      if (n < g.divisions) {
        out.act = Reach::Act::Steps;
        out.steps = n;
        out.text = "Nothing moves: these steps are finer than what plays here";
        out.button = "Use " + std::to_string(n) + " Steps";
        out.help = "Every second step moves, and nothing plays on those. Fewer, longer steps reach the notes and hits that are there.";
      }
    }
  }
  if (!why.empty()) {
    out.act = Reach::Act::Follow;
    out.clips = r.held;
    out.clips.insert(out.clips.end(), r.unwarped.begin(), r.unwarped.end());
    out.button = out.clips.size() == 1 ? "Move It Too" : "Move Them Too";
    out.help = "Turns Warp on for the audio clips that stay behind and lets their hits follow the groove. One that already "
               "holds a groove, because it was recorded or rendered with one, then gets this one on top. One undo step.";
  }
  return out;
}

bool GrooveStrip::reachAct() {
  if (gesture_) endGesture(true);
  const Reach r = reach();
  ViewContext& ctx = view_.context();
  switch (r.act) {
    case Reach::Act::None: return false;
    case Reach::Act::Swing: return setGroove(groove::withSwingPercent(shown(), kFirstSwing), "Groove Swing");
    case Reach::Act::Steps: return setDivisions(r.steps);
    case Reach::Act::Follow: break;
  }
  const doc::AudioWarp mode = ctx.viewPrefs().defaultWarpMode;
  if (!groove::storeEdit(ctx, doc::ops::moveWithGroove(*ctx.doc(), r.clips, doc::isWarped(mode) ? mode : doc::AudioWarp::Beats), "Move with Groove")) return false;
  refresh();
  return true;
}

}  // namespace pq::views::arrangement
