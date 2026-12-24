// BR25.D (ticket 2026-12-23_23-33-20): what clips play slid under their bounds (ops::slideClipContents). For every kind of clip
// (warp Off, Re-Pitch, stretched between markers, looped, with an intro before the loop, reversed) the source frame that played at
// a song time plays `delta` later, by the law the clip player reads (sourceFrameAt); the bounds, the fades, the loop and
// the markers stay as they were. Audio stops where its file ends at the clip's edge; notes go on; a loop goes round. One
// undo step for any number of clips.
#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "edit_helpers.h"
#include "pq/document/audio_clip.h"
#include "pq/document/audio_sequence.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"

using namespace pq;
using namespace pq::doc;
using edit_test::commit;
using edit_test::kBar;

namespace {

constexpr double kRate = 48000.0;
constexpr int64_t kFrames = 192000;  // 4 s: two bars at 120 BPM

struct SlideProject {
  DocumentStore store;
  TrackId audio, midi;
  SampleId sample;
  SlideProject() {
    IdSource& ids = store.ids();
    midi = done(ops::createTrack(doc(), ids, TrackKind::Midi)).tracks.at(0);
    audio = done(ops::createTrack(doc(), ids, TrackKind::Audio, midi)).tracks.at(0);
    SampleRef s;
    s.id = ids.sample();
    s.path = "C:/samples/long.wav";
    s.frames = kFrames;
    s.rate = kRate;
    s.channels = 2;
    s.displayName = "long";
    sample = s.id;
    REQUIRE(store.dispatch(AddSample{s}).ok());
    REQUIRE(store.dispatch(SetTempoMap{{TempoPoint{0, 120.0, TempoCurve::Step}}}).ok());
  }
  const Project& doc() const { return *store.current(); }
  ops::Edit done(const Result<ops::Edit>& e) {
    commit(store, e);
    return *e;
  }
  const ClipSlot& slot(const ClipRef& r) const {
    const Track* t = findTrackPtr(doc(), r.track);
    REQUIRE(t != nullptr);
    const int32_t i = findClipIndex(*t, r.clip);
    REQUIRE(i >= 0);
    return t->clips[static_cast<size_t>(i)];
  }
  const AudioClip& clip(const ClipRef& r) const {
    REQUIRE(slot(r).audio != nullptr);
    return *slot(r).audio;
  }
  // A clip of [start, start + length) at `start` in the song; `edit` sets what else it is.
  template <class F>
  ClipRef add(Ticks start, Ticks length, F&& edit) {
    const ops::NewAudioClip nc{audio, start, sample, {}};
    const ClipRef r = done(ops::addAudioClips(doc(), store.ids(), {}, std::span<const ops::NewAudioClip>(&nc, 1))).clips.at(0);
    AudioClip c = clip(r);
    const TempoMap& tm = doc().timeline->tempoMap;
    c.length = length;
    c.seconds = tm.ticksToSeconds(start + length) - tm.ticksToSeconds(start);
    c.fadeIn = {kPpq / 8, 0.25f};
    c.fadeOut = {kPpq / 4, -0.5f};
    edit(c);
    REQUIRE(store.dispatch(SetAudioClip{r, std::make_shared<const AudioClip>(c)}).ok());
    return r;
  }
  AudioClipDesc played(const ClipRef& r) const {
    const auto path = findTrack(doc(), r.track);
    REQUIRE(path);
    const AudioTrackDesc d = lowerAudioTrack(doc(), *path);
    for (const AudioClipDesc& c : d.clips)
      if (c.id == r.clip) return c;
    FAIL("the clip is not played");
    return {};
  }
};

void sameBut(const AudioClip& a, AudioClip b) {  // all but the start marker
  b.contentStart = a.contentStart;
  b.contentStartFrame = a.contentStartFrame;
  CHECK(a == b);
}

struct Kind {
  const char* name;
  void (*edit)(AudioClip&);
};
const Kind kKinds[] = {
    {"Off", [](AudioClip& c) { c.contentStartFrame = 60000.25; }},
    {"Off, transposed", [](AudioClip& c) { c.contentStartFrame = 60000.0, c.transpose = AudioTranspose{TransposeUnit::Cents, 700.0, 0, {1}}; }},
    {"Off, reversed", [](AudioClip& c) { c.contentStartFrame = 60000.0, c.reverse = true; }},
    {"Re-Pitch", [](AudioClip& c) { c.warp = AudioWarp::RePitch, c.sourceBpm = 93.0, c.contentStart = kPpq + 11; }},
    {"Beats, between markers",
     [](AudioClip& c) {
       c.warp = AudioWarp::Beats, c.contentStart = 2 * kPpq;
       c.markers = {{0.0, 0}, {30000.0, kPpq}, {70000.0, 3 * kPpq}, {100000.0, 5 * kPpq}};
     }},
    {"Beats, reversed", [](AudioClip& c) { c.warp = AudioWarp::Beats, c.contentStart = 2 * kPpq, c.reverse = true; }},
    {"Complex, looped",
     [](AudioClip& c) { c.warp = AudioWarp::Complex, c.contentStart = kPpq + kPpq / 2, c.loop = {true, kPpq, 2 * kPpq + kPpq / 3}; }},
    {"Beats, looped and reversed",
     [](AudioClip& c) { c.warp = AudioWarp::Beats, c.contentStart = kPpq + kPpq / 2, c.loop = {true, kPpq, 2 * kPpq + kPpq / 3}, c.reverse = true; }},
};

}  // namespace

TEST_CASE("slide: every source frame plays `delta` later (every warp law, loops, reversed); the clip's bounds, fades, loop and markers stay") {
  for (const Kind& k : kKinds)
    for (const Ticks delta : {kPpq / 2, -kPpq / 2, kPpq / 3 + 7, -kPpq / 3 - 7, kPpq, -kPpq}) {
      CAPTURE(std::string(k.name));
      CAPTURE(delta);
      SlideProject f;
      const ClipRef r = f.add(kBar + 5, 2 * kPpq, k.edit);
      const AudioClip c0 = f.clip(r);
      const ops::SlideRange range = ops::clipSlideRange(f.doc(), r);
      REQUIRE(range.lo <= std::min<Ticks>(0, delta));
      REQUIRE(range.hi >= std::max<Ticks>(0, delta));
      const AudioClipDesc before = f.played(r);
      const ops::Edit e = f.done(ops::slideClipContents(f.doc(), std::span<const ClipRef>(&r, 1), delta));
      CHECK(e.clips.size() == 1);
      sameBut(c0, f.clip(r));
      const AudioClipDesc after = f.played(r);
      const TempoMap& tm = f.doc().timeline->tempoMap;
      int compared = 0;
      for (int i = 0; i < 400; ++i) {
        const double t = static_cast<double>(c0.start) + (static_cast<double>(i) + 0.31) / 400.0 * static_cast<double>(c0.length);
        const double was = t - static_cast<double>(delta);
        if (was < static_cast<double>(c0.start) || was >= static_cast<double>(clipEnd(c0))) continue;
        const std::optional<double> a = sourceFrameAt(before, tm, was * tm.ticksToSeconds(kPpq) / static_cast<double>(kPpq));
        const std::optional<double> b = sourceFrameAt(after, tm, t * tm.ticksToSeconds(kPpq) / static_cast<double>(kPpq));
        REQUIRE(a.has_value());
        REQUIRE(b.has_value());
        CHECK(std::abs(*a - *b) < 1e-3);
        ++compared;
      }
      CHECK(compared > 100);
      // And back.
      f.done(ops::slideClipContents(f.doc(), std::span<const ClipRef>(&r, 1), -delta));
      sameBut(c0, f.clip(r));
      CHECK(f.clip(r).contentStart == c0.contentStart);
      CHECK(f.clip(r).contentStartFrame == doctest::Approx(c0.contentStartFrame).epsilon(1e-12));
      // The preview of a drag is what the edit makes.
      const ops::ClipSlid s = ops::slidClip(f.doc(), r, delta);
      REQUIRE(s.audio != nullptr);
      f.done(ops::slideClipContents(f.doc(), std::span<const ClipRef>(&r, 1), delta));
      CHECK(*s.audio == f.clip(r));
    }
}

TEST_CASE("slide: a drag that edits as it goes counts from the clip at its press: there and back is exact, other edits stay") {
  for (const Kind& k : kKinds) {
    CAPTURE(std::string(k.name));
    SlideProject f;
    const std::vector<ClipRef> r{f.add(kBar + 5, 2 * kPpq, k.edit)};
    const Snapshot press = f.store.current();
    const AudioClip c0 = f.clip(r[0]);
    for (const Ticks d : {kPpq / 3, kPpq, -kPpq / 7, -kPpq, kPpq / 2 + 1}) {
      f.done(ops::slideClipContents(f.doc(), r, d, press.get()));
      CHECK(f.clip(r[0]) == *ops::slidClip(*press, r[0], d).audio);
    }
    AudioClip louder = f.clip(r[0]);
    louder.gainDb = 3.0f;
    REQUIRE(f.store.dispatch(SetAudioClip{r[0], std::make_shared<const AudioClip>(louder)}).ok());
    f.done(ops::slideClipContents(f.doc(), r, 0, press.get()));
    CHECK(f.clip(r[0]).gainDb == 3.0f);
    CHECK(f.clip(r[0]).contentStart == c0.contentStart);
    CHECK(f.clip(r[0]).contentStartFrame == c0.contentStartFrame);
  }
}

TEST_CASE("slide: audio that does not loop stops where its file ends at the clip's edge; one that plays all of its file stays") {
  const Ticks far = 100 * kBar;
  for (const bool reverse : {false, true}) {
    CAPTURE(reverse);
    SlideProject f;
    const std::vector<ClipRef> off{f.add(kBar + 5, 2 * kPpq, [&](AudioClip& c) { c.contentStartFrame = 60000.0, c.reverse = reverse; })};
    f.done(ops::slideClipContents(f.doc(), off, reverse ? -far : far));
    CHECK(f.clip(off[0]).contentStartFrame == 0.0);
    ops::SlideRange r = ops::clipSlideRange(f.doc(), off[0]);
    CHECK((reverse ? r.lo : r.hi) == 0);
    f.done(ops::slideClipContents(f.doc(), off, reverse ? far : -far));
    CHECK(f.clip(off[0]).contentStartFrame == doctest::Approx(static_cast<double>(kFrames) - 48000.0));  // 2 beats at 120 BPM: 1 s
    // What the range says is what it takes, to the frame.
    r = ops::clipSlideRange(f.doc(), off[0]);
    CHECK((reverse ? r.hi : r.lo) == 0);
    f.done(ops::slideClipContents(f.doc(), off, reverse ? r.lo : r.hi));
    CHECK(f.clip(off[0]).contentStartFrame == doctest::Approx(0.0));

    SlideProject g;
    const std::vector<ClipRef> warped{g.add(kBar + 5, 2 * kPpq, [&](AudioClip& c) { c.warp = AudioWarp::Beats, c.contentStart = kPpq, c.reverse = reverse; })};
    g.done(ops::slideClipContents(g.doc(), warped, reverse ? -far : far));
    CHECK(g.clip(warped[0]).contentStart == 0);
    g.done(ops::slideClipContents(g.doc(), warped, reverse ? far : -far));
    CHECK(g.clip(warped[0]).contentStart == 6 * kPpq);  // 8 beats of file, 2 of clip
  }
  SlideProject f;
  const std::vector<ClipRef> whole{f.add(0, 2 * kBar, [](AudioClip&) {})};
  const ops::SlideRange r = ops::clipSlideRange(f.doc(), whole[0]);
  CHECK(r.lo == 0);
  CHECK(r.hi == 0);
  const auto e = ops::slideClipContents(f.doc(), whole, kPpq);
  REQUIRE(e.ok());
  CHECK(e->empty());
}

TEST_CASE("slide: an intro before the loop runs into it and out again as far as the file goes back") {
  SlideProject f;
  const std::vector<ClipRef> r{f.add(kBar, 6 * kPpq, [](AudioClip& c) { c.warp = AudioWarp::Beats, c.contentStart = kPpq / 2, c.loop = {true, kPpq, 3 * kPpq}; })};
  f.done(ops::slideClipContents(f.doc(), r, -kPpq));  // earlier: it begins in the loop
  CHECK(f.clip(r[0]).contentStart == kPpq + kPpq / 2);
  f.done(ops::slideClipContents(f.doc(), r, kPpq));  // later: round the loop, which has no end either way
  CHECK(f.clip(r[0]).contentStart == 2 * kPpq + kPpq / 2);
  SlideProject g;
  const std::vector<ClipRef> s{g.add(kBar, 6 * kPpq, [](AudioClip& c) { c.warp = AudioWarp::Beats, c.contentStart = kPpq / 2, c.loop = {true, kPpq, 3 * kPpq}; })};
  g.done(ops::slideClipContents(g.doc(), s, 4 * kPpq));
  CHECK(g.clip(s[0]).contentStart == 0);
}

TEST_CASE("slide: under a tempo change an unwarped clip's content moves by the time the ticks take where the clip starts") {
  SlideProject f;
  REQUIRE(f.store.dispatch(SetTempoMap{{TempoPoint{0, 120.0, TempoCurve::Step}, TempoPoint{2 * kBar, 60.0, TempoCurve::Step}}}).ok());
  const std::vector<ClipRef> r{f.add(2 * kBar, kPpq, [](AudioClip& c) { c.contentStartFrame = 96000.0; })};
  f.done(ops::slideClipContents(f.doc(), r, kPpq / 2));  // half a beat at 60 BPM: 0.5 s
  CHECK(f.clip(r[0]).contentStartFrame == doctest::Approx(96000.0 - 24000.0));
}

TEST_CASE("slide: notes move under the clip's bounds, before the content's start too, and round a loop; several clips are one undo step") {
  SlideProject f;
  IdSource& ids = f.store.ids();
  const auto note = [&](Ticks start, bool looped) {
    NoteClip c;
    c.id = ids.clip();
    c.start = start;
    c.length = kBar;
    c.contentStart = kPpq;
    if (looped) c.loop = {true, kPpq, 3 * kPpq};
    const ClipRef r{f.midi, c.id};
    REQUIRE(f.store.dispatch(AddClip{f.midi, std::make_shared<const NoteClip>(std::move(c))}).ok());
    return r;
  };
  const ClipRef plain = note(0, false), looped = note(2 * kBar, true);
  const ClipRef audio = f.add(kBar, 2 * kPpq, [](AudioClip& c) { c.contentStartFrame = 60000.0; });
  const std::vector<ClipRef> all{plain, looped, audio, plain};
  const NoteClip p0 = *f.slot(plain).clip;
  const size_t h = f.store.history().cursor();
  f.done(ops::slideClipContents(f.doc(), all, 2 * kPpq));
  CHECK(f.store.history().cursor() == h + 1);
  const NoteClip& p1 = *f.slot(plain).clip;
  CHECK(p1.contentStart == -kPpq);
  CHECK(p1.start == p0.start);
  CHECK(p1.length == p0.length);
  CHECK(f.slot(looped).clip->contentStart == kPpq);  // (the loop is two beats long: once round)
  CHECK(f.clip(audio).contentStartFrame == doctest::Approx(60000.0 - 48000.0));
  f.done(ops::slideClipContents(f.doc(), all, -kPpq / 2));
  CHECK(f.slot(plain).clip->contentStart == -kPpq / 2);
  CHECK(f.slot(looped).clip->contentStart == kPpq + kPpq / 2);
  for (Ticks o = kPpq; o < kBar; o += kPpq / 5) {  // the loop as heard, half a beat earlier
    const NoteClip& c = *f.slot(looped).clip;
    CHECK(clipContentAt(c, o - kPpq / 2) == pq::clipContentAt(kPpq, contentLoop(c), o));
  }
}
