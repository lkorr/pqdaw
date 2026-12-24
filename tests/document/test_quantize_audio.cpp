// QZ.1: quantizing audio clips (doc::ops::quantizeAudioClips): every line gets the transient nearest to it, the others go
// along; one undo step. The song's grid under a clip trimmed off it; a part of a clip alone, nothing outside it moved, heard
// or not; Amount, tuplets, a second run and a coarser one; loops, reversed clips, Off clips; what it refuses. Random clips,
// onsets, grids and parts against the rules.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <random>
#include <vector>

#include "edit_helpers.h"
#include "pq/document/audio_clip.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/store.h"

using namespace pq;
using namespace pq::doc;
using namespace edit_test;

namespace {

constexpr double kRate = 48000.0;
constexpr Ticks kSecond = 2 * kPpq;  // 120 BPM

struct Fix {
  DocumentStore store;
  TrackId track;
  SampleId sample;
  ClipRef ref;
  explicit Fix(double fileSeconds = 4.0) {
    IdSource& ids = store.ids();
    const Result<ops::Edit> t = ops::createTrack(doc(), ids, TrackKind::Audio);
    commit(store, t);
    track = t->tracks.at(0);
    SampleRef s;
    s.id = sample = ids.sample();
    s.path = "samples/take.wav";
    s.frames = static_cast<int64_t>(fileSeconds * kRate);
    s.rate = kRate;
    s.channels = 2;
    s.displayName = "take";
    REQUIRE(store.dispatch(AddSample{s}).ok());
  }
  const Project& doc() const { return *store.current(); }
  // An Off clip at `start`, `seconds` long, from `from` seconds into the file.
  void add(Ticks start, double seconds, double from = 0.0, bool reverse = false) {
    AudioClip a;
    a.id = store.ids().clip();
    a.start = start;
    a.sample = sample;
    a.seconds = seconds;
    a.contentStartFrame = from * kRate;
    a.reverse = reverse;
    ref = {track, a.id};
    REQUIRE(store.dispatch(AddClip{track, nullptr, std::make_shared<const AudioClip>(syncedClip(*doc().timeline, a))}).ok());
  }
  void set(const AudioClip& c) { REQUIRE(store.dispatch(SetAudioClip{ref, std::make_shared<const AudioClip>(c)}).ok()); }
  const AudioClip& clip() const {
    const Track* t = findTrackPtr(doc(), track);
    REQUIRE(t != nullptr);
    return *t->clips.at(static_cast<size_t>(findClipIndex(*t, ref.clip))).audio;
  }
  // The grid of 1/2^exp notes (tuplet 3: triplets).
  Grid grid(int exp, int tuplet = 1) const {
    GridSpec g;
    g.mode = GridMode::Fixed;
    g.fixedExp = static_cast<int8_t>(exp);
    g.tuplet = static_cast<uint8_t>(tuplet);
    return Grid(g, doc().timeline->sigMap, 0.0);
  }
  Result<ops::Edit> quantize(const std::vector<double>& seconds, const Grid& g, int amount = 100, std::optional<TickRange> part = std::nullopt) {
    onsets.clear();
    for (const double s : seconds) onsets.push_back(s * kRate);
    const ops::AudioQuantizeTarget t{ref, onsets};
    return ops::quantizeAudioClips(doc(), std::span<const ops::AudioQuantizeTarget>(&t, 1), g, amount, part);
  }
  // The song tick at which the clip plays second `s` of the file (its first pass; forward clips).
  double songAt(double s) const { return static_cast<double>(clip().start - clip().contentStart) + warpContentAt(clip(), kRate, s * kRate); }
  double secondAt(double song) const {  // and the second of the file it plays at a song tick
    return warpFrameAt(clip(), kRate, song - static_cast<double>(clip().start - clip().contentStart)) / kRate;
  }
  std::vector<double> onsets;
};

double ticks(double seconds) { return seconds * static_cast<double>(kSecond); }

}  // namespace

TEST_CASE("quantize audio: each line gets the transient nearest to it, the others go along; an Off clip is warped, its place and length kept") {
  Fix f;
  f.add(kBar, 4.0);
  const Ticks length = f.clip().length;
  // At 120 BPM, 1/8 = 0.25 s: 0.02 → 0, 0.23 → 0.25, 0.30 (a flam) gets none, 0.52 → 0.5, 1.10 → 1.0, 3.01 → 3.0.
  commit(f.store, f.quantize({0.02, 0.23, 0.30, 0.52, 1.10, 3.01}, f.grid(3)));
  CHECK(f.clip().warp == AudioWarp::Beats);
  CHECK(f.clip().start == kBar);
  CHECK(f.clip().length == length);
  const double at = static_cast<double>(kBar);
  CHECK(f.songAt(0.02) == doctest::Approx(at).epsilon(1e-9));
  CHECK(f.songAt(0.23) == doctest::Approx(at + ticks(0.25)).epsilon(1e-9));
  CHECK(f.songAt(0.52) == doctest::Approx(at + ticks(0.5)).epsilon(1e-9));
  CHECK(f.songAt(1.10) == doctest::Approx(at + ticks(1.0)).epsilon(1e-9));
  CHECK(f.songAt(3.01) == doctest::Approx(at + ticks(3.0)).epsilon(1e-9));
  // The flam lies between its neighbours, as far along as it was (0.07 of the 0.29 s between them).
  CHECK(f.songAt(0.30) == doctest::Approx(at + ticks(0.25 + 0.25 * 0.07 / 0.29)).epsilon(1e-6));
  // The end of the file stays where it was.
  CHECK(f.songAt(4.0) == doctest::Approx(at + ticks(4.0)).epsilon(1e-7));
}

TEST_CASE("quantize audio: a clip trimmed off the grid goes to the song's lines, and its own grid is the song's from then on") {
  Fix f;
  f.add(2 * kBar, 3.0, 0.37);
  commit(f.store, f.quantize({0.40, 0.89, 1.35, 2.41}, f.grid(4)));
  const Ticks cell = kPpq / 4;
  for (const double s : {0.40, 0.89, 1.35, 2.41}) {
    CAPTURE(s);
    const double t = f.songAt(s);
    CHECK(std::abs(t - std::round(t / static_cast<double>(cell)) * static_cast<double>(cell)) < 0.5);
    CHECK(std::abs(t - (static_cast<double>(2 * kBar) + ticks(s - 0.37))) <= 0.5 * static_cast<double>(cell) + 1.0);
  }
  CHECK((f.clip().start - f.clip().contentStart) % cell == 0);  // the lines the sample display draws are the song's
  CHECK(f.clip().length == 3 * kSecond);
  // What was trimmed off is still there, where it was: the clip's start pulled back plays it at the speed it had.
  CHECK(std::abs(f.songAt(0.0) - (static_cast<double>(2 * kBar) - ticks(0.37))) < 2.0);
}

TEST_CASE("quantize audio: a part of the clip alone; what lies outside it stays, up to the transient beside it") {
  Fix f;
  f.add(0, 4.0);
  const std::vector<double> hits{0.03, 0.55, 0.98, 1.52, 2.04, 2.53, 3.03};
  const TickRange part{kPpq * 2, kPpq * 4};  // 1.0 … 2.0 s: the lines at 1.0 and 1.5; the hit at 0.98 is early for its line
  commit(f.store, f.quantize(hits, f.grid(2), 100, part));
  CHECK(f.songAt(0.98) == doctest::Approx(ticks(1.0)).epsilon(1e-9));
  CHECK(f.songAt(1.52) == doctest::Approx(ticks(1.5)).epsilon(1e-9));
  for (const double s : {0.0, 0.03, 0.2, 0.55, 2.0, 2.04, 2.3, 2.53, 3.03, 4.0}) {
    CAPTURE(s);
    CHECK(std::abs(f.songAt(s) - ticks(s)) < 2.0);
  }
  // Then all of it: the ends of the part held the audio; they are no hits, and take no line from one.
  commit(f.store, f.quantize(hits, f.grid(2)));
  for (size_t i = 0; i < hits.size(); ++i) {
    CAPTURE(i);
    CHECK(f.songAt(hits[i]) == doctest::Approx(ticks(0.5 * static_cast<double>(i))).epsilon(1e-9));
  }
}

TEST_CASE("quantize audio: Amount goes part of the way; a second run changes nothing; a coarser one leaves the hits it has no line for") {
  Fix f;
  f.add(0, 4.0);
  const std::vector<double> hits{0.02, 0.29, 0.54, 1.10};
  commit(f.store, f.quantize(hits, f.grid(3), 50));
  CHECK(std::abs(f.songAt(0.29) - ticks(0.27)) < 1.0);
  CHECK(std::abs(f.songAt(1.10) - ticks(1.05)) < 1.0);
  commit(f.store, f.quantize(hits, f.grid(3)));
  CHECK(std::abs(f.songAt(0.29) - ticks(0.25)) < 1.0);
  const AudioClip once = f.clip();
  const Result<ops::Edit> again = f.quantize(hits, f.grid(3));
  REQUIRE(again.ok());
  CHECK(again->empty());
  commit(f.store, f.quantize(hits, f.grid(2)));  // 1/4: 0.25 s is on none of its lines
  for (const double s : hits) CHECK(std::abs(f.songAt(s) - (static_cast<double>(once.start - once.contentStart) + warpContentAt(once, kRate, s * kRate))) < 1.0);
  // Triplets: 1/8T = 1/6 s.
  Fix t;
  t.add(0, 4.0);
  commit(t.store, t.quantize({0.01, 0.18, 0.31, 0.52}, t.grid(3, 3)));
  CHECK(std::abs(t.songAt(0.18) - ticks(1.0 / 6.0)) < 1.5);
  CHECK(std::abs(t.songAt(0.31) - ticks(2.0 / 6.0)) < 1.5);
  CHECK(std::abs(t.songAt(0.52) - ticks(0.5)) < 1.5);
}

TEST_CASE("quantize audio: a hand-made marker on no transient is a hit where no transient wants its line") {
  Fix f;
  f.add(0, 4.0);
  commit(f.store, ops::setWarpMode(f.doc(), std::span<const ClipRef>(&f.ref, 1), AudioWarp::Tones));
  commit(f.store, ops::addWarpMarker(f.doc(), f.ref, static_cast<Ticks>(ticks(1.04))));  // (no transient near)
  commit(f.store, ops::addWarpMarker(f.doc(), f.ref, static_cast<Ticks>(ticks(2.01))));  // the transient at 2.06 gets this line
  commit(f.store, f.quantize({0.52, 2.06}, f.grid(2)));
  CHECK(f.clip().warp == AudioWarp::Tones);  // a warped clip keeps its mode
  CHECK(std::abs(f.songAt(0.52) - ticks(0.5)) < 1.0);
  CHECK(std::abs(f.songAt(1.04) - ticks(1.0)) < 1.0);
  CHECK(std::abs(f.songAt(2.06) - ticks(2.0)) < 1.0);
}

TEST_CASE("quantize audio: a looped clip in its loop; a reversed one where it is heard") {
  Fix f;
  f.add(0, 2.0);
  commit(f.store, ops::setWarpMode(f.doc(), std::span<const ClipRef>(&f.ref, 1), AudioWarp::Beats));
  commit(f.store, ops::setAudioClipLoop(f.doc(), f.ref, ClipLoop{true, 0, kBar}));
  AudioClip c = f.clip();
  c.length = 3 * kBar;
  f.set(c);
  commit(f.store, f.quantize({0.02, 0.46, 1.04, 1.55, 1.97, 2.60}, f.grid(2)));
  CHECK(f.clip().loop == ClipLoop{true, 0, kBar});
  CHECK(std::abs(f.songAt(0.46) - ticks(0.5)) < 1.0);
  CHECK(std::abs(f.songAt(1.55) - ticks(1.5)) < 1.0);
  CHECK(std::abs(f.songAt(2.0) - ticks(2.0)) < 2.0);    // the loop's end reads what it did
  CHECK(std::abs(f.songAt(2.60) - ticks(2.60)) < 2.0);  // past the loop: not heard, not moved

  // Reversed: offset o plays what a forward clip plays at length − o.
  Fix r;
  r.add(kBar, 1.9, 0.1, true);
  commit(r.store, r.quantize({0.33, 0.88, 1.41}, r.grid(3)));
  const AudioClip& q = r.clip();
  for (const double s : {0.33, 0.88, 1.41}) {
    CAPTURE(s);
    const double song = static_cast<double>(q.start + q.length + q.contentStart) - warpContentAt(q, kRate, s * kRate);
    const double cell = static_cast<double>(kPpq) / 2.0;
    CHECK(std::abs(song - std::round(song / cell) * cell) < 1.5);
  }
}

TEST_CASE("quantize audio: what it refuses") {
  Fix f;
  f.add(0, 1.0);
  GridSpec off;
  off.off = true;
  CHECK_FALSE(f.quantize({0.1}, Grid(off, f.doc().timeline->sigMap, 0.0)).ok());
  CHECK_FALSE(f.quantize({}, f.grid(3)).ok());
  CHECK_FALSE(f.quantize({2.0, 3.0}, f.grid(3)).ok());  // none the clip plays
  CHECK_FALSE(f.quantize({0.1}, f.grid(3), 100, TickRange{4 * kBar, 5 * kBar}).ok());
  const ops::AudioQuantizeTarget t{f.ref, f.onsets};
  CHECK_FALSE(ops::quantizeAudioClips(f.doc(), std::span<const ops::AudioQuantizeTarget>(&t, 1), f.grid(3), 100, std::nullopt, AudioWarp::Off).ok());
  CHECK(f.clip().warp == AudioWarp::Off);
}

TEST_CASE("quantize audio: random clips, onsets, grids and parts") {
  std::mt19937 rng(20261224);
  auto real = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
  auto pick = [&](int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); };
  int moved = 0;
  for (int round = 0; round < 1500; ++round) {
    CAPTURE(round);
    Fix f(6.0);
    const double from = pick(3) == 0 ? 0.0 : real(0.0, 1.5), seconds = real(0.8, 4.0);
    f.add(pick(2) == 0 ? pick(8) * kPpq : static_cast<Ticks>(real(0.0, 8.0) * static_cast<double>(kPpq)), seconds, from);
    std::vector<double> hits;
    for (double t = real(0.0, 0.3); t < 6.0; t += real(0.03, 0.6)) hits.push_back(t);
    for (int pass = 0; pass < 3; ++pass) {
      CAPTURE(pass);
      const Grid g = f.grid(1 + pick(4), pick(3) == 0 ? 3 : 1);
      const AudioClip before = f.clip();
      std::optional<TickRange> part;
      if (pick(2) == 0) {
        const Ticks a = before.start + static_cast<Ticks>(real(0.0, 0.8) * static_cast<double>(before.length));
        part = TickRange{g.nearestLine(a), g.nearestLine(a) + (1 + pick(4)) * kPpq};
      }
      std::vector<double> was;
      for (const double s : hits) was.push_back(f.songAt(s));
      const bool wasOff = before.warp == AudioWarp::Off;
      const Result<ops::Edit> e = f.quantize(hits, g, 100, part);
      if (!e.ok()) continue;
      REQUIRE(f.store.dispatch(e->command).ok());  // (the markers' rules are checked there)
      ++moved;
      const AudioClip& c = f.clip();
      CHECK(c.start == before.start);
      CHECK(c.length == before.length);
      if (wasOff)  // the song ticks of an Off clip's hits: by its seconds
        for (size_t i = 0; i < hits.size(); ++i) was[i] = static_cast<double>(before.start) + ticks(hits[i] - from);
      const double lo = static_cast<double>(part ? std::max(part->start, c.start) : c.start);
      const double hi = static_cast<double>(part ? std::min(part->end, c.start + c.length) : c.start + c.length);
      // Every line in reach that a heard hit is nearest to has one on it.
      for (size_t i = 0; i < hits.size(); ++i) {
        if (was[i] < static_cast<double>(c.start) + 2.0 || was[i] >= static_cast<double>(c.start + c.length) - 2.0) continue;
        const Ticks line = g.nearestLine(static_cast<Ticks>(std::llround(was[i])));
        if (std::abs(was[i] - static_cast<double>(line)) > 0.49 * static_cast<double>(g.cellAt(line).end - line)) continue;  // (between two)
        if (static_cast<double>(line) < lo - 1.0 || static_cast<double>(line) >= hi - 2.0) continue;
        double best = 1e18;
        for (const double s : hits) best = std::min(best, std::abs(f.songAt(s) - static_cast<double>(line)));
        INFO("line ", line, " was ", was[i], " hit ", hits[i], " part ", lo, " .. ", hi, " clip ", c.start, " + ", c.length, " from ", from);
        CHECK(best < 450.0);  // (a marker within 1 ms of a transient, a part's held end, stands for it)
      }
      // Hits a cell or more outside the part, and the file's ends, are where they were.
      const double cell = static_cast<double>(g.cellAt(c.start).end - g.cellAt(c.start).start);
      for (size_t i = 0; i < hits.size(); ++i)
        if (was[i] < lo - cell || was[i] > hi + cell) CHECK(std::abs(f.songAt(hits[i]) - was[i]) < 4.0);
    }
  }
  CHECK(moved > 2500);
}
