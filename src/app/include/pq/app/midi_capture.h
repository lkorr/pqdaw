#pragma once

// Capture MIDI (T6.9; docs/plans/M6.md "### T6.9"): the clips Capture MIDI (Ctrl+Shift+C, the control bar's button)
// makes from what the listening tracks played without recording. The engine writes every note a listening track plays
// into the track's engine::CaptureRing (pq/engine/live_input.h "Capture MIDI"; the playback link owns the rings and
// reads them, pq/app/project_link.h "Capture MIDI"); planCapture turns those notes into doc::ops::CapturedClip's.
//
// Per track, the notes considered are those after the track's last capture and within the last 10 minutes
// (engine::kCaptureSeconds). Their last PHRASE is taken: the notes after the last silence of at least 2 bars (at the
// song tempo) between a note's end and the next note-on.
//   Playing (or stopped, when the whole phrase was played while the transport ran): only the notes played while it ran;
//   each note lands on the song tick it was played against — exactly where Record would put it: the record tap's law
//   (engine time − live latency − output latency, mapped to the song, minus the PDC total; pq/app/project_link.h
//   "Recording"), a loop wrap unwound. The clip spans the phrase's bars, not looped.
//   BR.AN: a phrase played over several passes of the arrangement loop is UNFOLDED — each loop wrap between two notes
//   (the song sample jumping back while the engine time runs on) puts what follows one loop length later — so the
//   passes lie one after another in ONE long clip (they were stacked onto the loop). The track's Hz-mode clips are copied
//   in as they played under each pass (cut at their pass ends and the take's end): the take is the music that was
//   heard. Arrangement time folds inside the loop, so such a take goes after the track's last clip, on a bar
//   (CapturePlan::note says where). A note still held ends at `now` (the capture point).
//   Stopped: the tempo is inferred from the phrase's onsets (every track's) by media::estimateTempo (the IOI core of
//   tempo detection; velocities weight the onsets); it becomes the song tempo only when the project has no clips, else
//   the song tempo stays and the notes keep their real time at it. The first note-on (of all tracks) is the clip's first
//   downbeat; the clip goes to the bar of the insert marker, looped, its length the phrase rounded to bars
//   (round((last onset − first onset + one beat) / bar), at least 1).
//   AQ.20: on a track with a groove both are written through the groove's inverse, as Record's takes are (GR.6): the clip
//   plays what was played.
// Identities: what the ring kept at the note-on (doc::playedIdentity: Keys the key's Degree; Hz its frozen Cents plus
// the note-on bend, as Record does; never the tuning or the track's mode as they are at Capture). A note still held
// ends at `now`. VP.10b: the notes' movements the ring kept (its points: bends, MPE pressure / poly aftertouch, CC 74)
// become their NoteCurves pitch / pressure / timbre by Record's rule (app::movesToCurves), on the notes' own ticks.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/core/time.h"
#include "pq/document/edit_clips.h"
#include "pq/document/input_map.h"
#include "pq/engine/live_input.h"

namespace pq::app {

struct CaptureTiming {
  double sampleRate = 48000.0;
  int64_t now = 0;           // engine time now (LiveInput::engineNow): where a held note ends
  int64_t noteBack = 0;      // live latency + output latency (frames): a note was heard against the song this earlier
  int64_t pdc = 0;           // the master's PDC total (frames)
  bool playing = false;      // the transport runs
  Ticks insertMarker = 0;    // stopped: the clip goes to this tick's bar
  bool loop = false;         // the arrangement loop is on (its wrap is unwound)
  Ticks loopStart = 0, loopEnd = 0;
  int64_t rampFrames = 0;    // VP.10b: the live input's bend / expression glide (LiveInput::bendRampFrames)
};

struct CaptureTrack {
  doc::TrackId track;
  std::span<const engine::CapturedNote> notes;  // in sequence order (CaptureRing::read)
  std::span<const engine::CapturedPoint> points;  // VP.10b: their movements (CaptureRing::readPoints), in order
  uint64_t pointsLostBefore = 0;  // VP.13b (L17): CaptureRing::pointsLostBefore (notes below it may miss movements)
};

struct CapturePlan {
  std::vector<doc::ops::CapturedClip> clips;  // empty: nothing to capture
  std::optional<double> bpm;                  // the song tempo to set first (stopped, a project without clips)
  double inferredBpm = 0.0;                   // stopped: what the onsets said (0: too few)
  uint32_t curvesLost = 0;                    // VP.13b (L17): captured notes whose movements the ring overwrote (some)
  std::string note;                           // BR.AN: where an unfolded loop take went, for the status line ("" none)
};

// Not RT code (UI thread).
CapturePlan planCapture(const doc::Project& p, std::span<const CaptureTrack> tracks, const CaptureTiming& t);

}  // namespace pq::app
