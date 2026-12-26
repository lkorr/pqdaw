#pragma once

// TU.2: what lights the MOS wheel's circle — every note that sounds in the tuning the wheel edits (the very TuningDef
// its target plays: the clip's, the track's or the main tuning's) becomes MosCircle::noteOn / noteOff of its degree in
// the colour of its Hz. Read on the UI side only (no engine or audio-thread work):
//   - playback: while the transport plays, at each new playhead report, the notes of the clips that play in that
//     tuning under the playhead (the played clips of every MIDI track, doc::forEachClipSegment: the pass the playhead
//     is in, a note sounding from its start for its length, cut at the pass end), their degree and Hz from
//     doc::resolveTrackPitches (cached; rebuilt at most every kRebuildSeconds while the document changes);
//   - the computer keyboard: its held notes (ComputerKeyboard::held, view_change::kLiveNotes) when an armed (or
//     auto-armed) MIDI track that listens to it plays in that tuning (its live clip's, doc::liveClip);
//   - auditions: a note clicked or drawn in the piano roll (ViewContext::audition), when its clip plays in that tuning,
//     for its audition length or until the press ends.
//   - hardware MIDI in (TU.2b): the notes TransportPort::liveMidiNotes() holds (the app's UI-side feed off the MIDI
//     callback, routed as the engine routes them), on a track whose live clip plays in that tuning, at their degree
//     (LiveMidiNote::noteDegree; none with a 12-TET Hz key map) and Hz. The feed runs only while a CircleNotes
//     listens (TransportPort::listenMidiNotes).
// TW.2b: what it lights is any NoteLights (the circle, or for a scale the tuning ring): setLights changes it.
// UI thread only.

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include "pq/document/model.h"
#include "pq/tuning/tuning.h"
#include "pq/views/view_context.h"

namespace pq::views {

class NoteLights;

class CircleNotes {
public:
  static constexpr double kRebuildSeconds = 0.1;
  // `host` asks for the polls while the transport plays (the popover; it forwards onTimer): on the readout grid
  // (Widget::requestReadoutTimer), not a frame request, which would run at every turn of the window's loop whether or
  // not a note changed (AQ.3). BR.tuning-block: `only` valid — only the
  // notes of that track (its playback, the keyboard / MIDI in while it listens, its clips' auditions) light the circle,
  // not every track that shares its tuning (a track's tuning block shows what passes through it).
  CircleNotes(ViewContext& ctx, const TuningTarget& target, NoteLights& lights, ui::Widget& host, doc::TrackId only = {});
  ~CircleNotes();
  CircleNotes(const CircleNotes&) = delete;
  CircleNotes& operator=(const CircleNotes&) = delete;

  // Moves what is lit over to `lights` (the ones lit so far release). The same again: nothing.
  void setLights(NoteLights& lights);

  // The host's onTimer: true when `id` was this poll (the host then follows whatever else plays, a Generator lane).
  bool onTimer(uint32_t id, double now);

  // Ids of the notes lit (tests): one per sounding playback note, held key, audition.
  static uint64_t keyId(uint32_t key) noexcept { return (uint64_t{1} << 56) | key; }
  static uint64_t auditionId(uint64_t serial) noexcept { return (uint64_t{3} << 56) | (serial & ((uint64_t{1} << 56) - 1)); }
  static uint64_t midiId(const LiveMidiNote& n) noexcept {
    return (uint64_t{4} << 56) | (uint64_t{n.trackId} << 24) | (uint64_t{n.port} << 16) | (uint64_t{n.channel} << 8) | n.key;
  }

private:
  struct PlayNote {
    Ticks start = 0, end = 0;
    uint64_t id = 0;
    int64_t degree = 0;
    double hz = 0.0;
  };
  struct PlayClip {
    doc::ClipPtr clip;
    std::vector<PlayNote> notes;  // by start
    Ticks maxLength = 0;          // the longest note: a poll scans only notes starting within it of the playhead
  };
  struct Lit {
    uint64_t id;
    int64_t degree;
    double hz;
  };

  void onView(uint32_t bits);
  void syncKeyboard();
  void syncAudition();
  void syncMidi();
  void rebuildPlayback();
  void pollPlayback(Ticks tick);
  void stopPlayback();
  // Diffs `now` against `was` (by id): noteOn for the new ones and those whose degree changed (TW.1: a new tuning moved the
  // note), noteOff for the gone ones; was = now.
  void apply(const std::vector<Lit>& now, std::vector<Lit>& was);
  const tuning::Tuning* targetTuning();  // built from the target's definition (cached on it)

  bool skips(doc::TrackId t) const noexcept { return only_.valid() && t != only_; }

  ViewContext& ctx_;
  TuningTarget target_;
  doc::TrackId only_{};
  NoteLights* lights_;
  ui::Widget& host_;
  ViewContext::Subscription viewSub_, docSub_;

  std::optional<doc::TuningDef> builtDef_;
  std::optional<tuning::Tuning> built_;

  std::vector<Lit> keysLit_;
  std::vector<Lit> midiLit_;
  uint64_t auditionSeen_ = 0;
  bool auditionReleased_ = true;

  uint32_t poll_ = 0;  // the host's timer of the next poll (0: the transport is stopped)
  bool playDirty_ = true;
  double lastBuild_ = -1.0;
  uint64_t lastSequence_ = ~uint64_t{0};
  std::vector<PlayClip> play_;
  std::vector<Lit> playLit_;
  std::vector<Lit> scratch_;
};

}  // namespace pq::views
