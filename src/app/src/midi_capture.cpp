// T6.9: Capture MIDI's clips (pq/app/midi_capture.h).
#include "pq/app/midi_capture.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "pq/app/recording.h"
#include "pq/document/clip_time.h"
#include "pq/media/tempo_detect.h"
#include "pq/document/edit_clips.h"
#include "pq/document/region_groove.h"

namespace pq::app {

namespace {

using engine::CapturedNote;
using Notes = std::vector<const CapturedNote*>;

int64_t endOf(const CapturedNote& n, int64_t now) noexcept {
  return n.endTime == engine::kCaptureOpen ? std::max(now, n.engineTime + 1) : n.endTime;
}

// The notes after the last silence of at least `gap` frames (a note's end to the next note-on), by note-on time.
Notes lastPhrase(Notes v, int64_t gap, int64_t now) {
  std::stable_sort(v.begin(), v.end(), [](const CapturedNote* a, const CapturedNote* b) { return a->engineTime < b->engineTime; });
  size_t begin = 0;
  int64_t maxEnd = std::numeric_limits<int64_t>::min();
  for (size_t i = 0; i < v.size(); ++i) {
    if (i > 0 && v[i]->engineTime - maxEnd >= gap) begin = i;
    maxEnd = std::max(maxEnd, endOf(*v[i], now));
  }
  return Notes(v.begin() + static_cast<std::ptrdiff_t>(begin), v.end());
}

Ticks barFloor(const TimeSigMap& sm, Ticks t) noexcept { return sm.barToTicks(sm.ticksToBarBeat(t).bar); }
Ticks barCeil(const TimeSigMap& sm, Ticks t) noexcept {
  const Ticks f = barFloor(sm, t);
  return f == t ? t : sm.barToTicks(sm.ticksToBarBeat(t).bar + 1);
}

doc::Note noteOf(const CapturedNote& n, Ticks start, Ticks length) {
  doc::Note out;
  out.start = start;
  out.length = std::max<Ticks>(1, length);
  out.pitch = doc::playedIdentity(n.id, n.bendCents);  // M6 review M4 / M5
  out.velocity = std::clamp(n.velocity, 1.0f, 127.0f);
  out.releaseVelocity = n.endTime == engine::kCaptureOpen ? 64.0f : std::clamp(n.release, 0.0f, 127.0f);
  return out;
}

// VP.10b: note n's curves from the ring's points (Record's rule), `ticksOf` mapping an engine time to a clip tick
// (`onTick`: the note's own). False: it has none.
bool curvesOf(const CapturedNote& n, std::span<const engine::CapturedPoint> points, int64_t now, int64_t rampFrames,
              double sr, Ticks onTick, const std::function<Ticks(int64_t)>& ticksOf, doc::NoteCurves& out) {
  const tuning::PitchId pitch = doc::playedIdentity(n.id, n.bendCents);
  const float base = pitch.kind() == tuning::PitchKind::Cents && pitch != n.id ? n.bendCents : 0.0f;
  NoteMoves mv;
  mv.start = n.engineTime;
  mv.end = endOf(n, now);
  mv.startCents = n.bendCents - base;
  mv.startPressure = n.pressure;
  mv.startTimbre = n.timbre;
  const auto lo = std::lower_bound(points.begin(), points.end(), n.seq,
                                   [](const engine::CapturedPoint& p, uint64_t s) { return p.note < s; });
  for (auto it = lo; it != points.end() && it->note == n.seq; ++it) {
    if (it->kind == engine::CaptureMove::Bend) mv.bend.push_back({it->engineTime, it->value - base});
    else (it->kind == engine::CaptureMove::Pressure ? mv.pressure : mv.timbre).push_back({it->engineTime, it->value});
  }
  if (mv.bend.empty() && mv.pressure.empty() && mv.timbre.empty() && mv.startCents == 0.0f && mv.startPressure == 0.0f &&
      mv.startTimbre == engine::kDefaultTimbre)
    return false;
  movesToCurves(mv, onTick, ticksOf, rampFrames, static_cast<int64_t>(std::llround(kBendCurveSpacingSeconds * sr)), out);
  return !out.empty();
}

// The points sorted by note (stable: each note's in time order), for curvesOf's search.
std::vector<engine::CapturedPoint> byNote(std::span<const engine::CapturedPoint> points) {
  std::vector<engine::CapturedPoint> v(points.begin(), points.end());
  std::stable_sort(v.begin(), v.end(), [](const engine::CapturedPoint& a, const engine::CapturedPoint& b) { return a.note < b.note; });
  return v;
}

}  // namespace

CapturePlan planCapture(const doc::Project& p, std::span<const CaptureTrack> tracks, const CaptureTiming& t) {
  CapturePlan plan;
  const TempoMap& tm = p.timeline->tempoMap;
  const TimeSigMap& sm = p.timeline->sigMap;
  const double sr = t.sampleRate;
  const int64_t oldest = t.now - static_cast<int64_t>(engine::kCaptureSeconds * sr);
  // The silence that ends a phrase: 2 bars at the song tempo where the capture looks (the playhead's song position is
  // not known here: the insert marker's; the gap only separates phrases, it need not be exact).
  const Ticks at = std::max<Ticks>(0, t.insertMarker);
  const Ticks twoBars = 2 * ticksPerBar(sm.signatureAt(at));
  const auto gap = static_cast<int64_t>(std::llround((tm.ticksToSeconds(at + twoBars) - tm.ticksToSeconds(at)) * sr));

  struct Stopped {
    const CaptureTrack* track;
    Notes notes;
  };
  std::vector<Stopped> stopped;
  // AQ.20: played against the song as it sounds: written where the track's groove brings it back there (Record's rule,
  // GR.6: the inverse of the groove). As played it went through the groove a second time.
  const doc::RegionWarps regions(p);
  auto written = [](const TimeWarp& groove, Ticks played) { return groove.identity() ? played : groove.inv(played); };
  const int64_t loopS0 = tm.ticksToSamples(t.loopStart, sr), loopS1 = tm.ticksToSamples(t.loopEnd, sr);
  for (const CaptureTrack& ct : tracks) {
    Notes cand;
    for (const CapturedNote& n : ct.notes)
      if (n.engineTime >= oldest && (!t.playing || n.songSample >= 0)) cand.push_back(&n);
    if (cand.empty()) continue;
    Notes phrase = lastPhrase(std::move(cand), gap, t.now);
    for (const CapturedNote* n : phrase) plan.curvesLost += n->seq < ct.pointsLostBefore ? 1u : 0u;  // VP.13b (L17)
    const bool songTimed = std::all_of(phrase.begin(), phrase.end(), [](const CapturedNote* n) { return n->songSample >= 0; });
    if (!songTimed) {
      stopped.push_back({&ct, std::move(phrase)});
      continue;
    }
    // On the song ticks it was played against (Record's law; see the file comment). BR.AN: over a loop, the passes
    // UNFOLDED — a note k wraps after the phrase's first lands k loop lengths later (the song sample jumps back by one
    // loop per wrap while the engine time runs on), so the passes lie one after another instead of stacked.
    const bool looping = t.loop && loopS1 > loopS0 && t.loopEnd > t.loopStart;
    const int64_t loopFrames = loopS1 - loopS0;
    const Ticks loopTicks = t.loopEnd - t.loopStart;
    std::vector<int64_t> wraps(phrase.size(), 0);
    for (size_t i = 1; looping && i < phrase.size(); ++i) {
      const int64_t back = (phrase[i]->engineTime - phrase[i - 1]->engineTime) - (phrase[i]->songSample - phrase[i - 1]->songSample);
      wraps[i] = wraps[i - 1] + std::max<int64_t>(0, std::llround(static_cast<double>(back) / static_cast<double>(loopFrames)));
    }
    const int64_t passes = phrase.empty() ? 0 : wraps.back();  // wraps inside the phrase (0: one pass, as before)
    std::vector<doc::Note> notes;
    std::vector<doc::NoteCurves> curves;  // VP.10b
    const std::vector<engine::CapturedPoint> pts = byNote(ct.points);
    const TimeWarp groove = regions.noteWarp(ct.track);
    auto tickAt = [&](int64_t sample) { return written(groove, static_cast<Ticks>(std::llround(tm.samplesToTicks(sample, sr)))); };
    Ticks lo = std::numeric_limits<Ticks>::max(), hi = 0;
    for (size_t i = 0; i < phrase.size(); ++i) {
      const CapturedNote* n = phrase[i];
      int64_t song = n->songSample - t.noteBack;
      // Heard before the wrap the note played after: one pass, at the loop's end; unfolded, the previous pass's end
      // (the unfolding below adds the loop already).
      if (passes == 0 && looping && n->songSample >= loopS0 && n->songSample < loopS1 && song < loopS0) song += loopFrames;
      song -= t.pdc;
      const int64_t endSong = song + (endOf(*n, t.now) - n->engineTime);
      const Ticks unfold = static_cast<Ticks>(wraps[i]) * loopTicks;
      const Ticks s0 = tickAt(song);
      const auto s = std::max<Ticks>(0, s0 + unfold);
      const auto e = std::max<Ticks>(s + 1, tickAt(endSong) - s0 + s);
      notes.push_back(noteOf(*n, s, e - s));
      doc::NoteCurves nc;
      const int64_t shift = song - n->engineTime;  // engine time → song sample for this note
      if (curvesOf(*n, pts, t.now, t.rampFrames, sr, s,
                   [&](int64_t te) { return tickAt(te + shift) - s0 + s; }, nc)) {
        nc.note = doc::NoteId{static_cast<uint32_t>(notes.size())};
        curves.push_back(std::move(nc));
      }
      lo = std::min(lo, s);
      hi = std::max(hi, e);
    }
    doc::ops::CapturedClip c;
    c.track = ct.track;
    c.start = barFloor(sm, lo);
    c.length = std::max(barCeil(sm, hi), c.start + ticksPerBar(sm.signatureAt(c.start))) - c.start;
    const doc::Track* track = passes > 0 ? doc::findTrackPtr(p, ct.track) : nullptr;
    if (track != nullptr) {
      // BR.AN: the track's own clips as they played under the take — each pass of the loop the notes of the (Hz-mode)
      // clips in it, cut at a clip pass's end and at the take's end — so the take is the music that was heard.
      const Ticks takeEnd = c.start + c.length;
      for (const doc::ClipSlot& slot : track->clips) {
        if (!slot.clip || slot.clip->mode != doc::NoteClipMode::Hz) continue;
        doc::forEachClipSegment(*slot.clip, t.loopStart, t.loopEnd, [&](const ClipSegment& seg) {
          for (const doc::Note& n : slot.clip->notes) {
            if (n.start < seg.contentFrom || n.start >= seg.contentTo) continue;
            const Ticks at = seg.at + (n.start - seg.contentFrom);
            const Ticks len = std::min(n.length, seg.contentTo - n.start);
            for (int64_t k = 0; k <= passes; ++k) {
              const Ticks u = at + static_cast<Ticks>(k) * loopTicks;
              if (u < c.start || u >= takeEnd) continue;
              doc::Note copy = n;
              copy.start = u;
              copy.length = std::max<Ticks>(1, std::min(len, takeEnd - u));
              notes.push_back(copy);
            }
          }
        });
      }
      // Arrangement time folds inside the loop, so the take cannot lie where it was played: it goes after the track's
      // last clip, on a bar (QUESTIONS Q?-BR.AN-a).
      Ticks lastEnd = 0;
      for (const doc::ClipSlot& slot : track->clips)
        lastEnd = std::max(lastEnd, slot.clip ? doc::clipEnd(*slot.clip) : slot.audio ? slot.audio->start + slot.audio->length : 0);
      const Ticks played = c.start;
      c.start = std::max(c.start, barCeil(sm, lastEnd));
      for (doc::Note& n : notes) n.start -= played;
      plan.note = std::to_string(passes + 1) + " loop passes as one " + std::to_string(c.length / ticksPerBar(sm.signatureAt(played))) +
                  "-bar clip at bar " + std::to_string(sm.ticksToBarBeat(c.start).bar + 1) + " (after the track's clips)";
    } else {
      for (doc::Note& n : notes) n.start -= c.start;
    }
    c.notes = std::move(notes);
    c.curves = std::move(curves);
    plan.clips.push_back(std::move(c));
  }
  if (stopped.empty()) return plan;

  // Stopped: the tempo from every stopped phrase's onsets; the first onset is the clip's downbeat.
  int64_t t0 = std::numeric_limits<int64_t>::max(), tEnd = std::numeric_limits<int64_t>::min();
  for (const Stopped& s : stopped)
    for (const CapturedNote* n : s.notes) {
      t0 = std::min(t0, n->engineTime);
      tEnd = std::max(tEnd, endOf(*n, t.now));
    }
  std::vector<std::pair<double, float>> on;
  for (const Stopped& s : stopped)
    for (const CapturedNote* n : s.notes) on.emplace_back(static_cast<double>(n->engineTime - t0), n->velocity / 127.0f);
  std::sort(on.begin(), on.end());
  std::vector<double> onsets;
  std::vector<float> weights;
  for (const auto& [o, w] : on) {
    onsets.push_back(o);
    weights.push_back(w);
  }
  const media::TempoEstimate est = media::estimateTempo(onsets, weights, sr, tEnd - t0);
  plan.inferredBpm = est.bpm;
  const Ticks clipStart = barFloor(sm, at);
  const bool setTempo = est.bpm > 0.0 && !doc::ops::projectHasClips(p);
  if (setTempo) plan.bpm = std::round(est.bpm * 100.0) / 100.0;  // the tempo box's precision
  // A note dt frames after the first: at the new constant tempo, else at the song's tempo from the clip's start.
  const double startSec = tm.ticksToSeconds(clipStart);
  auto ticksAfter = [&](int64_t dt) -> Ticks {
    if (setTempo) return static_cast<Ticks>(std::llround(static_cast<double>(dt) / sr * *plan.bpm * kPpq / 60.0));
    return static_cast<Ticks>(std::llround(tm.secondsToTicks(startSec + static_cast<double>(dt) / sr))) - clipStart;
  };
  const TimeSignature sig = sm.signatureAt(clipStart);
  const Ticks bar = ticksPerBar(sig), beat = ticksPerBeat(sig);
  Ticks lastOnset = 0;
  std::vector<std::vector<doc::Note>> notes(stopped.size());
  std::vector<std::vector<doc::NoteCurves>> curves(stopped.size());  // VP.10b
  for (size_t i = 0; i < stopped.size(); ++i) {
    const std::vector<engine::CapturedPoint> pts = byNote(stopped[i].track->points);
    const TimeWarp groove = regions.noteWarp(stopped[i].track->track);
    auto contentAt = [&](int64_t te) { return std::max<Ticks>(0, written(groove, clipStart + ticksAfter(te - t0)) - clipStart); };
    for (const CapturedNote* n : stopped[i].notes) {
      const Ticks s = contentAt(n->engineTime);
      const Ticks e = std::max<Ticks>(s + 1, contentAt(endOf(*n, t.now)));
      notes[i].push_back(noteOf(*n, s, e - s));
      doc::NoteCurves nc;
      if (curvesOf(*n, pts, t.now, t.rampFrames, sr, s, contentAt, nc)) {
        nc.note = doc::NoteId{static_cast<uint32_t>(notes[i].size())};
        curves[i].push_back(std::move(nc));
      }
      lastOnset = std::max(lastOnset, ticksAfter(n->engineTime - t0));
    }
  }
  const int64_t bars = std::max<int64_t>(1, std::llround(static_cast<double>(lastOnset + beat) / static_cast<double>(bar)));
  for (size_t i = 0; i < stopped.size(); ++i) {
    doc::ops::CapturedClip c;
    c.track = stopped[i].track->track;
    c.start = clipStart;
    c.length = bars * bar;
    c.loop = true;
    c.notes = std::move(notes[i]);
    c.curves = std::move(curves[i]);
    plan.clips.push_back(std::move(c));
  }
  return plan;
}

}  // namespace pq::app
