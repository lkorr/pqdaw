// BR25.C: groove_reach.h.
#include "pq/document/groove_reach.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "pq/core/clip_time.h"
#include "pq/document/audio_clip.h"
#include "pq/document/clip_time.h"
#include "pq/document/lower.h"
#include "pq/document/note_devices.h"
#include "pq/document/region_groove.h"

namespace pq::doc {

namespace {

// f(tick) for the start of every note of `c` that plays in `range`.
template <class F>
void forNotes(const NoteClip& c, TickRange range, F&& f) {
  forEachClipSegment(c, range.start, range.end, [&](const ClipSegment& s) {
    for (const Note& n : c.notes) {
      if (n.start >= s.contentTo) break;  // (sorted by start)
      if (n.start >= s.contentFrom && n.enabled()) f(s.at + (n.start - s.contentFrom));
    }
  });
}

// f(tick) for every hit inside a warped clip that plays in `range`; false: they are not known.
template <class F>
bool forHits(const Project& p, const AudioClip& c, TickRange range, const SampleHits& hits, F&& f) {
  if (!hits || c.reverse || !isWarped(c.warp)) return false;
  const SampleRef* ref = findSample(p, c.sample);
  const std::shared_ptr<const std::vector<double>> h = ref != nullptr ? hits(c.sample) : nullptr;
  if (h == nullptr || h->empty()) return false;
  pq::forEachClipSegment(c.start, c.length, c.contentStart, contentLoop(c), range.start, range.end, [&](const ClipSegment& s) {
    auto it = std::lower_bound(h->begin(), h->end(), warpFrameAt(c, ref->rate, static_cast<double>(s.contentFrom)));
    for (; it != h->end(); ++it) {
      const Ticks at = static_cast<Ticks>(std::llround(warpContentAt(c, ref->rate, *it)));
      if (at >= s.contentTo) break;
      if (at >= s.contentFrom) f(s.at + (at - s.contentFrom));
    }
  });
  return true;
}

uint32_t drumSequencers(const Track& t) {
  return static_cast<uint32_t>(std::count_if(t.devices.begin(), t.devices.end(), [](const DevicePtr& d) {
    const NoteDeviceType* n = d->active ? noteDeviceTypeOf(*d) : nullptr;
    return n != nullptr && n->stage == NoteStageKind::DrumSequencer;
  }));
}

}  // namespace

GrooveReach grooveReach(const Project& p, std::span<const TrackId> tracks, TickRange range, const SampleHits& hits) {
  GrooveReach out;
  if (range.end <= range.start) return out;
  const RegionWarps warps(p);
  Ticks far = 0, farAt = 0;  // the longest way, signed, and where from
  for (const TrackId id : tracks) {
    const Track* t = findTrackPtr(p, id);
    if (t == nullptr) continue;
    const TimeWarp r = warps.noteWarp(id);
    const bool plays = !straightOver(r, range.start, range.end);
    WarpCursor cursor;
    auto moves = [&](Ticks at) {
      const Ticks by = plays ? r.fwd(at, cursor) - at : 0;
      if (std::llabs(by) > std::llabs(far)) far = by, farAt = at;
      return std::llabs(by) >= kGrooveHeard;
    };
    bool any = false;
    if (const uint32_t n = t->kind == TrackKind::Midi ? drumSequencers(*t) : 0; n != 0) {
      out.sequencers += n;
      any = true;
    }
    for (const ClipSlot& s : playedClips(*t)) {
      if (!s.active() || s.start() >= range.end || s.end() <= range.start) continue;
      any = true;
      if (s.clip) {
        forNotes(*s.clip, range, [&](Ticks at) {
          ++out.notes;
          if (moves(at)) ++out.notesMoved;
        });
        continue;
      }
      const AudioClip& c = *s.audio;
      const Ticks from = std::max(c.start, range.start), to = std::min(clipEnd(c), range.end);
      ++out.clips;
      if (!plays || straightOver(r, from, to)) continue;
      if (c.playedTime) {
        out.held.push_back({id, c.id});
        continue;
      }
      bool moved = moves(c.start);
      if (!isWarped(c.warp)) {
        if (c.length >= ticksPerBar(p.timeline->sigMap.signatureAt(c.start))) out.unwarped.push_back({id, c.id});
      } else if (!forHits(p, c, {from, to}, hits, [&](Ticks at) { moved = moves(at) || moved; })) {
        WarpCursor k;
        for (Ticks at = r.nextKnot(from, k); at < to; at = r.nextKnot(at, k)) moved = moves(at) || moved;
      }
      if (moved) ++out.clipsMoved;
    }
    out.grooved = out.grooved || (plays && any);
  }
  const TempoMap& m = p.timeline->tempoMap;
  out.maxMs = std::fabs(m.ticksToSeconds(farAt + far) - m.ticksToSeconds(farAt)) * 1000.0;
  return out;
}

int64_t grooveSteps(const Project& p, std::span<const TrackId> tracks, TickRange range, Ticks beat, int64_t grid, const SampleHits& hits) {
  int64_t n = std::max<int64_t>(grid, 2);
  while (n > 4 && n % 2 == 0) n /= 2;
  if (n != 4 || beat < 2) return n;  // (3, 5, 7: a grid that was asked for)
  // The 16ths of the beat: how much lies on each.
  size_t on[4] = {};
  bool drums = false;
  auto count = [&](Ticks at) {
    const Ticks in = ((at - range.start) % beat + beat) % beat;
    ++on[static_cast<size_t>((in * 4 + beat / 2) / beat) % 4];
  };
  for (const TrackId id : tracks) {
    const Track* t = findTrackPtr(p, id);
    if (t == nullptr) continue;
    drums = drums || (t->kind == TrackKind::Midi && drumSequencers(*t) != 0);
    for (const ClipSlot& s : playedClips(*t)) {
      if (!s.active() || s.start() >= range.end || s.end() <= range.start) continue;
      if (s.clip) forNotes(*s.clip, range, count);
      else if (!forHits(p, *s.audio, range, hits, count)) count(std::max(s.start(), range.start));  // (one that plays already: as on the beat)
    }
  }
  const size_t sixteenths = on[1] + on[3], off = sixteenths + on[2];
  if (drums || off + on[0] == 0) return n;  // (a Drum Sequencer's steps ARE the groove's)
  return sixteenths * 3 >= off && off != 0 ? n : 2;
}

}  // namespace pq::doc
