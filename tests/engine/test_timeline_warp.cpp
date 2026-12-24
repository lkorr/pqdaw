// GR.4 / GR.5: groove region warps in the engine timeline — note-ons / offs at R of their unwarped ticks (swing,
// loops, a segment compressed to 0 ticks), seek and chase in the warped frame, curves through the warp, an image swap,
// identity warps bit-identical, automation lanes read at R⁻¹ (track, song and shifted lanes; stopped), RtScope.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/time_warp.h"
#include "pq/engine/automation.h"
#include "pq/engine/note_stage_offline.h"
#include "pq/engine/sequence.h"
#include "pq/engine/timeline.h"

namespace {

namespace e = pq::engine;
using pq::Ticks;
using pq::kPpq;
using pq::kTicksPerWhole;

constexpr double kSr = 48000.0;
constexpr Ticks kBar = kTicksPerWhole;  // 4/4
constexpr Ticks P = kPpq;               // the swing period: one beat
constexpr int64_t kBeat = 24000;        // samples per beat at 120 BPM

// 8th swing to the triplet: written P/2 plays at 2P/3. Reference written from the definition (not the warp code).
Ticks swingRef(Ticks u, Ticks begin, Ticks end) {
  if (u < begin || u >= end) return u;
  const Ticks c = begin + (u - begin) / P * P, v = u - c;
  return c + (v < P / 2 ? 4 * v / 3 : 2 * P / 3 + 2 * (v - P / 2) / 3);
}
// Its real-valued inverse (automation reads at R⁻¹ of fractional ticks).
double swingInvRef(double y, Ticks begin, Ticks end) {
  if (y < static_cast<double>(begin) || y >= static_cast<double>(end)) return y;
  const double c = static_cast<double>(begin + static_cast<Ticks>(std::floor(y - static_cast<double>(begin))) / P * P);
  const double w = y - c;
  return c + (w < 2.0 * P / 3 ? 0.75 * w : P / 2.0 + 1.5 * (w - 2.0 * P / 3));
}
int64_t samplesOf(Ticks t) { return t * kBeat / P; }  // 120 BPM; exact for multiples of P / 24

struct Warps {
  pq::WarpPool pool;
  pq::WarpRange swing(Ticks begin, Ticks end) {
    const pq::WarpCycleId c = pool.addCycle(P, std::vector<pq::WarpNode>{{P / 2, 2 * P / 3}});
    return pool.addWarp(std::vector<pq::WarpPiece>{{c, begin, end, begin}});
  }
};

e::NoteDesc note(uint32_t id, Ticks start, Ticks length, float hz = 0.0f) {
  e::NoteDesc n;
  n.id = id;
  n.start = start;
  n.length = length;
  n.hz = hz > 0.0f ? hz : 100.0f + static_cast<float>(id);
  return n;
}

e::ClipDesc clip(uint32_t id, Ticks start, Ticks length, std::vector<e::NoteDesc> notes) {
  e::ClipDesc c;
  c.id = id;
  c.start = start;
  c.length = length;
  c.notes = std::move(notes);
  return c;
}

std::unique_ptr<e::SequenceImage> image(std::vector<e::TrackSequenceDesc> tracks, const pq::WarpPool& pool = {}) {
  e::SequenceBuildOptions o;
  o.warps = pool;
  auto r = e::SequenceImage::build(tracks, o);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
  return std::move(r.value());
}

e::TrackSequenceDesc track(uint32_t id, std::vector<e::ClipDesc> clips, pq::WarpRange notes = {},
                           pq::WarpRange automation = {}) {
  e::TrackSequenceDesc t;
  t.id = id;
  t.clips = std::move(clips);
  t.noteWarp = notes;
  t.automationWarp = automation;
  return t;
}

e::TimelineConfig config() {
  e::TimelineConfig x;
  x.sampleRate = kSr;
  x.maxBlockFrames = 512;
  x.maxTracks = 8;
  return x;
}

e::TransportCommand cmd(e::TransportCommandKind k, Ticks t = 0) {
  e::TransportCommand c;
  c.kind = k;
  c.tick = t;
  return c;
}

struct Ev {
  int64_t t;
  uint32_t track;
  e::NoteEvent e;
};

std::vector<Ev> run(e::Timeline& tl, int64_t& clock, int64_t frames, uint32_t block, uint64_t* rtViolations = nullptr) {
  std::vector<Ev> out;
  out.reserve(4096);
  for (int64_t done = 0; done < frames;) {
    const auto n = static_cast<uint32_t>(std::min<int64_t>(block, frames - done));
    if (rtViolations != nullptr) *rtViolations += pq::alloc_trap::countRtViolations([&] { tl.process(clock, n); });
    else tl.process(clock, n);
    for (uint32_t k = 0; k < 8; ++k) {
      const e::EventList l = tl.events(k);
      for (uint32_t i = 0; i < l.count; ++i) out.push_back({clock + l.events[i].frame, k, l.events[i]});
    }
    clock += n;
    done += n;
  }
  return out;
}

struct Played {
  int64_t on, off;
  uint32_t track;
  float hz;
  auto operator<=>(const Played&) const = default;
};
std::vector<Played> played(const std::vector<Ev>& evs) {
  std::vector<Played> out;
  std::map<uint32_t, size_t> open;
  for (const Ev& v : evs) {
    if (v.e.kind == e::NoteEventKind::NoteOn) {
      open[v.e.noteId] = out.size();
      out.push_back({v.t, -1, v.track, v.e.hz});
    } else if (v.e.kind == e::NoteEventKind::NoteOff) {
      auto it = open.find(v.e.noteId);
      REQUIRE(it != open.end());
      out[it->second].off = v.t;
      open.erase(it);
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

bool sameEvents(const std::vector<Ev>& a, const std::vector<Ev>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (a[i].t != b[i].t || a[i].track != b[i].track || a[i].e.kind != b[i].e.kind || a[i].e.noteId != b[i].e.noteId ||
        a[i].e.hz != b[i].e.hz || a[i].e.velocity != b[i].e.velocity || a[i].e.rampFrames != b[i].e.rampFrames ||
        a[i].e.gain != b[i].e.gain)
      return false;
  return true;
}

// Track 1: 8ths over 3 bars (length P/4; ids 1…); the swing region covers the first two bars.
std::vector<e::NoteDesc> eighths(uint32_t firstId, Ticks len = P / 4) {
  std::vector<e::NoteDesc> v;
  for (uint32_t i = 0; i < 24; ++i) v.push_back(note(firstId + i, static_cast<Ticks>(i) * P / 2, len));
  return v;
}

}  // namespace

TEST_CASE("GR.4 region warp: swing places note-ons and offs at R of their unwarped ticks, at every block size") {
  Warps w;
  const pq::WarpRange sw = w.swing(0, 2 * kBar);
  std::vector<Ev> ref;
  for (const uint32_t block : {1u, 64u, 512u, 333u}) {
    CAPTURE(block);
    e::Timeline tl(config());
    // Track 0 warped, track 1 the same notes unwarped (in the same image).
    REQUIRE(tl.publishSequence(image({track(1, {clip(1, 0, 3 * kBar, eighths(1))}, sw),
                                      track(2, {clip(2, 0, 3 * kBar, eighths(101))})},
                                     w.pool)));
    tl.apply(cmd(e::TransportCommandKind::Play, 0));
    int64_t clock = 0;
    const auto evs = run(tl, clock, samplesOf(3 * kBar) + 100, block);
    const auto p = played(evs);
    REQUIRE(p.size() == 48);
    uint32_t i0 = 0, i1 = 0;
    for (const Played& x : p) {
      if (x.track == 0) {
        const Ticks u = static_cast<Ticks>(i0++) * P / 2;  // sorted by on: the notes in order
        CHECK(x.on == samplesOf(swingRef(u, 0, 2 * kBar)));
        CHECK(x.off == samplesOf(swingRef(u + P / 4, 0, 2 * kBar)));
      } else {
        const Ticks u = static_cast<Ticks>(i1++) * P / 2;
        CHECK(x.on == samplesOf(u));
        CHECK(x.off == samplesOf(u + P / 4));
      }
    }
    // A swung 8th (written P/2, P/4 long) plays [2P/3, 5P/6): 16000 … 20000 samples into each beat.
    std::vector<Played> t0;
    for (const Played& x : p)
      if (x.track == 0) t0.push_back(x);
    REQUIRE(t0.size() == 24);
    CHECK(t0[1].on == 16000);
    CHECK(t0[1].off == 20000);
    CHECK(t0[3].on == kBeat + 16000);
    if (ref.empty()) ref = evs;
    else CHECK(sameEvents(evs, ref));  // block-size independent
  }
}

TEST_CASE("GR.4 region warp: an identity-valued warp (spans outside the song) and no warp are bit-identical") {
  auto render = [](bool warped) {
    Warps w;
    const pq::WarpRange far = w.swing(100 * kBar, 104 * kBar);  // a real warp, never reached
    std::vector<e::NoteDesc> notes = eighths(1, P / 3);
    notes.push_back(note(99, P / 3, 5 * P));
    e::ClipDesc looped = clip(2, kBar, 2 * kBar, {note(200, P / 4, P / 2), note(201, P, P / 8)});
    looped.loopEnabled = true;
    looped.loopStart = 0;
    looped.loopEnd = 2 * P;
    e::Timeline tl(config());
    REQUIRE(tl.publishSequence(image({track(1, {clip(1, 0, 3 * kBar, notes)}, warped ? far : pq::WarpRange{}),
                                      track(2, {looped}, warped ? far : pq::WarpRange{})},
                                     w.pool)));
    e::TransportCommand loop;
    loop.kind = e::TransportCommandKind::SetLoop;
    loop.loopEnabled = true;
    loop.loopStart = P / 3;
    loop.loopEnd = 2 * kBar + P / 7;
    tl.apply(loop);
    tl.apply(cmd(e::TransportCommandKind::Play, P / 5));  // a chase (note 99) at the start, then two wraps
    int64_t clock = 0;
    auto evs = run(tl, clock, samplesOf(5 * kBar), 64);
    tl.apply(cmd(e::TransportCommandKind::Locate, kBar + P / 3));  // a locate: chase again
    auto more = run(tl, clock, samplesOf(kBar), 100);
    evs.insert(evs.end(), more.begin(), more.end());
    CHECK(tl.stats().chasedNotes > 0);
    return evs;
  };
  const auto a = render(false), b = render(true);
  REQUIRE(!a.empty());
  CHECK(sameEvents(a, b));
}

TEST_CASE("GR.4 region warp: clip loops and the arrangement loop replay the warped notes") {
  Warps w;
  const pq::WarpRange sw = w.swing(kBar, 3 * kBar);
  // A clip at bar 1 looping one beat (a note at P/2, P/4 long): every pass's note swings.
  e::ClipDesc c = clip(1, kBar, 2 * kBar, {note(1, P / 2, P / 4)});
  c.loopEnabled = true;
  c.loopStart = 0;
  c.loopEnd = P;
  e::Timeline tl(config());
  REQUIRE(tl.publishSequence(image({track(1, {c}, sw)}, w.pool)));
  e::TransportCommand loop;
  loop.kind = e::TransportCommandKind::SetLoop;
  loop.loopEnabled = true;
  loop.loopStart = kBar;
  loop.loopEnd = 3 * kBar;
  tl.apply(loop);
  tl.apply(cmd(e::TransportCommandKind::Play, kBar));
  int64_t clock = 0;
  const int64_t loopLen = samplesOf(2 * kBar);
  const auto p = played(run(tl, clock, 3 * loopLen, 128));  // three passes of the arrangement loop
  REQUIRE(p.size() == 24);
  for (size_t i = 0; i < p.size(); ++i) {
    const int64_t pass = static_cast<int64_t>(i / 8), k = static_cast<int64_t>(i % 8);
    const Ticks u = kBar + k * P + P / 2;
    CHECK(p[i].on == pass * loopLen + samplesOf(swingRef(u, kBar, 3 * kBar)) - samplesOf(kBar));
    CHECK(p[i].off == pass * loopLen + samplesOf(swingRef(u + P / 4, kBar, 3 * kBar)) - samplesOf(kBar));
  }
  CHECK(tl.stats().loopWraps >= 2);
}

TEST_CASE("GR.4 region warp: a segment compressed to 0 ticks plays a one-sample note") {
  // A cycle whose first half [0, P/2) is squeezed onto [0, 1) (and the rest stretched over [1, P)): a note of one tick,
  // and one of P/8 ticks, inside it start and end on the same tick; the off lands one sample after the on (L4).
  pq::WarpPool pool;
  const pq::WarpCycleId c = pool.addCycle(P, std::vector<pq::WarpNode>{{P / 2, 1}});
  const pq::WarpRange r = pool.addWarp(std::vector<pq::WarpPiece>{{c, kBar, kBar + P, kBar}});
  REQUIRE(r.count == 1);
  CHECK(pool.view(r).fwd(kBar + 1000) == kBar);
  CHECK(pool.view(r).fwd(kBar + 1001) == kBar);
  e::Timeline tl(config());
  REQUIRE(tl.publishSequence(image({track(1, {clip(1, kBar, kBar, {note(1, 1000, 1), note(2, 2000, P / 8),
                                                                   note(3, 3 * P / 4, P / 8)})},
                                          r)},
                                   pool)));
  tl.apply(cmd(e::TransportCommandKind::Play, 0));
  int64_t clock = 0;
  const auto p = played(run(tl, clock, samplesOf(kBar + P), 64));
  REQUIRE(p.size() == 3);
  CHECK(p[0].on == samplesOf(kBar));
  CHECK(p[0].off == samplesOf(kBar) + 1);
  CHECK(p[1].on == samplesOf(kBar));
  CHECK(p[1].off == samplesOf(kBar) + 1);
  // 3P/4 → 1 + (P/4)·(P − 1)/(P/2) (floor), its end likewise: the stretched half.
  const pq::TimeWarp wv = pool.view(r);
  const Ticks on3 = kBar + 1 + (P / 4) * (P - 1) / (P / 2), off3 = kBar + 1 + (3 * P / 8) * (P - 1) / (P / 2);
  CHECK(wv.fwd(kBar + 3 * P / 4) == on3);
  CHECK(p[2].on == pq::TempoMap{}.ticksToSamples(on3, kSr));
  CHECK(p[2].off == pq::TempoMap{}.ticksToSamples(off3, kSr));
}

TEST_CASE("GR.4 region warp: seek and chase compare in the warped frame") {
  Warps w;
  const pq::WarpRange sw = w.swing(0, 4 * kBar);
  // Note 1: written [P/2, 3P/4) plays [2P/3, 5P/6). Note 2 written [2P, 3P) plays [2P, 3P).
  auto tlWith = [&](Ticks playAt) {
    auto tl = std::make_unique<e::Timeline>(config());
    REQUIRE(tl->publishSequence(image({track(1, {clip(1, 0, 4 * kBar, {note(1, P / 2, P / 4), note(2, 2 * P, P)})}, sw)},
                                      w.pool)));
    tl->apply(cmd(e::TransportCommandKind::Play, playAt));
    return tl;
  };
  {  // Play at 3P/4 (inside the warped note, past its written end): chased at frame 0, off at 5P/6.
    auto tl = tlWith(3 * P / 4);
    int64_t clock = 0;
    const auto p = played(run(*tl, clock, samplesOf(4 * P), 64));
    REQUIRE(p.size() == 2);
    CHECK(p[0].hz == 101.0f);
    CHECK(p[0].on == 0);
    CHECK(p[0].off == samplesOf(5 * P / 6) - samplesOf(3 * P / 4));
    CHECK(tl->stats().chasedNotes == 1);
  }
  {  // Play at 0.6 P: written, the note had begun (P/2); warped it starts at 2P/3 — not chased, played on time.
    const Ticks at = 3 * P / 5;
    auto tl = tlWith(at);
    int64_t clock = 0;
    const auto p = played(run(*tl, clock, samplesOf(4 * P), 64));
    REQUIRE(p.size() == 2);
    CHECK(tl->stats().chasedNotes == 0);
    CHECK(p[0].on == samplesOf(2 * P / 3) - pq::TempoMap{}.ticksToSamples(at, kSr));
  }
  {  // A locate while playing into the warped note.
    auto tl = tlWith(0);
    int64_t clock = 0;
    (void)run(*tl, clock, 4000, 64);  // before the note
    tl->apply(cmd(e::TransportCommandKind::Locate, 4 * P / 5));
    const int64_t at = clock;
    const auto p = played(run(*tl, clock, samplesOf(3 * P), 64));
    REQUIRE(p.size() == 2);
    CHECK(p[0].on == at);
    CHECK(p[0].off == at + samplesOf(5 * P / 6) - samplesOf(4 * P / 5));
  }
}

TEST_CASE("GR.4 region warp: curves follow the warp (points at R, ramps between them, a chase reads R⁻¹)") {
  Warps w;
  const pq::WarpRange sw = w.swing(kBar, 2 * kBar);
  e::NoteDesc n = note(1, 0, 2 * P, 200.0f);
  n.pitchCurve = {{0, 0.0f}, {P / 2, 100.0f}, {P, 0.0f}, {3 * P / 2, 100.0f}};
  auto hzAt = [](float cents) { return 200.0f * std::exp2(cents / 1200.0f); };
  {
    e::Timeline tl(config());
    REQUIRE(tl.publishSequence(image({track(1, {clip(1, kBar, kBar, {n})}, sw)}, w.pool)));
    tl.apply(cmd(e::TransportCommandKind::Play, 0));
    int64_t clock = 0;
    const auto evs = run(tl, clock, samplesOf(kBar + 3 * P), 64);
    std::vector<Ev> pitch;
    for (const Ev& v : evs)
      if (v.e.kind == e::NoteEventKind::Pitch) pitch.push_back(v);
    // Points at kBar + {0, 2P/3, P, 5P/3}: a ramp from each to the next, lengths 16000, 8000, 16000.
    const int64_t b = samplesOf(kBar);
    REQUIRE(pitch.size() == 3);
    CHECK(pitch[0].t == b);
    CHECK(pitch[0].e.rampFrames == 16000);
    CHECK(pitch[0].e.hz == doctest::Approx(hzAt(100.0f)));
    CHECK(pitch[1].t == b + 16000);
    CHECK(pitch[1].e.rampFrames == 8000);
    CHECK(pitch[1].e.hz == doctest::Approx(200.0f));
    CHECK(pitch[2].t == b + 24000);
    CHECK(pitch[2].e.rampFrames == 16000);
    const auto p = played(evs);
    REQUIRE(p.size() == 1);
    CHECK(p[0].on == b);
    CHECK(p[0].off == b + 2 * kBeat);  // 2P is a cycle edge: unmoved
  }
  {  // Play at kBar + P/3: content P/4 (R⁻¹), 50 ¢ on the first ramp; the ramp to the point at 2P/3 is 8000 long.
    e::Timeline tl(config());
    REQUIRE(tl.publishSequence(image({track(1, {clip(1, kBar, kBar, {n})}, sw)}, w.pool)));
    tl.apply(cmd(e::TransportCommandKind::Play, kBar + P / 3));
    int64_t clock = 0;
    const auto evs = run(tl, clock, 1024, 64);
    REQUIRE(evs.size() >= 2);
    CHECK(evs[0].e.kind == e::NoteEventKind::NoteOn);
    CHECK(evs[0].t == 0);
    CHECK(evs[0].e.hz == doctest::Approx(hzAt(50.0f)).epsilon(1e-6));
    CHECK(evs[1].e.kind == e::NoteEventKind::Pitch);
    CHECK(evs[1].e.rampFrames == 8000);
  }
}

TEST_CASE("GR.4 region warp: an image swap recomputes a sounding note's off through the new warp; tracks keep theirs") {
  Warps w;
  const pq::WarpRange sw = w.swing(0, 4 * kBar);
  // Note written [P/4, 3P/4): unwarped off 3P/4 (18000), swung off 5P/6 (20000).
  const std::vector<e::TrackSequenceDesc> plain{track(1, {clip(1, 0, kBar, {note(1, P / 4, P / 2)})})};
  std::vector<e::TrackSequenceDesc> swung = plain;
  swung[0].noteWarp = sw;
  {  // The swap at 10048 samples: the swung start (8000) is still behind the playhead: kept, its off moves to 20000.
    e::Timeline tl(config());
    REQUIRE(tl.publishSequence(image(plain)));
    tl.apply(cmd(e::TransportCommandKind::Play, 0));
    int64_t clock = 0;
    auto evs = run(tl, clock, 10048, 64);  // the note started at 6000
    REQUIRE(tl.publishSequence(image(swung, w.pool)));
    auto more = run(tl, clock, 20000, 64);
    evs.insert(evs.end(), more.begin(), more.end());
    const auto p = played(evs);
    REQUIRE(p.size() == 1);
    CHECK(p[0].on == 6000);
    CHECK(p[0].off == 20000);
    CHECK(tl.stats().keptOnSwap == 1);
  }
  {  // The swap at 7040: the warp moves the start (8000) past the playhead — it ends there and plays again at 8000,
     // as a moved note would.
    e::Timeline tl(config());
    REQUIRE(tl.publishSequence(image(plain)));
    tl.apply(cmd(e::TransportCommandKind::Play, 0));
    int64_t clock = 0;
    auto evs = run(tl, clock, 7040, 64);
    REQUIRE(tl.publishSequence(image(swung, w.pool)));
    auto more = run(tl, clock, 20000, 64);
    evs.insert(evs.end(), more.begin(), more.end());
    const auto p = played(evs);
    REQUIRE(p.size() == 2);
    CHECK(p[0].on == 6000);
    CHECK(p[0].off == 7040);
    CHECK(p[1].on == 8000);
    CHECK(p[1].off == 20000);
    CHECK(tl.stats().stoppedOnSwap == 1);
  }
}

TEST_CASE("GR.4 SequenceImage: warp ranges outside the pool are refused; trackIndexOf") {
  Warps w;
  const pq::WarpRange sw = w.swing(0, kBar);
  pq::WarpRange bad = sw;
  bad.count = 5;
  e::SequenceBuildOptions o;
  o.warps = w.pool;
  CHECK_FALSE(e::SequenceImage::build(std::vector<e::TrackSequenceDesc>{track(1, {}, bad)}, o).ok());
  CHECK_FALSE(e::SequenceImage::build(std::vector<e::TrackSequenceDesc>{track(1, {}, {}, bad)}, o).ok());
  auto img = image({track(7, {}), track(3, {}, sw), track(5, {}, {}, sw)}, w.pool);
  CHECK(img->trackIndexOf(7) == 0);
  CHECK(img->trackIndexOf(3) == 1);
  CHECK(img->trackIndexOf(5) == 2);
  CHECK(img->trackIndexOf(4) == 3);
  CHECK(img->hasNoteWarps());
  CHECK(img->hasAutomationWarps());
  CHECK(img->noteWarp(0).identity());
  CHECK(!img->noteWarp(1).identity());
  CHECK(!img->automationWarp(2).identity());
  CHECK_FALSE(image({track(1, {})})->hasNoteWarps());
}

TEST_CASE("GL.1 SequenceImage / Timeline: the groove's layers alone reach the note stages' clock (Follow), RtScope") {
  Warps w;
  const pq::WarpRange sw = w.swing(0, 4 * kBar);
  const pq::WarpCycleId late = w.pool.addCycle(P, std::vector<pq::WarpNode>{{P / 2, 3 * P / 4}});
  const pq::WarpRange lt = w.pool.addWarp(std::vector<pq::WarpPiece>{{late, 0, 4 * kBar, 0}});
  pq::WarpRange bad = sw;
  bad.count = 5;
  e::TrackSequenceDesc t = track(1, {clip(1, 0, kBar, {note(1, 0, P / 4)})}, sw);
  t.barWarp = lt;  // (any two warps: the image carries ranges, it does not compose them)
  {
    e::TrackSequenceDesc b = t;
    b.beatWarp = bad;
    e::SequenceBuildOptions o;
    o.warps = w.pool;
    CHECK_FALSE(e::SequenceImage::build(std::vector<e::TrackSequenceDesc>{b}, o).ok());
  }
  auto img = image({t, track(2, {})}, w.pool);
  CHECK(img->noteWarp(0, pq::WarpFollow::Both).fwd(P / 2) == 2 * P / 3);
  CHECK(img->noteWarp(0, pq::WarpFollow::Bar).fwd(P / 2) == 3 * P / 4);
  CHECK(img->noteWarp(0, pq::WarpFollow::Beat).identity());
  CHECK(img->noteWarp(1, pq::WarpFollow::Bar).identity());
  // A bar warp alone still marks the image warped (the stages read it through the timeline's clocks).
  e::TrackSequenceDesc onlyBar = track(3, {});
  onlyBar.barWarp = lt;
  CHECK(image({onlyBar}, w.pool)->hasNoteWarps());
  // The timeline hands them to its tracks' clocks on the swap; the stage block carries all three.
  e::Timeline tl(config());
  REQUIRE(tl.publishSequence(std::move(img)));
  tl.apply(cmd(e::TransportCommandKind::Play, 0));
  int64_t clock = 0;
  uint64_t rt = 0;
  (void)run(tl, clock, 2048, 64, &rt);
  CHECK(rt == 0);
  CHECK(tl.noteWarp(0, pq::WarpFollow::Bar).fwd(P / 2) == 3 * P / 4);
  CHECK(tl.noteWarp(0, pq::WarpFollow::Both).fwd(P / 2) == 2 * P / 3);
  CHECK(tl.noteWarp(9, pq::WarpFollow::Bar).identity());
  e::ClockSegment segs[8];
  const e::NoteStageBlock b = e::timelineStageBlock(tl, 0, clock, 64, kSr, segs);
  CHECK(b.clock.warp.fwd(P / 2) == 2 * P / 3);
  CHECK(b.clock.warpBar.fwd(P / 2) == 3 * P / 4);
  CHECK(b.clock.warpBeat.identity());
  CHECK(&b.clock.warpOf(pq::WarpFollow::Bar) == &b.clock.warpBar);
  CHECK(&b.clock.warpOf(pq::WarpFollow::Both) == &b.clock.warp);
}

TEST_CASE("GR.6 SequenceImage: lane owners that are not tracks (laneWarps); automationWarpOf") {
  Warps w;
  const pq::WarpRange sw = w.swing(0, kBar);
  e::SequenceBuildOptions o;
  o.warps = w.pool;
  pq::WarpRange bad = sw;
  bad.count = 5;
  o.laneWarps = {{40, bad}};
  CHECK_FALSE(e::SequenceImage::build(std::vector<e::TrackSequenceDesc>{track(1, {})}, o).ok());
  // Owner 40 (a group: not a track of the image) warped; owner 1 is a track, its own (identity) range wins; owner 9
  // has an empty entry.
  o.laneWarps = {{40, sw}, {1, sw}, {9, {}}};
  auto img = e::SequenceImage::build(std::vector<e::TrackSequenceDesc>{track(1, {}), track(2, {}, {}, sw)}, o);
  REQUIRE(img.ok());
  const e::SequenceImage& im = **img;
  CHECK(im.hasAutomationWarps());
  CHECK_FALSE(im.hasNoteWarps());
  CHECK(im.automationWarpOf(40).fwd(P / 2) == im.automationWarp(1).fwd(P / 2));
  CHECK(!im.automationWarpOf(40).identity());
  CHECK(im.automationWarpOf(1).identity());
  CHECK(!im.automationWarpOf(2).identity());
  CHECK(im.automationWarpOf(9).identity());
  CHECK(im.automationWarpOf(1234).identity());
  CHECK(im.automationWarpOf(e::kNoWarpTrack).identity());  // GR.12: a lane without a home track is never warped
  // Only a lane owner's entry: the image warps automation.
  o.laneWarps = {{40, sw}};
  auto only = e::SequenceImage::build(std::vector<e::TrackSequenceDesc>{track(1, {})}, o);
  REQUIRE(only.ok());
  CHECK((*only)->hasAutomationWarps());
}

// ---- GR.5: automation ---------------------------------------------------------------------------------------------

namespace {

// Lane 0 on track 1 (warped), lane 1 on track 2 (no warp), lane 2 without a home track (GR.12: never warped), lane 3
// on a track the image lacks,
// lane 4 on track 1 with a shift of 300 frames.
std::vector<e::AutomationLaneDesc> warpLanes() {
  std::vector<e::AutomationLaneDesc> lanes(5);
  for (uint32_t l = 0; l < 5; ++l) {
    lanes[l].target = l;
    lanes[l].points = {{0, 0.0f, 0.0f}, {kBar, 1.0f, 0.4f}, {kBar + P / 3, 0.25f, 0.0f}, {kBar + P / 3, 0.75f, 0.0f},
                       {2 * kBar, -1.0f, -0.6f}, {3 * kBar, 0.5f, 0.0f}};
  }
  lanes[0].warpTrack = 1;
  lanes[1].warpTrack = 2;
  lanes[2].warpTrack = e::kNoWarpTrack;
  lanes[3].warpTrack = 77;
  lanes[4].warpTrack = 1;
  lanes[4].shiftFrames = 300;
  return lanes;
}

}  // namespace

TEST_CASE("GR.5 automation warp: lanes read at R⁻¹ of the playhead (track, no home track, shifted), every block size, ramps") {
  const auto lanes = warpLanes();
  for (const bool ramps : {false, true}) {
    for (const uint32_t block : {1u, 37u, 480u}) {
      CAPTURE(ramps);
      CAPTURE(block);
      Warps w;
      const pq::WarpRange sw = w.swing(0, 4 * kBar);
      e::Timeline tl(config());
      std::vector<pq::TempoPoint> tp{{0, 120.0, pq::TempoCurve::Step}};
      if (ramps) tp = {{0, 100.0, pq::TempoCurve::Linear}, {2 * kBar, 170.0, pq::TempoCurve::Step}};
      auto ti = e::TempoImage::create(tp, {});
      REQUIRE(ti);
      const pq::TempoMap tm = ti.value()->tempo();
      REQUIRE(tl.publishTempo(std::move(ti.value())));
      REQUIRE(tl.publishSequence(image({track(1, {}, {}, sw), track(2, {})}, w.pool)));
      auto ai = e::AutomationImage::build(lanes);
      REQUIRE(ai);
      REQUIRE(tl.publishAutomation(std::move(ai.value())));
      tl.apply(cmd(e::TransportCommandKind::Play, 0));
      int64_t clock = 0;
      double worst = 0.0;
      const int64_t frames = tm.ticksToSamples(4 * kBar, kSr);
      bool ok = true;
      while (clock < frames && ok) {
        const auto n = static_cast<uint32_t>(std::min<int64_t>(block, frames - clock));
        const int64_t song = tl.songSample();
        tl.process(clock, n);
        for (uint32_t l = 0; l < 5 && ok; ++l) {
          const bool warped = l == 0 || l == 4;
          const int64_t shift = l == 4 ? 300 : 0;
          for (uint32_t i = 0; i < n; ++i) {
            const double y = tm.samplesToTicks(song + i - shift, kSr);
            const double x = warped ? swingInvRef(y, 0, 4 * kBar) : y;
            const double want = e::evalAutomation(std::span<const e::AutomationPoint>(lanes[l].points), x);
            const double err = std::abs(tl.automation().buffer(l)[i] - want);
            worst = std::max(worst, err);
            if (err > 2e-6) {
              CAPTURE(l);
              CAPTURE(song + i);
              CHECK(tl.automation().buffer(l)[i] == doctest::Approx(want));
              ok = false;
              break;
            }
          }
        }
        clock += n;
      }
      CHECK(ok);
      MESSAGE("worst ", worst);
    }
  }
}

TEST_CASE("GR.5 automation warp: stopped lanes hold R⁻¹ of the playhead; a sequence swap re-resolves the warps") {
  const auto lanes = warpLanes();
  Warps w;
  const pq::WarpRange sw = w.swing(0, 4 * kBar);
  e::Timeline tl(config());
  REQUIRE(tl.publishSequence(image({track(1, {}, {}, sw), track(2, {})}, w.pool)));
  auto ai = e::AutomationImage::build(lanes);
  REQUIRE(ai);
  REQUIRE(tl.publishAutomation(std::move(ai.value())));
  const Ticks at = kBar + P / 2;  // written kBar + 3P/8 reads there
  tl.apply(cmd(e::TransportCommandKind::Locate, at));
  int64_t clock = 0;
  (void)run(tl, clock, 64, 64);
  const auto pts = std::span<const e::AutomationPoint>(lanes[0].points);
  const float warpedV = static_cast<float>(e::evalAutomation(pts, swingInvRef(static_cast<double>(at), 0, 4 * kBar)));
  const float plainV = static_cast<float>(e::evalAutomation(pts, static_cast<double>(at)));
  REQUIRE(warpedV != plainV);
  CHECK(tl.automation().buffer(0)[0] == doctest::Approx(warpedV).epsilon(1e-6));
  CHECK(tl.automation().buffer(1)[0] == doctest::Approx(plainV).epsilon(1e-6));
  CHECK(tl.automation().buffer(2)[63] == doctest::Approx(plainV).epsilon(1e-6));  // no home track: straight
  CHECK(tl.automation().buffer(3)[0] == doctest::Approx(plainV).epsilon(1e-6));
  // The warp goes away with a new sequence image: the held values follow.
  REQUIRE(tl.publishSequence(image({track(1, {}), track(2, {})})));
  (void)run(tl, clock, 64, 64);
  CHECK(tl.automation().buffer(0)[0] == doctest::Approx(plainV).epsilon(1e-6));
  CHECK(tl.automation().buffer(2)[0] == doctest::Approx(plainV).epsilon(1e-6));
  CHECK_FALSE(tl.automation().separate(0));
  CHECK(tl.automation().separate(4));  // still shifted
}

TEST_CASE("GR.5 automation warp: subBlocksAhead sees motion the warp moves into the block") {
  // One lane of track 1 with a jump written at kBar + P/4: swung, it plays at kBar + P/3 (8000 samples into the bar),
  // where the unwarped motion test alone would see nothing.
  std::vector<e::AutomationLaneDesc> lanes(1);
  lanes[0].warpTrack = 1;
  lanes[0].points = {{kBar + P / 4, 0.0f, 0.0f}, {kBar + P / 4, 1.0f, 0.0f}};  // a jump written at P/4: plays at P/3
  Warps w;
  const pq::WarpRange sw = w.swing(0, 4 * kBar);
  e::Timeline tl(config());
  REQUIRE(tl.publishSequence(image({track(1, {}, {}, sw)}, w.pool)));
  auto ai = e::AutomationImage::build(lanes);
  REQUIRE(ai);
  REQUIRE(tl.publishAutomation(std::move(ai.value())));
  tl.apply(cmd(e::TransportCommandKind::Play, kBar));
  int64_t clock = 0;
  (void)run(tl, clock, 64, 64);
  // The jump plays at kBar + P/3 = 8000 samples after kBar; blocks covering it must split.
  bool sawSplit = false;
  while (clock < samplesOf(kBar / 2)) {
    const int64_t song = tl.songSample();
    const bool ahead = tl.subBlocksAhead(64);
    if (song <= samplesOf(kBar + P / 3) && song + 64 > samplesOf(kBar + P / 3)) {
      CHECK(ahead);
      sawSplit = true;
    }
    (void)run(tl, clock, 64, 64);
  }
  CHECK(sawSplit);
  CHECK(tl.automation().buffer(0)[0] == 1.0f);
}

TEST_CASE("CP.10 cutAhead: the frame of a lane's step or of the loop's wrap, whichever comes first") {
  std::vector<e::AutomationLaneDesc> lanes(3);
  lanes[0].points = {{0, 0.0f, 0.0f}, {P / 4, 0.0f, 0.0f}, {P / 4, 1.0f, 0.0f},                      // a step: 6000 samples
                     {P / 2, 1.0f, 0.0f}, {P / 2 + 1, 0.0f, 0.0f},                                   // steep, but no step
                     {P, 0.0f, 0.0f}, {P, 0.0f, 0.0f}};                                              // two points alike: none
  lanes[1].points = {{P / 4, 0.5f, 0.0f}, {P / 4, 0.2f, 0.0f}, {2 * P / 7, 0.2f, 0.0f}, {2 * P / 7, 0.7f, 0.0f}};  // the same; 6857.14
  lanes[2].points = {{P / 8, 0.0f, 0.0f}, {P / 4, 1.0f, 0.0f}, {P / 3, 1.0f, 0.0f}, {P / 3, 0.0f, 0.0f}};  // 8000, behind a latency: 8032
  lanes[2].shiftFrames = 32;
  e::Timeline tl(config());
  REQUIRE(tl.publishSequence(image({track(1, {}), track(2, {})})));
  auto ai = e::AutomationImage::build(lanes);
  REQUIRE(ai);
  REQUIRE(tl.publishAutomation(std::move(ai.value())));
  int64_t clock = 0;
  (void)run(tl, clock, 64, 64);
  CHECK(tl.cutAhead(512) == 0);  // stopped
  tl.apply(cmd(e::TransportCommandKind::Play, 0));
  (void)run(tl, clock, 64, 64);
  while (tl.songSample() < 5952) {
    CHECK(tl.cutAhead(64) == 0);
    (void)run(tl, clock, 64, 64);
  }
  REQUIRE(tl.songSample() == 5952);
  CHECK(tl.cutAhead(64) == 48);
  CHECK(tl.cutAhead(64, 16) == 48);
  CHECK(tl.cutAhead(64, 60) == 60);  // it waits for that frame
  CHECK(tl.cutAhead(48) == 0);       // there the next block begins anyway
  CHECK(tl.cutAhead(48, 60) == 0);
  (void)run(tl, clock, 48, 48);
  CHECK(tl.automation().buffer(0)[47] == 0.0f);
  CHECK(tl.cutAhead(64) == 0);  // it has stepped at this block's first frame
  (void)run(tl, clock, 64, 64);
  CHECK(tl.automation().buffer(0)[0] == 1.0f);
  // Between two samples: the later one has the new value.
  while (tl.songSample() + 64 <= 6857) (void)run(tl, clock, 64, 64);
  const auto n = static_cast<uint32_t>(6858 - tl.songSample());
  CHECK(tl.cutAhead(64) == n);
  (void)run(tl, clock, n, n);
  CHECK(tl.automation().buffer(1)[n - 1] == 0.2f);
  (void)run(tl, clock, 64, 64);
  CHECK(tl.automation().buffer(1)[0] == 0.7f);
  while (tl.songSample() + 64 <= 8032) {
    CHECK(tl.cutAhead(64) == 0);
    (void)run(tl, clock, 64, 64);
  }
  const auto m = static_cast<uint32_t>(8032 - tl.songSample());
  REQUIRE(m > 0);
  CHECK(tl.cutAhead(64) == m);
  (void)run(tl, clock, m, m);
  CHECK(tl.automation().buffer(2)[m - 1] == 1.0f);
  (void)run(tl, clock, 64, 64);
  CHECK(tl.automation().buffer(2)[0] == 0.0f);
  // Nothing in the slope of one tick (12000) or where a point stands twice (24000).
  while (tl.songSample() < 25000) {
    CHECK(tl.cutAhead(64) == 0);
    (void)run(tl, clock, 64, 64);
  }
  // The loop [0, 6010.8): the step at 6000 comes first, then the wrap; without room for a step the wrap still cuts.
  e::TransportCommand loop;
  loop.kind = e::TransportCommandKind::SetLoop;
  loop.loopEnabled = true;
  loop.loopEnd = P / 4 + 100;
  tl.apply(loop);
  tl.apply(cmd(e::TransportCommandKind::Play, 0));
  (void)run(tl, clock, 64, 64);
  while (tl.songSample() < 5952) (void)run(tl, clock, 64, 64);
  REQUIRE(tl.songSample() == 5952);
  CHECK(tl.cutAhead(64) == 48);
  CHECK(tl.cutAhead(64, 60) == 59);
  (void)run(tl, clock, 48, 48);
  CHECK(tl.cutAhead(64, 16) == 11);
  (void)run(tl, clock, 11, 11);
  CHECK(tl.songSample() == 0);
  // The lane behind the latency still plays the last lap's end, 32 frames long.
  CHECK(tl.cutAhead(64) == 32);
  (void)run(tl, clock, 32, 32);
  CHECK(tl.automation().buffer(2)[31] > 0.99f);
  CHECK(tl.cutAhead(64) == 0);
  (void)run(tl, clock, 64, 64);
  CHECK(tl.automation().buffer(2)[0] == 0.0f);
}

TEST_CASE("CP.10 cutAhead: a step that a groove moves cuts where it is heard, the others where they are") {
  // Lane 0 steps at every 1/7 of an eighth, so on every slope of the swing and at ticks it rounds; lane 1 is straight.
  std::vector<e::AutomationLaneDesc> lanes(2);
  constexpr int kSteps = 26;
  for (int k = 1; k <= kSteps; ++k) {
    const Ticks t = k * (P / 2) / 7;
    lanes[0].points.push_back({t, static_cast<float>(k - 1), 0.0f});
    lanes[0].points.push_back({t, static_cast<float>(k), 0.0f});
  }
  lanes[0].warpTrack = 1;
  lanes[1].points = {{P / 2 + P / 8, 0.0f, 0.0f}, {P / 2 + P / 8, 1.0f, 0.0f}};  // 15000 samples
  Warps w;
  const pq::WarpRange sw = w.swing(0, 4 * kBar);
  e::Timeline tl(config());
  REQUIRE(tl.publishSequence(image({track(1, {}, {}, sw)}, w.pool)));
  auto ai = e::AutomationImage::build(lanes);
  REQUIRE(ai);
  REQUIRE(tl.publishAutomation(std::move(ai.value())));
  tl.apply(cmd(e::TransportCommandKind::Play, 0));
  int64_t clock = 0;
  (void)run(tl, clock, 64, 64);
  int moved = 0, straight = 0;
  float last = tl.automation().buffer(0)[63], last1 = tl.automation().buffer(1)[63];
  while (tl.songSample() < 48000) {
    const uint32_t c = tl.cutAhead(64), n = c != 0 ? c : 64u;
    CAPTURE(tl.songSample());
    CAPTURE(c);
    (void)run(tl, clock, n, n);
    const float *a = tl.automation().buffer(0), *b = tl.automation().buffer(1);
    // A lane changes in the first frame of a piece, never inside one, and a piece ends early only for that.
    for (uint32_t f = 1; f < n; ++f) {
      REQUIRE(a[f] == a[0]);
      REQUIRE(b[f] == b[0]);
    }
    if (a[0] != last) ++moved;
    if (b[0] != last1) {
      ++straight;
      CHECK(tl.songSample() - n == 15000);
    }
    last = a[0], last1 = b[0];
  }
  CHECK(moved == kSteps);
  CHECK(straight == 1);
}

TEST_CASE("rt: warped tracks and automation (curves, loops, swaps, locates, tempo) allocate nothing (GR.4 / GR.5)") {
  REQUIRE(pq::alloc_trap::installed());
  Warps w;
  const pq::WarpRange sw = w.swing(0, 6 * kBar);
  const pq::WarpCycleId c3 = w.pool.addCycle(3 * P, std::vector<pq::WarpNode>{{P, P / 2}, {2 * P, 5 * P / 2}});
  const pq::WarpRange tri = w.pool.addWarp(std::vector<pq::WarpPiece>{{c3, kBar, 5 * kBar, 0}});
  auto tracksOf = [&](float hzOff) {
    std::vector<e::TrackSequenceDesc> t;
    for (uint32_t k = 0; k < 4; ++k) {
      std::vector<e::NoteDesc> notes = eighths(1 + 100 * k);
      for (e::NoteDesc& n : notes) {
        n.hz += hzOff;
        if (n.id % 3 == 0) n.pitchCurve = {{n.start, 0.0f}, {n.start + P / 8, 50.0f}, {n.start + P / 5, -20.0f}};
        if (n.id % 4 == 0) n.gainCurve = {{n.start, 1.0f}, {n.start + P / 6, 0.5f}};
      }
      e::ClipDesc cl = clip(k + 1, 0, 6 * kBar, notes);
      if (k == 2) {
        cl.loopEnabled = true;
        cl.loopStart = P / 2;
        cl.loopEnd = 3 * P;
      }
      t.push_back(track(k + 1, {cl}, k == 3 ? pq::WarpRange{} : (k == 1 ? tri : sw), sw));
    }
    return t;
  };
  e::Timeline tl(config());
  REQUIRE(tl.publishSequence(image(tracksOf(0.0f), w.pool)));
  auto ai = e::AutomationImage::build(warpLanes());
  REQUIRE(ai);
  REQUIRE(tl.publishAutomation(std::move(ai.value())));
  e::TransportCommand loop;
  loop.kind = e::TransportCommandKind::SetLoop;
  loop.loopEnabled = true;
  loop.loopStart = P / 3;
  loop.loopEnd = 3 * kBar + P / 5;
  tl.apply(loop);
  tl.apply(cmd(e::TransportCommandKind::Play, P / 7));
  int64_t clock = 0;
  uint64_t violations = 0;
  (void)run(tl, clock, samplesOf(4 * kBar), 64, &violations);
  REQUIRE(tl.publishSequence(image(tracksOf(1.0f), w.pool)));  // a swap while notes sound (retunes)
  (void)run(tl, clock, samplesOf(kBar), 128, &violations);
  REQUIRE(tl.post(cmd(e::TransportCommandKind::Locate, 2 * kBar + P / 3)));
  (void)run(tl, clock, samplesOf(kBar), 37, &violations);
  auto ti = e::TempoImage::create(std::vector<pq::TempoPoint>{{0, 97.0, pq::TempoCurve::Linear}, {4 * kBar, 150.0, pq::TempoCurve::Step}}, {});
  REQUIRE(ti);
  REQUIRE(tl.publishTempo(std::move(ti.value())));
  (void)run(tl, clock, samplesOf(3 * kBar), 256, &violations);
  REQUIRE(tl.post(cmd(e::TransportCommandKind::Stop)));
  (void)run(tl, clock, 2048, 64, &violations);
  CHECK(violations == 0);
  CHECK(tl.stats().noteOns > 100);
  CHECK(tl.stats().curveEvents > 0);
  CHECK(tl.stats().chasedNotes > 0);
}
