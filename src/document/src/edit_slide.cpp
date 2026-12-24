// BR25.D: sliding what clips play under their bounds (pq/document/edit_clips.h slideClipContents).

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "edit_common.h"
#include "pq/document/audio_clip.h"
#include "pq/document/clip_time.h"
#include "pq/document/edit_clips.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

constexpr Ticks kFar = kMaxTicks / 2;  // as far as anything goes that has no end: notes, a loop

Ticks floorMod(Ticks a, Ticks m) noexcept {
  const Ticks r = a % m;
  return r < 0 ? r + m : r;
}

// The start marker of a clip that begins `by` content ticks further on: round a loop it plays in; one before the loop (an
// intro) runs into it.
Ticks startAlong(Ticks contentStart, const ContentLoop& l, Ticks by) noexcept {
  const Ticks from = pq::clipContentAt(contentStart, l, 0), to = from + by;
  if (!contentLooped(l) || (from < l.start && to < l.end)) return to;
  return l.start + floorMod(to - l.start, l.end - l.start);
}

// Warp Off: the seconds `delta` ticks take from the clip's start on (a negative delta: as many, negative).
double secondsOf(const TempoMap& tm, Ticks start, Ticks delta) noexcept {
  const double t0 = tm.ticksToSeconds(start);
  return delta >= 0 ? tm.ticksToSeconds(start + delta) - t0 : t0 - tm.ticksToSeconds(start - delta);
}

struct FileRoom {  // warp Off: source frames per second of the song, the frames of the file before and after what the clip plays
  double speed = 0.0, before = 0.0, after = 0.0;
};
FileRoom fileRoom(const Project& p, const TrackPath& track, const SampleRef& s, const AudioClip& c) {
  FileRoom f;
  f.speed = s.rate * audioRateRatio(p, track, c);
  f.before = std::max(0.0, c.contentStartFrame);
  f.after = std::max(0.0, static_cast<double>(s.frames) - c.contentStartFrame - c.seconds * f.speed);
  return f;
}

SlideRange audioRange(const Project& p, const TrackPath& track, const AudioClip& c) {
  const SampleRef* s = findSample(p, c.sample);
  if (s == nullptr) return {};
  Ticks before = 0, after = 0;  // ticks of the file before and after what the clip plays
  if (c.warp == AudioWarp::Off) {
    const FileRoom f = fileRoom(p, track, *s, c);
    if (!(f.speed > 0.0)) return {};
    const TempoMap& tm = p.timeline->tempoMap;
    const double t0 = tm.ticksToSeconds(c.start), at = static_cast<double>(c.start);
    const auto ticks = [&](double frames) {  // (rounded up: slidAudio stops at the file's end itself)
      const double t = std::ceil(tm.secondsToTicks(t0 + frames / f.speed) - at - 1e-6);
      return static_cast<Ticks>(std::clamp(t, 0.0, static_cast<double>(kFar)));
    };
    before = ticks(f.before);
    after = ticks(f.after);
  } else {
    const ContentLoop l = contentLoop(c);
    const Ticks from = pq::clipContentAt(c.contentStart, l, 0);
    const bool loops = contentLooped(l);
    const auto far = static_cast<double>(kFar);
    // (to the tick: a file that ends on one must not come out one short)
    const auto first = static_cast<Ticks>(std::ceil(std::clamp(warpContentAt(c, s->rate, 0.0), -far, far) - 1e-6));
    const auto last = static_cast<Ticks>(std::floor(std::clamp(warpContentAt(c, s->rate, static_cast<double>(s->frames)), -far, far) + 1e-6));
    before = loops && from >= l.start ? kFar : std::max<Ticks>(0, from - first);
    after = loops ? kFar : std::max<Ticks>(0, last - (from + c.length));
  }
  // Content that moves later makes room for what lay before it; a reversed clip runs through its file backwards.
  return c.reverse ? SlideRange{-before, after} : SlideRange{-after, before};
}

AudioClip slidAudio(const Project& p, const TrackPath& track, const AudioClip& c, Ticks delta) {
  AudioClip n = c;
  const SampleRef* s = findSample(p, c.sample);
  if (s == nullptr || delta == 0) return n;
  if (c.warp != AudioWarp::Off) {
    const SlideRange r = audioRange(p, track, c);
    const Ticks d = std::clamp(delta, r.lo, r.hi);
    if (d != 0) n.contentStart = startAlong(c.contentStart, contentLoop(c), c.reverse ? d : -d);
    return n;
  }
  const FileRoom f = fileRoom(p, track, *s, c);
  const double by = secondsOf(p.timeline->tempoMap, c.start, delta) * f.speed * (c.reverse ? 1.0 : -1.0);
  n.contentStartFrame = c.contentStartFrame + std::clamp(by, -f.before, f.after);
  return n;
}

ClipSlid slid(const Project& p, const ClipFound& f, Ticks delta) {
  if (f.audio) return {0, std::make_shared<const AudioClip>(slidAudio(p, f.path, *f.audio, delta))};
  const NoteClip& c = *f.clip;
  return {delta == 0 ? c.contentStart : startAlong(c.contentStart, contentLoop(c), -std::clamp(delta, -kFar, kFar)), nullptr};
}

}  // namespace

SlideRange clipSlideRange(const Project& p, const ClipRef& clip) {
  const Result<ClipFound> f = findAnyClip(p, clip);
  if (!f) return {};
  return f->audio ? audioRange(p, f->path, *f->audio) : SlideRange{-kFar, kFar};
}

ClipSlid slidClip(const Project& p, const ClipRef& clip, Ticks delta) {
  const Result<ClipFound> f = findAnyClip(p, clip);
  return f ? slid(p, *f, delta) : ClipSlid{};
}

EditResult slideClipContents(const Project& p, std::span<const ClipRef> clips, Ticks delta, const Project* from) {
  Edit e = makeEdit(clips.size() == 1 ? "Slide Clip Content" : "Slide Clip Contents");
  std::vector<ClipId> done;
  for (const ClipRef& r : clips) {
    Result<ClipFound> f = findAnyClip(p, r);
    if (!f) return std::move(f).error();
    if (std::find(done.begin(), done.end(), r.clip) != done.end()) continue;
    done.push_back(r.clip);
    e.clips.push_back(r);
    const Result<ClipFound> was = from ? findAnyClip(*from, r) : f;
    if (!was || (was->audio == nullptr) != (f->audio == nullptr)) return invalid("the clip changed under the drag");
    ClipSlid n = slid(from ? *from : p, *was, delta);
    if (n.audio && from) {  // (what else was edited meanwhile stays)
      AudioClip now = *f->audio;
      now.contentStart = n.audio->contentStart;
      now.contentStartFrame = n.audio->contentStartFrame;
      n.audio = std::make_shared<const AudioClip>(std::move(now));
    }
    if (n.audio) {
      if (!(*n.audio == *f->audio)) batchOf(e).commands.push_back(SetAudioClip{r, std::move(n.audio)});
    } else if (n.contentStart != f->clip->contentStart) {
      batchOf(e).commands.push_back(SetClipBounds{r, f->clip->start, f->clip->length, n.contentStart});
    }
  }
  return e;
}

}  // namespace pq::doc::ops
