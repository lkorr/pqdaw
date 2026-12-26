// DR.3: the Drum Sequencer note stage (pq/engine/drum_seq.h).
//   - a held note plays the kernel's bars (drumBar on the played figure, bar after bar of the phrase) at the steps'
//     played samples, on the kit's pad keys; every note-on gets its note-off;
//   - the gate: on / off mid-bar, the phrase counted from the gate's bar, a press just before a line / after a step,
//     the velocity scales Density;
//   - DF.1: a param / velocity / image change rebuilds the running bar from the playhead (same seed; nothing sounded
//     plays again, what is gone is withdrawn; rate-limited under a moving control); the groove (the region warp) moves the played times, the events stay on
//     the figure's steps; the cycle rule (tiled periods, a period of k bars, straight 16ths);
//   - no kit: silence; a role without a pad is dropped; Toms high → low;
//   - the free clock; a locate restarts the phrase; the same events at any block size; no allocation (RtScope);
//   - the handover: flush ends the notes and hands the gate on, adopt continues;
//   - DR.6: a loop wrap keeps the phrase and the carry (a locate does not); a tempo edit re-times what is queued (no
//     note twice, none lost); a bar a section starts in the middle of plays straight, unwarped 16ths; the Ride switch
//     reads the Density knob, not the gate; compound bars group in threes; a bar of more than 16 beats says so.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <optional>
#include <memory>
#include <set>
#include <tuple>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/time_warp.h"
#include "pq/engine/drum_pattern.h"
#include "pq/engine/drum_seq.h"
#include "pq/engine/note_stage.h"

namespace e = pq::engine;
using pq::SampleTime;
using pq::Ticks;

namespace {

constexpr double kSr = 48000.0;
constexpr int64_t kBar = 96000;       // 4/4 at 120 BPM, 48 kHz
constexpr int64_t kSixteenth = 6000;
constexpr Ticks kBarTicks = pq::kTicksPerWhole;

struct Ev {
  int64_t t;
  e::NoteEvent ev;
};
struct Hit {
  int64_t t;
  int key;
  float vel;
  friend bool operator==(const Hit&, const Hit&) = default;
  friend auto operator<=>(const Hit&, const Hit&) = default;
};

e::DrumSeqKit fullKit() {
  e::DrumSeqKit k;
  for (int r = 0; r < e::kDrumRoleCount; ++r) k.key[static_cast<size_t>(r)] = static_cast<int16_t>(36 + r);
  k.key[static_cast<size_t>(e::DrumRole::Tom)] = -1;
  k.toms = 3;
  k.tomKey[0] = 60;  // the highest
  k.tomKey[1] = 59;
  k.tomKey[2] = 58;
  return k;
}
std::shared_ptr<e::DrumSeqImage> imageOf(e::DrumSeqKit kit = fullKit()) {
  auto im = std::make_shared<e::DrumSeqImage>();
  im->kit = kit;
  return im;
}

struct Transport {
  bool playing = true;
  int64_t stop = INT64_MAX;
  SampleTime startPos = 0;
  std::vector<std::pair<int64_t, SampleTime>> locates;  // engine time → song sample
  std::vector<std::pair<int64_t, SampleTime>> wraps;    // the same, as a LOOP WRAP (ClockSegment::wrap)
};

struct Harness {
  pq::TempoMap tempo;
  pq::TimeSigMap sigs;
  pq::TimeWarp warp;
  // GL.1: the groove's layers alone (StageClock::warpBar / warpBeat). Unset: `warp` is a bar-layer groove — the bar
  // layer is `warp`, the beat layer straight (what every test before the layers meant).
  std::optional<pq::TimeWarp> warpBar, warpBeat;
  std::vector<float> params;
  std::map<int64_t, std::vector<float>> paramsAt;  // from that engine time on (block starts)
  // A tempo edit while playing, at that engine time (a block start): the playhead keeps its tick, its song sample
  // moves with the map and the block says StageClock::remapped (as Timeline::swapTempo).
  std::map<int64_t, pq::TempoMap> tempoAt;
  uint64_t rtViolations = 0;

  static SampleTime remap(const pq::TempoMap& from, const pq::TempoMap& to, SampleTime pos) {
    return to.ticksToSamples(static_cast<Ticks>(std::llround(from.samplesToTicks(pos, kSr))), kSr);
  }

  std::vector<Ev> run(e::DrumSeqStage& st, std::vector<Ev> in, const Transport& tr, int64_t total, uint32_t block,
                      int64_t from = 0, SampleTime* posInOut = nullptr) {
    std::stable_sort(in.begin(), in.end(), [](const Ev& a, const Ev& b) { return a.t < b.t; });
    std::vector<Ev> res;
    e::EventBuffer inBuf(4096), out(4096);
    std::vector<e::ClockSegment> segs;
    size_t ii = 0;
    while (ii < in.size() && in[ii].t < from) ++ii;
    SampleTime pos = posInOut != nullptr ? *posInOut : tr.startPos;
    for (int64_t T = from; T < total; T += block) {
      const auto frames = static_cast<uint32_t>(std::min<int64_t>(block, total - T));
      segs.clear();
      bool remapped = false;
      if (const auto it = tempoAt.find(T); it != tempoAt.end()) {
        pos = remap(tempo, it->second, pos);
        tempo = it->second;
        remapped = true;
      }
      for (uint32_t f = 0; f < frames; ++f) {
        const int64_t t = T + f;
        const bool play = tr.playing && t < tr.stop;
        bool wrapped = false;
        for (const auto& l : tr.locates)
          if (l.first == t) pos = l.second;
        for (const auto& l : tr.wraps)
          if (l.first == t) {
            pos = l.second;
            wrapped = true;
          }
        if (!wrapped && !segs.empty() && segs.back().song == play && (!play || segs.back().pos + segs.back().len == pos)) ++segs.back().len;
        else segs.push_back({f, 1, play, play ? pos : 0, play && wrapped});
        if (play) ++pos;
      }
      inBuf.clear();
      while (ii < in.size() && in[ii].t < T + frames) {
        e::NoteEvent ev = in[ii].ev;
        ev.frame = static_cast<uint32_t>(in[ii].t - T);
        inBuf.push(ev);
        ++ii;
      }
      for (const auto& [at, v] : paramsAt)
        if (at <= T) params = v;
      e::NoteStageBlock b;
      b.time = T;
      b.frames = frames;
      b.clock.tempo = &tempo;
      b.clock.signatures = &sigs;
      b.clock.sampleRate = kSr;
      b.clock.bpm = 120.0;
      b.clock.segments = segs.data();
      b.clock.numSegments = static_cast<uint32_t>(segs.size());
      b.clock.remapped = remapped;
      b.clock.warp = warp;
      b.clock.warpBar = warpBar ? *warpBar : warp;
      b.clock.warpBeat = warpBeat ? *warpBeat : pq::TimeWarp{};
      b.params = params;
      out.clear();
      rtViolations += pq::alloc_trap::countRtViolations([&] { (void)st.process(b, inBuf.list(), out); });
      uint32_t last = 0;
      for (uint32_t i = 0; i < out.size(); ++i) {
        CHECK(out.list().events[i].frame >= last);  // sorted
        CHECK(out.list().events[i].frame < frames);
        last = out.list().events[i].frame;
        res.push_back({T + out.list().events[i].frame, out.list().events[i]});
      }
    }
    if (posInOut != nullptr) *posInOut = pos;
    return res;
  }
};

e::NoteEvent gateOn(uint32_t id, float vel = e::kDrumGateFullVelocity) { return e::noteOn(0, id, 261.6f, vel); }
e::NoteEvent gateOff(uint32_t id) { return e::noteOff(0, id); }

std::vector<Hit> hits(const std::vector<Ev>& v) {
  std::vector<Hit> r;
  for (const Ev& x : v)
    if (x.ev.kind == e::NoteEventKind::NoteOn) r.push_back({x.t, x.ev.key, x.ev.velocity});
  std::sort(r.begin(), r.end());
  return r;
}
std::vector<Hit> within(const std::vector<Hit>& v, int64_t a, int64_t b) {
  std::vector<Hit> r;
  for (const Hit& h : v)
    if (h.t >= a && h.t < b) r.push_back(h);
  return r;
}

// Every note-on has exactly one note-off after it, and no key sounds twice at once.
void checkPaired(const std::vector<Ev>& v) {
  std::map<uint32_t, int64_t> open;
  std::map<int, uint32_t> keyOpen;
  for (const Ev& x : v) {
    if (x.ev.kind == e::NoteEventKind::NoteOn) {
      CHECK(e::isStageNoteId(x.ev.noteId));
      CHECK(open.count(x.ev.noteId) == 0);
      CHECK(keyOpen.count(x.ev.key) == 0);
      open[x.ev.noteId] = x.t;
      keyOpen[x.ev.key] = x.ev.noteId;
      CHECK(x.ev.hz == doctest::Approx(e::drumKeyHz(x.ev.key)));
    } else if (x.ev.kind == e::NoteEventKind::NoteOff) {
      REQUIRE(open.count(x.ev.noteId) == 1);
      CHECK(x.t >= open[x.ev.noteId]);
      for (auto it = keyOpen.begin(); it != keyOpen.end(); ++it)
        if (it->second == x.ev.noteId) {
          keyOpen.erase(it);
          break;
        }
      open.erase(x.ev.noteId);
    }
  }
  CHECK(open.empty());
}

// The oracle: bar `barInPhrase` of the kernel on the steps' played samples `stepAt` (n + 1 of them), as the stage
// times and keys it (drum_seq.h "The cycle and its figure", "Output").
std::vector<Hit> kernelBar(const std::vector<double>& stepAt, const std::vector<uint8_t>& cls, int32_t beats,
                           const e::DrumSeqParams& p, const e::DrumSeqKit& kit, int32_t barInPhrase, e::DrumCarry& carry,
                           int64_t from, int64_t grace, float gateVel = e::kDrumGateFullVelocity) {
  const auto n = static_cast<int32_t>(stepAt.size()) - 1;
  auto fig = std::make_unique<e::DrumFigure>();
  fig->n = n;
  const double t0 = stepAt.front(), t1 = stepAt.back();
  for (int32_t k = 0; k < n; ++k) {
    fig->phase[static_cast<size_t>(k)] = (stepAt[static_cast<size_t>(k)] - t0) / (t1 - t0);
    fig->cls[static_cast<size_t>(k)] = cls.empty() ? 0 : cls[static_cast<size_t>(k)];
    fig->amp[static_cast<size_t>(k)] = 1.0f;
  }
  const e::DrumFrame frame = e::drumSeqFrame(beats, 1, false, n, p, barInPhrase, (t1 - t0) / kSr * 1000.0);
  e::DrumParams dp = p.pattern;
  dp.gate = gateVel / e::kDrumGateFullVelocity;  // (the counts' scale; the Ride switch is the knob's: DR.6)
  auto bar = std::make_unique<e::DrumBar>();
  e::drumBar(*fig, frame, dp, kit.shape(), barInPhrase, carry, *bar);
  std::vector<Hit> out;
  auto round = [](double s) { return static_cast<int64_t>(std::floor(s + 0.5)); };
  for (int32_t i = 0; i < bar->count; ++i) {
    const e::DrumEvent& ev = bar->events[static_cast<size_t>(i)];
    const int16_t key = kit.keyOf(ev);
    if (key < 0) continue;
    const auto ps = static_cast<size_t>(std::clamp<int32_t>(ev.step >= 0 ? ev.step : ev.parentStep, 0, n - 1));
    double nominal = stepAt[ps];
    if (ev.step < 0) nominal += static_cast<double>(std::clamp(ev.parentFrac, 0.0f, 1.0f)) * (stepAt[ps + 1] - nominal);
    if (round(nominal) < from - grace) continue;
    out.push_back({std::max(round(nominal + static_cast<double>(ev.offsetMs) * kSr / 1000.0), from), key,
                   std::clamp(ev.velocity, 0.0f, 1.0f)});
  }
  std::sort(out.begin(), out.end());
  return out;
}

// The same bar as the events the stage queues: where each takes its time from (so it can be timed on other steps).
struct Queued {
  size_t step;      // the step its time is counted from
  double frac;      // where between that step and the next
  double offsetMs;
  int key;
  float vel;
  int64_t at(const std::vector<double>& stepAt) const {
    const double nominal = stepAt[step] + frac * (stepAt[step + 1] - stepAt[step]);
    return static_cast<int64_t>(std::floor(nominal + offsetMs * kSr / 1000.0 + 0.5));
  }
};
std::vector<Queued> kernelQueue(const std::vector<double>& stepAt, int32_t beats, const e::DrumSeqParams& p, const e::DrumSeqKit& kit,
                                int32_t barInPhrase, e::DrumCarry& carry) {
  const auto n = static_cast<int32_t>(stepAt.size()) - 1;
  auto fig = std::make_unique<e::DrumFigure>();
  fig->n = n;
  const double t0 = stepAt.front(), t1 = stepAt.back();
  for (int32_t k = 0; k < n; ++k) {
    fig->phase[static_cast<size_t>(k)] = (stepAt[static_cast<size_t>(k)] - t0) / (t1 - t0);
    fig->amp[static_cast<size_t>(k)] = 1.0f;
  }
  const e::DrumFrame frame = e::drumSeqFrame(beats, 1, false, n, p, barInPhrase, (t1 - t0) / kSr * 1000.0);
  auto bar = std::make_unique<e::DrumBar>();
  e::drumBar(*fig, frame, p.pattern, kit.shape(), barInPhrase, carry, *bar);
  std::vector<Queued> out;
  for (int32_t i = 0; i < bar->count; ++i) {
    const e::DrumEvent& ev = bar->events[static_cast<size_t>(i)];
    const int16_t key = kit.keyOf(ev);
    if (key < 0) continue;
    out.push_back({static_cast<size_t>(std::clamp<int32_t>(ev.step >= 0 ? ev.step : ev.parentStep, 0, n - 1)),
                   ev.step < 0 ? static_cast<double>(std::clamp(ev.parentFrac, 0.0f, 1.0f)) : 0.0, static_cast<double>(ev.offsetMs), key,
                   std::clamp(ev.velocity, 0.0f, 1.0f)});
  }
  return out;
}

// Straight 16ths of 4/4 bar `bar` at 120 BPM.
std::vector<double> straightBar(const pq::TempoMap& tm, int64_t bar, int32_t n = 16) {
  std::vector<double> s;
  for (int32_t k = 0; k <= n; ++k) s.push_back(tm.ticksToSamplesF(bar * kBarTicks + k * kBarTicks / n, kSr));
  return s;
}

constexpr int64_t kGrace = 1920;  // kDrumGateGraceMs at 48 kHz

e::DrumSeqParams plain() {  // no humanise, no flams: every step event sits on its step
  e::DrumSeqParams p;
  p.pattern.humanise = 0.0f;
  p.pattern.flam = 0.0f;
  return p;
}

}  // namespace

// OPT K: the Drum Sequencer is shelved (pq/views/shelved.h): in no tier, by hand with --test-suite=shelved.
TEST_SUITE_BEGIN("shelved");

TEST_CASE("drum seq (DR.3): a held note plays the kernel's bars of the phrase on the pad keys; offs pair; RtScope") {
  for (const bool human : {false, true}) {
    CAPTURE(human);
    e::DrumSeqParams p = human ? e::DrumSeqParams{} : plain();
    p.pattern.phrase = 2;
    const auto im = imageOf();
    e::DrumSeqStage st(p, {}, im);
    st.setIndex(3);
    Harness h;
    const auto out = h.run(st, {{0, gateOn(1)}, {4 * kBar, gateOff(1)}}, {}, 5 * kBar, 64);
    CHECK(h.rtViolations == 0);
    checkPaired(out);
    const std::vector<Hit> got = hits(out);
    REQUIRE(got.size() > 40);
    std::vector<Hit> want;
    e::DrumCarry carry;
    for (int32_t bar = 0; bar < 5; ++bar) {  // (bar 4's early notes — flams, humanise — sound before the gate ends)
      const std::vector<Hit> b = kernelBar(straightBar(h.tempo, bar), {}, 4, p, im->kit, bar, carry, 0, kGrace);
      want.insert(want.end(), b.begin(), b.end());
    }
    // (the gate ends at 4 bars: nothing of the kernel's later than that sounds)
    want.erase(std::remove_if(want.begin(), want.end(), [](const Hit& x) { return x.t >= 4 * kBar; }), want.end());
    std::sort(want.begin(), want.end());
    CHECK(got == want);
    CHECK(st.barsBuilt() == 5);  // four played + the fifth built ahead
    for (const Ev& x : out)
      if (x.ev.kind == e::NoteEventKind::NoteOn) CHECK((x.ev.noteId >> 24) == 0x83u);  // the stage's id space
    if (!human) {  // every step event on a 16th
      std::set<int64_t> onGrid;
      for (const Hit& x : got)
        if (x.t % kSixteenth == 0) onGrid.insert(x.t);
      CHECK(onGrid.count(0) == 1);
      CHECK(onGrid.size() >= 32);
    }
    // a kick and a crash on the phrase's first step, a kick on bar 2's too (phrase 2: a new phrase)
    const int kick = im->kit.key[static_cast<size_t>(e::DrumRole::Kick)], crash = im->kit.key[static_cast<size_t>(e::DrumRole::Crash)];
    auto has = [&](int64_t a, int64_t b, int key) {
      return std::any_of(got.begin(), got.end(), [&](const Hit& x) { return x.t >= a && x.t < b && x.key == key; });
    };
    CHECK(has(0, 3000, kick));
    CHECK(has(0, 3000, crash));
    CHECK(has(2 * kBar - 6000, 2 * kBar + 6000, crash));
  }
}

TEST_CASE("drum seq (DR.3): the gate starts mid-bar — the rest of that bar plays, the phrase counts from it; off stops") {
  const e::DrumSeqParams p = plain();
  const auto im = imageOf();
  e::DrumSeqStage st(p, {}, im);
  Harness h;
  const int64_t on = 5 * kSixteenth + 100, off = 2 * kBar + 7 * kSixteenth + 10;
  const auto out = h.run(st, {{on, gateOn(1)}, {off, gateOff(1)}}, {}, 4 * kBar, 64);
  checkPaired(out);
  const std::vector<Hit> got = hits(out);
  e::DrumCarry carry;
  std::vector<Hit> want = kernelBar(straightBar(h.tempo, 0), {}, 4, p, im->kit, 0, carry, on, kGrace);
  for (int32_t bar = 1; bar < 3; ++bar) {
    const std::vector<Hit> b = kernelBar(straightBar(h.tempo, bar), {}, 4, p, im->kit, bar, carry, on, 0);
    want.insert(want.end(), b.begin(), b.end());
  }
  want.erase(std::remove_if(want.begin(), want.end(), [&](const Hit& x) { return x.t >= off; }), want.end());
  std::sort(want.begin(), want.end());
  CHECK(got == want);
  REQUIRE_FALSE(got.empty());
  CHECK(got.front().t == on);  // step 5 was 100 samples ago: it sounds at the gate's start
  CHECK(got.back().t < off);
  // the same phrase from a gate at the bar line: bar 1 of both is bar 1 of the phrase
  e::DrumSeqStage st2(p, {}, im);
  Harness h2;
  const std::vector<Hit> full = hits(h2.run(st2, {{0, gateOn(1)}}, {}, 2 * kBar, 64));
  CHECK(within(got, kBar, 2 * kBar - 6000) == within(full, kBar, 2 * kBar - 6000));
  // a gate that starts a bar later plays ITS first bar there (the crash of the phrase's start)
  e::DrumSeqStage st3(p, {}, im);
  Harness h3;
  const std::vector<Hit> late = hits(h3.run(st3, {{kBar, gateOn(1)}}, {}, 2 * kBar, 64));
  std::vector<Hit> shifted;
  for (Hit x : within(full, 0, kBar - 6000)) {
    x.t += kBar;
    shifted.push_back(x);
  }
  CHECK(within(late, kBar, 2 * kBar - 6000) == shifted);
}

TEST_CASE("drum seq (DR.3): a press a little before a bar line waits for it; a little after a step still gets it") {
  const e::DrumSeqParams p = plain();
  const auto im = imageOf();
  Harness h;
  e::DrumSeqStage a(p, {}, im);
  const std::vector<Hit> onLine = hits(h.run(a, {{kBar, gateOn(1)}}, {}, 2 * kBar - 6000, 64));
  e::DrumSeqStage b(p, {}, im);
  const std::vector<Hit> early = hits(h.run(b, {{kBar - 900, gateOn(1)}}, {}, 2 * kBar - 6000, 64));
  CHECK(early == onLine);  // nothing of the old bar; the downbeat on the line
  e::DrumSeqStage c(p, {}, im);
  const std::vector<Hit> late = hits(h.run(c, {{kBar + 900, gateOn(1)}}, {}, 2 * kBar - 6000, 64));
  REQUIRE(late.size() == onLine.size());
  for (size_t i = 0; i < late.size(); ++i) {
    CHECK(late[i].key == onLine[i].key);
    CHECK(late[i].t == std::max(onLine[i].t, kBar + 900));  // the downbeat at the press, the rest in place
  }
}

TEST_CASE("drum seq (DR.3): the gate's velocity scales Density; the newest held note's counts") {
  e::DrumSeqParams p = plain();
  const auto im = imageOf();
  Harness h;
  e::DrumSeqStage soft(p, {}, im);
  const std::vector<Hit> lo = hits(h.run(soft, {{0, gateOn(1, 0.35f)}}, {}, kBar - 6000, 64));
  e::DrumCarry carry;
  CHECK(lo == within(kernelBar(straightBar(h.tempo, 0), {}, 4, p, im->kit, 0, carry, 0, kGrace, 0.35f), 0, kBar - 6000));
  e::DrumSeqStage hard(p, {}, im);
  const std::vector<Hit> hi = hits(h.run(hard, {{0, gateOn(1, 1.0f)}}, {}, kBar - 6000, 64));
  CHECK(hi.size() > lo.size());
  // DF.1: a second, harder note pressed in bar 0 sets the rest of bar 0 (rebuilt from the press, same seed) and bar 1
  e::DrumSeqStage two(p, {}, im);
  const std::vector<Hit> got = hits(h.run(two, {{0, gateOn(1, 0.35f)}, {kBar / 2, gateOn(2, 1.0f)}, {kBar / 2 + 100, gateOff(1)}}, {},
                                          2 * kBar - 6000, 64));
  CHECK(within(got, 0, kBar / 2) == within(lo, 0, kBar / 2));
  e::DrumCarry c2;
  const std::vector<Hit> hard0 = kernelBar(straightBar(h.tempo, 0), {}, 4, p, im->kit, 0, c2, 0, kGrace, 1.0f);
  CHECK(within(got, kBar / 2, kBar) == within(hard0, kBar / 2, kBar));
  CHECK(within(got, kBar / 2, kBar) != within(lo, kBar / 2, kBar));
  CHECK(within(got, kBar, 2 * kBar - 6000) == within(kernelBar(straightBar(h.tempo, 1), {}, 4, p, im->kit, 1, c2, 0, 0, 1.0f), kBar, 2 * kBar - 6000));
  CHECK(two.liveRebuilds() == 1);
}

TEST_CASE("drum seq (DR.3, DF.1): a param change (a mapped slot) rebuilds the running bar from the playhead; RtScope") {
  const e::DrumSeqParams p = plain();
  const auto im = imageOf();
  using M = e::DrumSeqStage::Mapping;
  // Density from slot 0 as a knob position (0 … 2), Feel from slot 1, Grouping from slot 2
  const std::vector<M> map = {{e::DrumSeqParamId::Density, 0, 2.0f, 0.0f}, {e::DrumSeqParamId::Feel, 1, 6.0f, 0.0f},
                              {e::DrumSeqParamId::Grouping, 2, 5.0f, 0.0f}};
  Harness h;
  h.params = {0.5f, 1.0f / 6.0f, 0.0f};
  e::DrumSeqStage base(p, map, im);
  const std::vector<Hit> same = hits(h.run(base, {{0, gateOn(1)}}, {}, 3 * kBar, 64));
  Harness h2;
  h2.params = {0.5f, 1.0f / 6.0f, 0.0f};
  h2.paramsAt[kBar / 2] = {0.9f, 4.0f / 6.0f, 0.0f};  // mid bar 0: Density 1.8, Push
  e::DrumSeqStage moved(p, map, im);
  const std::vector<Hit> got = hits(h2.run(moved, {{0, gateOn(1)}}, {}, 3 * kBar, 64));
  CHECK(h2.rtViolations == 0);
  CHECK(moved.liveRebuilds() == 1);
  CHECK(base.liveRebuilds() == 0);
  CHECK(within(got, 0, kBar / 2) == within(same, 0, kBar / 2));  // what sounded before the change
  e::DrumSeqParams q = p;
  q.pattern.density = 1.8f;
  q.pattern.feel = e::DrumFeel::Push;
  e::DrumCarry carry;
  // the rest of bar 0 is bar 0 as the new params make it (the same seed and bar of the phrase); the old notes are gone
  const std::vector<Hit> q0 = kernelBar(straightBar(h.tempo, 0), {}, 4, q, im->kit, 0, carry, 0, kGrace);
  CHECK(within(got, kBar / 2, kBar) == within(q0, kBar / 2, kBar));
  CHECK(within(got, kBar / 2, kBar) != within(same, kBar / 2, kBar));
  std::vector<Hit> want = kernelBar(straightBar(h.tempo, 1), {}, 4, q, im->kit, 1, carry, 0, 0);
  const std::vector<Hit> b2 = kernelBar(straightBar(h.tempo, 2), {}, 4, q, im->kit, 2, carry, 0, 0);
  want.insert(want.end(), b2.begin(), b2.end());
  std::sort(want.begin(), want.end());
  CHECK(within(got, kBar, 3 * kBar - 6000) == within(want, kBar, 3 * kBar - 6000));
  CHECK(within(got, kBar, 2 * kBar) != within(same, kBar, 2 * kBar));
  // GL.6 Grouping: Auto / Vary / the items of the beat count's list (pq/core/meter_grouping.h)
  e::DrumSeqParams g;
  e::setDrumSeqStageParam(g, e::DrumSeqParamId::Grouping, 3.0f);
  CHECK(g.grouping == 3);
  e::setDrumSeqStageParam(g, e::DrumSeqParamId::Grouping, 99.0f);
  CHECK(g.grouping == e::kDrumGroupingValues - 1);
  CHECK(e::drumGroupsOf(4, 0).count == e::autoDrumGroups(4).count);
  CHECK(e::drumGroupsOf(8, 1).count == 3);  // 3+3+2
  CHECK(e::drumGroupsOf(7, 0).size[2] == 3);  // Auto 7 = 2+2+3 (rachenitsa)
  CHECK(e::drumGroupsOf(9, 1).count == 3);  // 3+3+3
  // Auto, an item, an item past the list (Auto), the inner default (mishra 7 = 3+2+2), compound threes
  CHECK(e::drumGroupingIndex(e::kDrumGroupingAuto, 7, false, false, 0, 0) == 0);
  CHECK(e::drumGroupingIndex(e::kDrumGroupingFirstItem + 2, 7, false, false, 0, 0) == 2);
  CHECK(e::drumGroupingIndex(e::kDrumGroupingFirstItem + 3, 7, false, false, 0, 0) == 0);
  CHECK(e::drumGroupingIndex(e::kDrumGroupingFirstItem + 2, 7, true, false, 0, 0) == 1);
  CHECK(e::drumGroupingIndex(e::kDrumGroupingAuto, 9, false, true, 0, 0) == 1);
  // Vary: the convention on even phrases, another item on odd ones (the grouping changes at every phrase)
  for (int32_t phrase = 0; phrase < 8; ++phrase) {
    const int32_t i = e::drumGroupingIndex(e::kDrumGroupingVary, 7, false, false, 5, phrase);
    if (phrase % 2 == 0) CHECK(i == 0);
    else CHECK((i > 0 && i < pq::groupingCount(7)));
  }
  CHECK(e::drumGroupingIndex(e::kDrumGroupingVary, 4, false, false, 5, 1) == 0);  // one item: nothing to vary
}

namespace {

// A groove section over [0, 64 bars): the bar in 8 steps, 3L 5s (L s s L s s L s), written straight; the warp plays
// it at L : s = `L` : `s` (the nodes on the bar / (3L + 5s) grid).
struct Mos {
  pq::WarpPool pool;
  pq::WarpRange range;
  std::shared_ptr<e::DrumSeqImage> image = imageOf();
  std::vector<Ticks> dst;  // the played ticks of the 8 steps + the bar's end
  Mos(int64_t L, int64_t s) {
    const std::vector<uint8_t> cls = {0, 1, 1, 0, 1, 1, 0, 1};
    e::DrumSeqSection sec;
    sec.start = 0;
    sec.end = 64 * kBarTicks;
    sec.period = kBarTicks;
    sec.n = 8;
    std::vector<pq::WarpNode> nodes;
    const Ticks unit = kBarTicks / (3 * L + 5 * s);
    REQUIRE(kBarTicks % (3 * L + 5 * s) == 0);
    Ticks at = 0;
    for (int k = 0; k < 8; ++k) {
      sec.src[static_cast<size_t>(k)] = k * kBarTicks / 8;
      sec.cls[static_cast<size_t>(k)] = cls[static_cast<size_t>(k)];
      dst.push_back(at);
      if (k > 0) nodes.push_back({sec.src[static_cast<size_t>(k)], at});
      at += (cls[static_cast<size_t>(k)] == 0 ? L : s) * unit;
    }
    dst.push_back(kBarTicks);
    image->sections.push_back(sec);
    const pq::WarpCycleId cy = pool.addCycle(kBarTicks, nodes);
    range = pool.addWarp(std::vector<pq::WarpPiece>{{cy, 0, 64 * kBarTicks, 0}});
  }
  pq::TimeWarp view() const { return pool.view(range); }
  std::vector<double> bar(const pq::TempoMap& tm, int64_t b) const {
    std::vector<double> r;
    for (const Ticks d : dst) r.push_back(tm.ticksToSamplesF(b * kBarTicks + d, kSr));
    return r;
  }
};

}  // namespace

TEST_CASE("drum seq (DR.3): the groove moves the played times; the events sit on the figure's steps; block sizes agree") {
  const std::vector<uint8_t> cls = {0, 1, 1, 0, 1, 1, 0, 1};
  std::vector<std::vector<Hit>> perHardness;
  for (const auto& [L, s] : std::vector<std::pair<int64_t, int64_t>>{{2, 1}, {3, 1}}) {
    CAPTURE(L);
    const Mos mos(L, s);
    const e::DrumSeqParams p = plain();
    std::vector<std::vector<Ev>> runs;
    for (const uint32_t block : {64u, 256u, 37u, 512u}) {
      CAPTURE(block);
      e::DrumSeqStage st(p, {}, mos.image);
      Harness h;
      h.warp = mos.view();
      runs.push_back(h.run(st, {{0, gateOn(1)}, {3 * kBar, gateOff(1)}}, {}, 3 * kBar + 4800, block));
      CHECK(h.rtViolations == 0);
      checkPaired(runs.back());
    }
    for (size_t i = 1; i < runs.size(); ++i) {
      REQUIRE(runs[i].size() == runs[0].size());
      for (size_t k = 0; k < runs[0].size(); ++k) {
        CHECK(runs[i][k].t == runs[0][k].t);
        CHECK(runs[i][k].ev.kind == runs[0][k].ev.kind);
        CHECK(runs[i][k].ev.key == runs[0][k].ev.key);
        CHECK(runs[i][k].ev.velocity == runs[0][k].ev.velocity);
        CHECK(runs[i][k].ev.noteId == runs[0][k].ev.noteId);
      }
    }
    const std::vector<Hit> got = hits(runs[0]);
    Harness h;
    // the kernel on the PLAYED figure (phases of the warped steps), timed at the played steps
    std::vector<Hit> want;
    e::DrumCarry carry;
    for (int32_t b = 0; b < 3; ++b) {
      const std::vector<Hit> x = kernelBar(mos.bar(h.tempo, b), cls, 4, p, mos.image->kit, b, carry, 0, kGrace);
      want.insert(want.end(), x.begin(), x.end());
    }
    want.erase(std::remove_if(want.begin(), want.end(), [](const Hit& x) { return x.t >= 3 * kBar; }), want.end());
    std::sort(want.begin(), want.end());
    CHECK(got == want);
    // the kick of bar 1's downbeat on the line, and the played step samples carry events (L : s 2 : 1 → the /11 grid)
    std::set<int64_t> stepSamples;
    for (int b = 0; b < 3; ++b)
      for (const double v : mos.bar(h.tempo, b)) stepSamples.insert(static_cast<int64_t>(std::floor(v + 0.5)));
    size_t onSteps = 0;
    for (const Hit& x : got) onSteps += stepSamples.count(x.t);
    CHECK(onSteps * 2 >= got.size());  // the rest are ornaments between steps
    if (L == 2) CHECK(stepSamples.count(std::llround(static_cast<double>(kBar) * 2.0 / 11.0)) == 1);
    perHardness.push_back(got);
  }
  // The two hardnesses differ in WHEN (the steps moved)
  CHECK(perHardness[0] != perHardness[1]);
}

TEST_CASE("drum seq (GL.1): each drum sounds through the groove layers its Follow names (Kick, Snare: Bar by default)") {
  // The track's groove: both layers composed = the 3L 5s warp (`warp`); the bar layer alone straight here (identity),
  // the beat layer alone the 3L 5s warp. So a drum following Both or Beat sits on the warped steps, one following Bar
  // on the written (straight) ones — while the figure the kernel decides on is the same (its phases are Both's).
  const Mos mos(2, 1);
  const std::vector<uint8_t> cls = {0, 1, 1, 0, 1, 1, 0, 1};
  struct Case {
    const char* name;
    std::array<pq::WarpFollow, e::kDrumRoleCount> follow;
  };
  e::DrumSeqParams def = plain();
  CHECK(def.follow[static_cast<size_t>(e::DrumRole::Kick)] == pq::WarpFollow::Bar);
  CHECK(def.follow[static_cast<size_t>(e::DrumRole::Snare)] == pq::WarpFollow::Bar);
  CHECK(def.follow[static_cast<size_t>(e::DrumRole::Hat)] == pq::WarpFollow::Both);
  CHECK(def.follow[static_cast<size_t>(e::DrumRole::Crash)] == pq::WarpFollow::Both);
  std::array<pq::WarpFollow, e::kDrumRoleCount> allBar{}, allBeat{};
  allBar.fill(pq::WarpFollow::Bar);
  allBeat.fill(pq::WarpFollow::Beat);
  // The params' setter: one row per drum, clamped; NaN is the default.
  e::DrumSeqParams q = plain();
  e::setDrumSeqStageParam(q, e::drumFollowParam(e::DrumRole::Hat), 2.0f);
  CHECK(q.follow[static_cast<size_t>(e::DrumRole::Hat)] == pq::WarpFollow::Beat);
  e::setDrumSeqStageParam(q, e::drumFollowParam(e::DrumRole::Hat), 9.0f);
  CHECK(q.follow[static_cast<size_t>(e::DrumRole::Hat)] == pq::WarpFollow::Beat);
  e::setDrumSeqStageParam(q, e::drumFollowParam(e::DrumRole::Kick), std::nanf(""));
  CHECK(q.follow[static_cast<size_t>(e::DrumRole::Kick)] == pq::WarpFollow::Bar);
  for (const Case& c : {Case{"defaults", def.follow}, Case{"all Bar", allBar}, Case{"all Beat", allBeat}}) {
    CAPTURE(c.name);
    e::DrumSeqParams p = plain();
    p.follow = c.follow;
    e::DrumSeqStage st(p, {}, mos.image);
    Harness h;
    h.warp = mos.view();
    h.warpBar = pq::TimeWarp{};
    h.warpBeat = mos.view();
    const std::vector<Ev> run = h.run(st, {{0, gateOn(1)}, {3 * kBar, gateOff(1)}}, {}, 3 * kBar + 4800, 256);
    CHECK(h.rtViolations == 0);
    checkPaired(run);
    // The oracle: the kernel on Both's played figure; each event timed on its drum's steps.
    std::vector<Hit> want;
    e::DrumCarry carry;
    for (int32_t b = 0; b < 3; ++b) {
      const std::vector<double> both = mos.bar(h.tempo, b);
      std::vector<double> written;
      for (int k = 0; k <= 8; ++k) written.push_back(h.tempo.ticksToSamplesF(b * kBarTicks + k * kBarTicks / 8, kSr));
      auto fig = std::make_unique<e::DrumFigure>();
      fig->n = 8;
      for (int32_t k = 0; k < 8; ++k) {
        fig->phase[static_cast<size_t>(k)] = (both[static_cast<size_t>(k)] - both.front()) / (both.back() - both.front());
        fig->cls[static_cast<size_t>(k)] = cls[static_cast<size_t>(k)];
        fig->amp[static_cast<size_t>(k)] = 1.0f;
      }
      const e::DrumFrame frame = e::drumSeqFrame(4, 1, false, 8, p, b, (both.back() - both.front()) / kSr * 1000.0);
      e::DrumParams dp = p.pattern;
      dp.gate = 1.0f;
      auto bar = std::make_unique<e::DrumBar>();
      e::drumBar(*fig, frame, dp, mos.image->kit.shape(), b, carry, *bar);
      for (int32_t i = 0; i < bar->count; ++i) {
        const e::DrumEvent& ev = bar->events[static_cast<size_t>(i)];
        const int16_t key = mos.image->kit.keyOf(ev);
        if (key < 0) continue;
        const std::vector<double>& at = p.follow[static_cast<size_t>(ev.role)] == pq::WarpFollow::Bar ? written : both;
        const auto ps = static_cast<size_t>(std::clamp<int32_t>(ev.step >= 0 ? ev.step : ev.parentStep, 0, 7));
        double nominal = at[ps];
        if (ev.step < 0) nominal += static_cast<double>(std::clamp(ev.parentFrac, 0.0f, 1.0f)) * (at[ps + 1] - nominal);
        const auto t = static_cast<int64_t>(std::floor(nominal + static_cast<double>(ev.offsetMs) * kSr / 1000.0 + 0.5));
        if (t < 3 * kBar) want.push_back({t, key, std::clamp(ev.velocity, 0.0f, 1.0f)});
      }
    }
    std::sort(want.begin(), want.end());
    const std::vector<Hit> got = hits(run);
    CHECK(got == want);
    // The defaults really split: some kick or snare sits on a WRITTEN step the 3L 5s warp moves (the backbeat).
    if (c.follow == def.follow) {
      std::set<int64_t> moved;
      for (int b = 0; b < 3; ++b) {
        const std::vector<double> both = mos.bar(h.tempo, b);
        for (int k = 1; k < 8; ++k) {
          const auto w = static_cast<int64_t>(std::floor(h.tempo.ticksToSamplesF(b * kBarTicks + k * kBarTicks / 8, kSr) + 0.5));
          if (w != static_cast<int64_t>(std::floor(both[static_cast<size_t>(k)] + 0.5))) moved.insert(w);
        }
      }
      size_t onWritten = 0;
      for (const Hit& x : got) onWritten += (x.key == 36 || x.key == 37) && moved.count(x.t) != 0 ? 1 : 0;
      CHECK(onWritten > 0);
    }
  }
}

TEST_CASE("drum seq (DR.3): the cycle rule — tiled periods, a period of k bars, straight 16ths, odd bars") {
  e::DrumSeqImage im;
  e::DrumSeqSection half;  // half a bar in 3 steps (L s s)
  half.start = 4 * kBarTicks;
  half.end = 8 * kBarTicks;
  half.period = kBarTicks / 2;
  half.n = 3;
  half.src = {0, kBarTicks / 6, kBarTicks / 3};
  half.cls = {0, 1, 1};
  e::DrumSeqSection two;  // two bars in 10 steps
  two.start = 8 * kBarTicks;
  two.end = 16 * kBarTicks;
  two.period = 2 * kBarTicks;
  two.n = 10;
  for (int k = 0; k < 10; ++k) two.src[static_cast<size_t>(k)] = k * (2 * kBarTicks) / 10;
  e::DrumSeqSection odd;  // a period of 3 beats: fits no bar
  odd.start = 16 * kBarTicks;
  odd.end = 20 * kBarTicks;
  odd.period = 3 * pq::kPpq;
  odd.n = 3;
  odd.src = {0, pq::kPpq, 2 * pq::kPpq};
  im.sections = {half, two, odd};
  e::DrumCycleShape c;
  e::drumCycleAt(im, nullptr, kBarTicks + 5, c);  // no section: straight 16ths
  CHECK(c.start == kBarTicks);
  CHECK(c.length == kBarTicks);
  CHECK(c.n == 16);
  CHECK(c.beats == 4);
  CHECK(c.src[5] == 5 * kBarTicks / 16);
  e::drumCycleAt(im, nullptr, 5 * kBarTicks + 100, c);  // tiled twice
  CHECK(c.start == 5 * kBarTicks);
  CHECK(c.n == 6);
  CHECK(c.src[3] == kBarTicks / 2);
  CHECK(c.src[4] == kBarTicks / 2 + kBarTicks / 6);
  CHECK(c.cls[3] == 0);
  CHECK(c.cls[5] == 1);
  e::drumCycleAt(im, nullptr, 11 * kBarTicks + 100, c);  // the second bar of a two-bar period: the cycle is the period
  CHECK(c.start == 10 * kBarTicks);
  CHECK(c.length == 2 * kBarTicks);
  CHECK(c.n == 10);
  CHECK(c.beats == 8);
  e::drumCycleAt(im, nullptr, 17 * kBarTicks, c);  // fits no bar: straight
  CHECK(c.start == 17 * kBarTicks);
  CHECK(c.n == 16);
  // 7/8: 14 sixteenths, 7 beats
  const pq::TimeSigChange ch[] = {{0, {7, 8}}};
  const pq::TimeSigMap sm = pq::TimeSigMap::create(ch).value();
  const Ticks bar78 = 7 * pq::kTicksPerWhole / 8;
  e::drumCycleAt(e::DrumSeqImage{}, &sm, 3 * bar78 + 7, c);
  CHECK(c.start == 3 * bar78);
  CHECK(c.length == bar78);
  CHECK(c.n == 14);
  CHECK(c.beats == 7);
  CHECK(e::drumFrameBeats(24) == 12);
  CHECK(e::drumFrameBeats(17) == 16);
  // DR.6: which cycles are the straight fallback (played unwarped), compound bars, the 16-beat cap
  e::drumCycleAt(im, nullptr, kBarTicks + 5, c);
  CHECK(c.straight);
  CHECK_FALSE(c.compound);
  CHECK_FALSE(c.capped);
  e::drumCycleAt(im, nullptr, 5 * kBarTicks + 100, c);
  CHECK_FALSE(c.straight);
  e::drumCycleAt(im, nullptr, 11 * kBarTicks + 100, c);
  CHECK_FALSE(c.straight);
  e::drumCycleAt(im, nullptr, 17 * kBarTicks, c);
  CHECK(c.straight);
  e::drumCycleAt(e::DrumSeqImage{}, &sm, 3 * bar78 + 7, c);  // 7/8: not compound
  CHECK_FALSE(c.compound);
  for (const auto& [num, den, compound, beats, capped] :
       std::vector<std::tuple<int32_t, int32_t, bool, int32_t, bool>>{{6, 8, true, 6, false},   {9, 8, true, 9, false},
                                                                      {12, 8, true, 12, false}, {3, 8, true, 3, false},
                                                                      {6, 4, false, 6, false},  {4, 4, false, 4, false},
                                                                      {17, 4, false, 16, true}, {19, 8, false, 16, true},
                                                                      {32, 4, false, 16, false}, {24, 8, true, 12, false}}) {
    CAPTURE(num);
    CAPTURE(den);
    const pq::TimeSigChange one[] = {{0, {num, den}}};
    const pq::TimeSigMap m = pq::TimeSigMap::create(one).value();
    e::drumCycleAt(e::DrumSeqImage{}, &m, 0, c);
    CHECK(c.compound == compound);
    CHECK(c.beats == beats);
    CHECK(c.capped == capped);
    CHECK(e::drumFrameBeatsCapped(num) == capped);
    // Auto over that bar (GL.6: the grouping table): threes when compound, else the count's conventional grouping —
    // twos in an even bar, the three last in an odd one (3 = 3)
    const e::DrumGroups g = e::drumGroupsOf(c.beats, e::drumGroupingIndex(e::kDrumGroupingAuto, c.beats, false, c.compound, 0, 0));
    if (compound) {
      CHECK(g.count == c.beats / 3);
      for (int32_t k = 0; k < g.count; ++k) CHECK(g.size[static_cast<size_t>(k)] == 3);
    } else {
      CHECK(g.size[0] == (c.beats % 2 == 0 ? 2 : c.beats == 3 ? 3 : 2));
      CHECK(g.size[static_cast<size_t>(g.count - 1)] == (c.beats % 2 == 0 ? 2 : 3));
    }
  }
  // the played tick of a step: through the warp, or itself for the straight 16ths
  {
    const Mos mos(2, 1);
    e::DrumCycleShape s;
    e::drumCycleAt(*mos.image, nullptr, 0, s);
    REQUIRE_FALSE(s.straight);
    CHECK(e::drumStepTick(s, mos.view(), s.src[1]) == doctest::Approx(static_cast<double>(mos.dst[1])));
    s.straight = true;
    CHECK(e::drumStepTick(s, mos.view(), s.src[1]) == static_cast<double>(s.src[1]));
  }
}

TEST_CASE("drum seq (DR.6): 6/8 plays in threes — the stage's bar is the kernel's on 3+3, not on 2+2+2") {
  const e::DrumSeqParams p = plain();
  const auto im = imageOf();
  const pq::TimeSigChange ch[] = {{0, {6, 8}}};
  Harness h;
  h.sigs = pq::TimeSigMap::create(ch).value();
  e::DrumSeqStage st(p, {}, im);
  const int64_t bar68 = kBar * 6 / 8;
  const std::vector<Hit> got = hits(h.run(st, {{0, gateOn(1)}}, {}, bar68 - 6000, 64));
  std::vector<double> steps;  // 12 sixteenths
  for (int k = 0; k <= 12; ++k) steps.push_back(static_cast<double>(k) * static_cast<double>(bar68) / 12.0);
  auto oracle = [&](bool compound) {
    auto fig = std::make_unique<e::DrumFigure>(e::drumStraightFigure(12));
    e::DrumFrame frame;
    frame.beats = 6;
    frame.groups = e::autoDrumGroups(6, compound);
    frame.barMs = static_cast<double>(bar68) / kSr * 1000.0;
    auto bar = std::make_unique<e::DrumBar>();
    e::DrumCarry carry;
    e::drumBar(*fig, frame, p.pattern, im->kit.shape(), 0, carry, *bar);
    std::vector<Hit> out;
    for (int32_t i = 0; i < bar->count; ++i) {
      const e::DrumEvent& ev = bar->events[static_cast<size_t>(i)];
      const int16_t key = im->kit.keyOf(ev);
      if (key < 0 || ev.step < 0) continue;
      out.push_back({static_cast<int64_t>(std::floor(steps[static_cast<size_t>(ev.step)] + 0.5)), key, std::clamp(ev.velocity, 0.0f, 1.0f)});
    }
    std::sort(out.begin(), out.end());
    return within(out, 0, bar68 - 6000);
  };
  std::vector<Hit> onSteps;
  for (const Hit& x : got)
    if (x.t % 6000 == 0) onSteps.push_back(x);
  CHECK(onSteps == oracle(true));
  CHECK(oracle(true) != oracle(false));  // (the grouping is audible: the test can tell them apart)
  // two kicks: on the bar's 1 and on its second dotted beat
  const int kick = im->kit.key[static_cast<size_t>(e::DrumRole::Kick)];
  std::vector<int64_t> kicks;
  for (const Hit& x : got)
    if (x.key == kick) kicks.push_back(x.t);
  CHECK(kicks == std::vector<int64_t>{0, bar68 / 2});
}

TEST_CASE("drum seq (DR.6): the Ride switch reads the Density knob — a hard gate plays busier on the Hat") {
  const auto im = imageOf();
  const int hat = im->kit.key[static_cast<size_t>(e::DrumRole::Hat)], ride = im->kit.key[static_cast<size_t>(e::DrumRole::Ride)];
  const int bell = im->kit.key[static_cast<size_t>(e::DrumRole::Bell)];
  auto count = [](const std::vector<Hit>& v, int key) { return std::count_if(v.begin(), v.end(), [&](const Hit& x) { return x.key == key; }); };
  e::DrumSeqParams p = plain();
  p.pattern.fill = 0.0f;
  Harness h;
  e::DrumSeqStage hard(p, {}, im);  // Density 1, a full-velocity note: × 1.27 — over the Ride's 1.1 as a product
  const std::vector<Hit> a = hits(h.run(hard, {{0, gateOn(1, 1.0f)}}, {}, kBar - 6000, 64));
  CHECK(count(a, hat) > 4);
  CHECK(count(a, ride) + count(a, bell) == 0);
  e::DrumSeqStage normal(p, {}, im);
  const std::vector<Hit> b = hits(h.run(normal, {{0, gateOn(1)}}, {}, kBar - 6000, 64));
  CHECK(a.size() > b.size());  // (busier all the same)
  p.pattern.density = 1.2f;  // the knob over 1.1: the Ride, however softly the note is held
  e::DrumSeqStage soft(p, {}, im);
  const std::vector<Hit> c = hits(h.run(soft, {{0, gateOn(1, 0.3f)}}, {}, kBar - 6000, 64));
  CHECK(count(c, ride) + count(c, bell) > 4);
}

TEST_CASE("drum seq (DR.6): a loop wrap keeps the phrase and what a bar tells the next — fills come in a loop shorter "
          "than the Phrase, an early note sounds once; a locate still restarts") {
  for (const bool human : {false, true}) {
    CAPTURE(human);
    e::DrumSeqParams p = human ? e::DrumSeqParams{} : plain();
    p.pattern.phrase = 4;
    p.pattern.fill = 2.0f;
    p.pattern.feel = e::DrumFeel::Push;  // (anticipates: the crash on the last step is held through the next 1)
    if (human) p.pattern.flam = 1.5f;
    const auto im = imageOf();
    for (const uint32_t block : {64u, 37u}) {  // (37: the wrap falls inside a block; 64: on a block's first frame)
      CAPTURE(block);
      e::DrumSeqStage st(p, {}, im);
      Harness h;
      Transport tr;  // a loop of 2 bars, 4 passes
      for (int k = 1; k < 4; ++k) tr.wraps.push_back({2 * k * kBar, 0});
      const auto out = h.run(st, {{0, gateOn(1)}}, tr, 8 * kBar - 9600, block);
      CHECK(h.rtViolations == 0);
      const std::vector<Hit> got = hits(out);
      // the oracle: bars 0 … 7 of the phrase in a row (carry and all), bar b on song bar b % 2
      std::vector<Hit> want;
      e::DrumCarry carry;
      int32_t fills = 0;
      for (int32_t b = 0; b < 8; ++b) {
        const e::DrumCarry before = carry;
        const int64_t shift = (b - b % 2) * kBar;
        for (Hit x : kernelBar(straightBar(h.tempo, b % 2), {}, 4, p, im->kit, b, carry, b == 0 ? 0 : INT64_MIN / 4, b == 0 ? kGrace : 0)) {
          x.t += shift;
          // what a bar plays after its own end is cut by the wrap at the loop's end (the queue restarts there)
          if (b % 2 == 1 && x.t >= (b + 1) * kBar) continue;
          want.push_back(x);
        }
        fills += carry.fill ? 1 : 0;
        if (b % 4 == 0 && b > 0) CHECK(before.anticipated);  // the phrase's fill bar told this one to hold its 1
      }
      CHECK(fills == 4);  // Fill 2, Phrase 4: its half and its end, twice
      want.erase(std::remove_if(want.begin(), want.end(), [](const Hit& x) { return x.t >= 8 * kBar - 9600; }), want.end());
      std::sort(want.begin(), want.end());
      CHECK(got == want);
      // The crash: on the gate's 1 and then only where a fill anticipates it (the last step of bars 1, 3, 5, 7); a
      // restart at every wrap would crash on every pass's 1 and never fill.
      const int crash = im->kit.key[static_cast<size_t>(e::DrumRole::Crash)];
      if (!human) {
        std::vector<int64_t> crashes;
        for (const Hit& x : got)
          if (x.key == crash) crashes.push_back(x.t);
        // DF.3: a fill may also play cymbal stabs (crash + kick) inside its span — the last 2 beats of bars 1, 3, 5, 7
        const std::vector<int64_t> landings = {0, 2 * kBar - kSixteenth, 4 * kBar - kSixteenth, 6 * kBar - kSixteenth};
        for (const int64_t t : landings) CHECK(std::count(crashes.begin(), crashes.end(), t) == 1);
        for (const int64_t t : crashes) {
          if (std::find(landings.begin(), landings.end(), t) != landings.end()) continue;
          const int64_t bar = t / kBar;
          CHECK(bar % 2 == 1);
          CHECK(t - bar * kBar >= kBar / 2);
        }
      }
    }
    // a LOCATE to the same place is a new gate: the phrase starts again (its crash on the 1)
    e::DrumSeqStage st(p, {}, im);
    Harness h;
    Transport tr;
    tr.locates.push_back({2 * kBar, 0});
    const std::vector<Hit> got = hits(h.run(st, {{0, gateOn(1)}}, tr, 3 * kBar - 9600, 64));
    e::DrumSeqStage st2(p, {}, im);
    Harness h2;
    const std::vector<Hit> fresh = hits(h2.run(st2, {{0, gateOn(1)}}, {}, kBar - 9600, 64));
    std::vector<Hit> after;
    for (Hit x : within(got, 2 * kBar, 3 * kBar - 9600)) {
      x.t -= 2 * kBar;
      after.push_back(x);
    }
    CHECK(after == fresh);
  }
}

TEST_CASE("drum seq (DR.6): a tempo edit re-times what is queued — the running bar and the bar built ahead; no early "
          "note twice, no late one lost") {
  e::DrumSeqParams p;  // humanise and flams on: events sit before and after their steps
  p.pattern.humanise = 1.0f;
  p.pattern.flam = 1.5f;
  p.pattern.feel = e::DrumFeel::Tension;
  p.pattern.fill = 0.0f;
  const auto im = imageOf();
  const pq::TempoPoint slowPts[] = {{0, 90.0}};
  const pq::TempoMap slow = pq::TempoMap::create(slowPts).value();
  const pq::TempoMap fast;  // 120
  // the edit: in the middle of bar 0 (bar 1 not built yet), and 6.7 ms before bar 1 (built ahead, its early notes out)
  for (const int64_t edit : {kBar / 2, kBar - 320}) {
    CAPTURE(edit);
    REQUIRE(edit % 64 == 0);
    e::DrumSeqStage st(p, {}, im);
    Harness h;
    h.tempoAt.emplace(edit, slow);
    const SampleTime posNew = Harness::remap(fast, slow, edit);  // the playhead's song sample under the new map
    auto engineTime = [&](int64_t songSample) { return edit + (songSample - posNew); };
    const int64_t end = engineTime(static_cast<int64_t>(slow.ticksToSamplesF(2 * kBarTicks, kSr))) - 9600;
    const auto out = h.run(st, {{0, gateOn(1)}}, {}, end, 64);
    CHECK(h.rtViolations == 0);
    const std::vector<Hit> got = hits(out);
    // the oracle
    const bool ahead = edit > kBar - static_cast<int64_t>(e::kDrumSeqLookaheadMs * 48.0) + 64;  // bar 1 was built (the lookahead) under the old map
    std::vector<Hit> want;
    int32_t earlySounded = 0, moved = 0;
    e::DrumCarry carry;
    const std::vector<Queued> bar0 = kernelQueue(straightBar(fast, 0), 4, p, im->kit, 0, carry);
    for (const Queued& q : bar0) {
      const int64_t old = std::max<int64_t>(q.at(straightBar(fast, 0)), 0);
      if (old < edit) {
        want.push_back({old, q.key, q.vel});  // sounded before the edit
      } else {
        want.push_back({engineTime(std::max<int64_t>(q.at(straightBar(slow, 0)), posNew)), q.key, q.vel});
        ++moved;
      }
    }
    if (ahead) {  // the same pattern it was built with (the old bar length), at the new times
      for (const Queued& q : kernelQueue(straightBar(fast, 1), 4, p, im->kit, 1, carry)) {
        const int64_t old = q.at(straightBar(fast, 1));
        if (old < edit) {
          want.push_back({old, q.key, q.vel});
          ++earlySounded;
        } else {
          want.push_back({engineTime(std::max<int64_t>(q.at(straightBar(slow, 1)), posNew)), q.key, q.vel});
        }
      }
      REQUIRE(earlySounded >= 1);  // (the case this is about: a note of bar 1 that sounded ahead of the line)
    } else {  // built after the edit: on the new map (its bar is longer: the kernel thins by time)
      for (const Hit& x : kernelBar(straightBar(slow, 1), {}, 4, p, im->kit, 1, carry, INT64_MIN / 4, 0))
        want.push_back({engineTime(x.t), x.key, x.vel});
    }
    if (!ahead) REQUIRE(moved >= 4);  // (the rest of bar 0; just before the line little of it is left)
    want.erase(std::remove_if(want.begin(), want.end(), [&](const Hit& x) { return x.t >= end; }), want.end());
    std::sort(want.begin(), want.end());
    CHECK(got == want);
    CHECK(got.size() == want.size());  // every note once
  }
}

TEST_CASE("drum seq (DR.6): a bar a section starts in the middle of plays straight 16ths UNWARPED; the section's own "
          "bars play its steps through the warp") {
  // a section from the middle of bar 0: half a bar in 4 steps, played L s s s at 5 : 1 : 1 : 1 (nodes on the / 8 grid)
  pq::WarpPool pool;
  const Ticks half = kBarTicks / 2;
  const std::vector<pq::WarpNode> nodes = {{half / 4, half * 5 / 8}, {half / 2, half * 6 / 8}, {half * 3 / 4, half * 7 / 8}};
  const pq::WarpCycleId cy = pool.addCycle(half, nodes);
  const pq::WarpRange range = pool.addWarp(std::vector<pq::WarpPiece>{{cy, half, 8 * kBarTicks, half}});
  auto im = imageOf();
  e::DrumSeqSection sec;
  sec.start = half;
  sec.end = 8 * kBarTicks;
  sec.period = half;
  sec.n = 4;
  sec.src = {0, half / 4, half / 2, half * 3 / 4};
  sec.cls = {0, 1, 1, 1};
  im->sections.push_back(sec);
  const e::DrumSeqParams p = plain();
  e::DrumSeqStage st(p, {}, im);
  Harness h;
  h.warp = pool.view(range);
  REQUIRE(e::drumPlayedTick(h.warp, half + half / 4) == doctest::Approx(static_cast<double>(half + half * 5 / 8)));  // the warp is live in bar 0
  const std::vector<Hit> got = hits(h.run(st, {{0, gateOn(1)}}, {}, 2 * kBar - 6000, 64));
  // bar 0: the section does not hold its start — straight 16ths at their written places, also in its second half
  // (through the warp the 16th at 9/16 of the bar would sound at 21/32: between the groove's nodes)
  e::DrumCarry carry;
  const std::vector<Hit> bar0 = kernelBar(straightBar(h.tempo, 0), {}, 4, p, im->kit, 0, carry, 0, kGrace);
  CHECK(within(got, 0, kBar - 6000) == within(bar0, 0, kBar - 6000));
  size_t secondHalf = 0;
  for (const Hit& x : within(got, kBar / 2, kBar - 6000)) {
    CHECK(x.t % kSixteenth == 0);
    ++secondHalf;
  }
  CHECK(secondHalf >= 4);
  // bar 1: the section's steps (its period tiled twice), played through the warp
  std::vector<double> steps;
  for (int r = 0; r < 2; ++r)
    for (const int64_t eighths : {0, 5, 6, 7}) steps.push_back(static_cast<double>(kBar + r * kBar / 2 + eighths * kBar / 16));
  steps.push_back(static_cast<double>(2 * kBar));
  const std::vector<Hit> bar1 = kernelBar(steps, {0, 1, 1, 1, 0, 1, 1, 1}, 4, p, im->kit, 1, carry, 0, 0);
  CHECK(within(got, kBar, 2 * kBar - 6000) == within(bar1, kBar, 2 * kBar - 6000));
}

TEST_CASE("drum seq (DR.3): no kit is silence; a role without a pad is dropped; Toms run high to low") {
  const e::DrumSeqParams p;
  {
    e::DrumSeqStage st(p, {}, imageOf(e::DrumSeqKit{}));
    Harness h;
    const auto out = h.run(st, {{0, gateOn(1)}, {2 * kBar, gateOff(1)}}, {}, 3 * kBar, 64);
    CHECK(out.empty());
    CHECK(st.barsBuilt() == 0);
    CHECK(h.rtViolations == 0);
    e::DrumSeqStage none(p);  // no image at all
    CHECK(h.run(none, {{0, gateOn(1)}}, {}, kBar, 64).empty());
  }
  {
    e::DrumSeqKit kit;  // kick and snare only
    kit.key[static_cast<size_t>(e::DrumRole::Kick)] = 36;
    kit.key[static_cast<size_t>(e::DrumRole::Snare)] = 38;
    e::DrumSeqStage st(p, {}, imageOf(kit));
    Harness h;
    const std::vector<Hit> got = hits(h.run(st, {{0, gateOn(1)}}, {}, 4 * kBar, 64));
    REQUIRE(got.size() >= 8);
    for (const Hit& x : got) CHECK((x.key == 36 || x.key == 38));
  }
  {
    e::DrumSeqKit kit = fullKit();
    e::DrumEvent ev;
    ev.role = e::DrumRole::Tom;
    ev.tomIndex = 0;
    CHECK(kit.keyOf(ev) == 60);
    ev.tomIndex = 2;
    CHECK(kit.keyOf(ev) == 58);
    ev.tomIndex = 7;  // more Toms asked than pads: the lowest
    CHECK(kit.keyOf(ev) == 58);
    ev.role = e::DrumRole::Perc2;
    kit.key[static_cast<size_t>(e::DrumRole::Perc2)] = -1;
    CHECK(kit.keyOf(ev) == -1);
    CHECK_FALSE(kit.shape().has(e::DrumRole::Perc2));
    CHECK(kit.shape().has(e::DrumRole::Tom));
    CHECK(kit.shape().toms == 3);
    CHECK(e::DrumSeqKit{}.empty());
    // fills run over the Tom pads: a phrase of 1 bar with a long fill plays all three keys, the highest first
    e::DrumSeqParams q = plain();
    q.pattern.phrase = 1;
    q.pattern.fill = 2.0f;
    q.pattern.feel = e::DrumFeel::Even;
    e::DrumSeqStage st(q, {}, imageOf(fullKit()));
    Harness h;
    const std::vector<Hit> got = hits(h.run(st, {{0, gateOn(1)}}, {}, kBar, 64));
    std::vector<int> toms;
    for (const Hit& x : got)
      if (x.key >= 58 && x.key <= 60 && (toms.empty() || toms.back() != x.key)) toms.push_back(x.key);
    if (toms.size() >= 2) CHECK(std::is_sorted(toms.rbegin(), toms.rend()));
  }
}

TEST_CASE("drum seq (DR.3): the free clock (stopped) plays bars from the gate's start; a locate restarts the phrase") {
  const e::DrumSeqParams p = plain();
  const auto im = imageOf();
  {
    e::DrumSeqStage st(p, {}, im);
    Harness h;
    Transport tr;
    tr.playing = false;
    const auto out = h.run(st, {{1234, gateOn(1)}, {1234 + 2 * kBar, gateOff(1)}}, tr, 3 * kBar, 64);
    checkPaired(out);
    CHECK(h.rtViolations == 0);
    const std::vector<Hit> got = hits(out);
    std::vector<double> bar0, bar1;
    for (int k = 0; k <= 16; ++k) {
      bar0.push_back(1234.0 + k * 6000.0);
      bar1.push_back(1234.0 + kBar + k * 6000.0);
    }
    e::DrumCarry carry;
    std::vector<Hit> want = kernelBar(bar0, {}, 4, p, im->kit, 0, carry, 1234, kGrace);
    const std::vector<Hit> b1 = kernelBar(bar1, {}, 4, p, im->kit, 1, carry, 1234, 0);
    want.insert(want.end(), b1.begin(), b1.end());
    std::sort(want.begin(), want.end());
    CHECK(got == want);
  }
  {
    // playing; at 1.5 bars the playhead jumps to bar 8: the phrase starts again there (its crash)
    e::DrumSeqStage st(p, {}, im);
    Harness h;
    Transport tr;
    tr.locates.push_back({kBar + kBar / 2, 8 * kBar});
    const std::vector<Hit> got = hits(h.run(st, {{0, gateOn(1)}}, tr, 3 * kBar, 64));
    e::DrumSeqStage st2(p, {}, im);
    Harness h2;
    const std::vector<Hit> fresh = hits(h2.run(st2, {{0, gateOn(1)}}, {}, kBar, 64));
    std::vector<Hit> after;
    for (Hit x : within(got, kBar + kBar / 2, 2 * kBar + kBar / 2 - 6000)) {
      x.t -= kBar + kBar / 2;
      after.push_back(x);
    }
    CHECK(after == within(fresh, 0, kBar - 6000));
    // stop while held: the free clock takes over at once (a new phrase from that sample)
    e::DrumSeqStage st3(p, {}, im);
    Harness h3;
    Transport stop;
    stop.stop = kBar / 2;
    const std::vector<Hit> stopped = hits(h3.run(st3, {{0, gateOn(1)}}, stop, 2 * kBar, 64));
    std::vector<Hit> tail;
    for (Hit x : within(stopped, kBar / 2, kBar / 2 + kBar - 6000)) {
      x.t -= kBar / 2;
      tail.push_back(x);
    }
    CHECK(tail == within(fresh, 0, kBar - 6000));
  }
}

TEST_CASE("drum seq (DR.3): the handover — flush ends the notes and hands the gate on; an adopting stage continues") {
  const e::DrumSeqParams p;
  const auto im = imageOf();
  // one stage straight through
  e::DrumSeqStage whole(p, {}, im);
  Harness h;
  const auto ref = h.run(whole, {{0, gateOn(1)}, {3 * kBar, gateOff(1)}}, {}, 4 * kBar, 64);
  // the same with a new stage adopting at 1.25 bars
  e::DrumSeqStage a(p, {}, im), b(p, {}, im);
  Harness h2;
  SampleTime pos = 0;
  const int64_t cut = kBar + kBar / 4;
  auto first = h2.run(a, {{0, gateOn(1)}, {3 * kBar, gateOff(1)}}, {}, cut, 64, 0, &pos);
  REQUIRE(b.adoptFn != nullptr);
  REQUIRE(b.adoptFn == a.adoptFn);
  b.adoptFn(&b, &a);
  const auto second = h2.run(b, {{0, gateOn(1)}, {3 * kBar, gateOff(1)}}, {}, 4 * kBar, 64, cut, &pos);
  first.insert(first.end(), second.begin(), second.end());
  REQUIRE(first.size() == ref.size());
  for (size_t i = 0; i < ref.size(); ++i) {
    CHECK(first[i].t == ref[i].t);
    CHECK(first[i].ev.noteId == ref[i].ev.noteId);
    CHECK(first[i].ev.key == ref[i].ev.key);
  }
  // flush: sounding notes end at the frame, the gate note goes to `held`
  e::DrumSeqStage c(plain(), {}, im);
  Harness h3;
  const auto played = h3.run(c, {{0, gateOn(7)}}, {}, 100, 100);
  size_t ons = 0;
  for (const Ev& x : played) ons += x.ev.kind == e::NoteEventKind::NoteOn;
  REQUIRE(ons >= 1);
  e::EventBuffer out(64), held(64);
  uint64_t v = pq::alloc_trap::countRtViolations([&] { c.flushFn(&c, 5, out, held); });
  CHECK(v == 0);
  CHECK(out.size() == ons);
  for (uint32_t i = 0; i < out.size(); ++i) {
    CHECK(out.list().events[i].kind == e::NoteEventKind::NoteOff);
    CHECK(out.list().events[i].frame == 5);
  }
  REQUIRE(held.size() == 1);
  CHECK(held.list().events[0].kind == e::NoteEventKind::NoteOn);
  CHECK(held.list().events[0].noteId == 7);
  CHECK(c.heldCount() == 0);
}

TEST_CASE("drum seq (DR.3, DF.1): a new image (kit, figures) through the mailbox plays at once; AllNotesOff passes") {
  const e::DrumSeqParams p = plain();
  e::DrumSeqKit kickOnly;
  kickOnly.key[static_cast<size_t>(e::DrumRole::Kick)] = 36;
  auto box = std::make_shared<e::DrumSeqMailbox>();
  e::DrumSeqStage st(p, {}, imageOf(kickOnly), box);
  Harness h;
  SampleTime pos = 0;
  auto out = h.run(st, {{0, gateOn(1)}}, {}, kBar / 2, 64, 0, &pos);
  e::DrumSeqKit moved = kickOnly;
  moved.key[static_cast<size_t>(e::DrumRole::Kick)] = 40;
  auto next = std::make_unique<e::DrumSeqImage>();
  next->kit = moved;
  box->post(std::move(next));
  const auto rest = h.run(st, {{0, gateOn(1)}}, {}, 2 * kBar, 64, kBar / 2, &pos);
  out.insert(out.end(), rest.begin(), rest.end());
  const std::vector<Hit> got = hits(out);
  REQUIRE_FALSE(got.empty());
  for (const Hit& x : got) CHECK(x.key == (x.t < kBar / 2 ? 36 : 40));  // DF.1: from the block it arrives in
  CHECK(std::any_of(got.begin(), got.end(), [](const Hit& x) { return x.key == 40; }));
  CHECK(h.rtViolations == 0);
  // AllNotesOff: the gate ends, the event goes on
  e::NoteEvent all;
  all.kind = e::NoteEventKind::AllNotesOff;
  e::DrumSeqStage st2(p, {}, imageOf());
  Harness h2;
  const auto o2 = h2.run(st2, {{0, gateOn(1)}, {kBar / 2, all}}, {}, 2 * kBar, 64);
  CHECK(std::any_of(o2.begin(), o2.end(), [](const Ev& x) { return x.ev.kind == e::NoteEventKind::AllNotesOff; }));
  for (const Ev& x : o2)
    if (x.ev.kind == e::NoteEventKind::NoteOn) CHECK(x.t < kBar / 2);
  CHECK(st2.heldCount() == 0);
}

TEST_CASE("drum seq (DS.2): Level scales a drum's velocities, Nudge moves its notes by the ms; the others stay; RtScope") {
  auto run = [&](const e::DrumSeqParams& p) {
    e::DrumSeqStage st(p, {}, imageOf());
    Harness h;
    const std::vector<Ev> out = h.run(st, {{0, gateOn(1)}, {2 * kBar, gateOff(1)}}, {}, 2 * kBar + 4800, 256);
    CHECK(h.rtViolations == 0);
    return hits(out);
  };
  const int kick = 36 + static_cast<int>(e::DrumRole::Kick), snare = 36 + static_cast<int>(e::DrumRole::Snare);
  e::DrumSeqParams p = plain();
  const std::vector<Hit> ref = run(p);
  auto only = [](const std::vector<Hit>& v, int key, bool want) {
    std::vector<Hit> r;
    for (const Hit& x : v)
      if ((x.key == key) == want) r.push_back(x);
    return r;
  };
  REQUIRE_FALSE(only(ref, kick, true).empty());
  // Level 0.5 on the kick: its velocities halved, nothing else changes.
  e::DrumSeqParams lv = p;
  e::setDrumSeqStageParam(lv, e::drumLevelParam(e::DrumRole::Kick), 0.5f);
  const std::vector<Hit> quiet = run(lv);
  const std::vector<Hit> k0 = only(ref, kick, true), k1 = only(quiet, kick, true);
  REQUIRE(k0.size() == k1.size());
  for (size_t i = 0; i < k0.size(); ++i) {
    CHECK(k1[i].t == k0[i].t);
    CHECK(k1[i].vel == doctest::Approx(k0[i].vel * 0.5f));
  }
  CHECK(only(quiet, kick, false) == only(ref, kick, false));
  // Nudge +20 ms on the snare: every snare 960 samples later (48 kHz), the rest where they were.
  e::DrumSeqParams nd = p;
  e::setDrumSeqStageParam(nd, e::drumNudgeParam(e::DrumRole::Snare), 20.0f);
  const std::vector<Hit> late = run(nd);
  const std::vector<Hit> s0 = only(ref, snare, true), s1 = only(late, snare, true);
  REQUIRE(s0.size() == s1.size());
  REQUIRE_FALSE(s0.empty());
  for (size_t i = 0; i < s0.size(); ++i) CHECK(s1[i].t == s0[i].t + 960);
  CHECK(only(late, snare, false) == only(ref, snare, false));
  // An earlier Nudge (−50 ms) still sounds: the bar is built far enough ahead.
  e::setDrumSeqStageParam(nd, e::drumNudgeParam(e::DrumRole::Snare), -50.0f);
  const std::vector<Hit> early = only(run(nd), snare, true);
  REQUIRE(early.size() == s0.size());
  for (size_t i = 0; i < s0.size(); ++i) CHECK(early[i].t == s0[i].t - 2400);
  // The clamps.
  e::setDrumSeqStageParam(nd, e::drumNudgeParam(e::DrumRole::Snare), 999.0f);
  CHECK(nd.nudgeMs[static_cast<size_t>(e::DrumRole::Snare)] == e::kDrumNudgeMaxMs);
  e::setDrumSeqStageParam(nd, e::drumLevelParam(e::DrumRole::Snare), -1.0f);
  CHECK(nd.level[static_cast<size_t>(e::DrumRole::Snare)] == 0.0f);
}

// ---- DS.4: pitch ------------------------------------------------------------------------------------------------------

namespace {
struct PitchOn {
  int64_t t;
  int key;
  float hz;
  uint32_t id;
};
// The stage's note-ons (with their Hz) and its Pitch events (by note id: target Hz, ramp frames) over `bars` bars.
struct PitchRun {
  std::vector<PitchOn> ons;
  std::map<uint32_t, std::pair<float, uint32_t>> glides;
  uint64_t rtViolations = 0;
};
PitchRun pitchRun(const e::DrumSeqParams& p, int bars = 4) {
  e::DrumSeqStage st(p, {}, imageOf());
  Harness h;
  const std::vector<Ev> out = h.run(st, {{0, gateOn(1)}, {bars * kBar, gateOff(1)}}, {}, bars * kBar + 4800, 256);
  PitchRun r;
  r.rtViolations = h.rtViolations;
  for (const Ev& x : out) {
    if (x.ev.kind == e::NoteEventKind::NoteOn) r.ons.push_back({x.t, x.ev.key, x.ev.hz, x.ev.noteId});
    if (x.ev.kind == e::NoteEventKind::Pitch) r.glides[x.ev.noteId] = {x.ev.hz, x.ev.rampFrames};
  }
  return r;
}
double centsOf(const PitchOn& o) { return 1200.0 * std::log2(static_cast<double>(o.hz) / static_cast<double>(e::drumKeyHz(o.key))); }
}  // namespace

TEST_CASE("drum seq (DS.4): pitch — all 0 plays every note at its pad key's Hz exactly, no glide; Pitch moves one drum; "
          "Variation repeats per Seed; the fill ramps; Bend glides; RtScope") {
  const int snare = 36 + static_cast<int>(e::DrumRole::Snare), kick = 36 + static_cast<int>(e::DrumRole::Kick);
  e::DrumSeqParams p = plain();
  p.pattern.fill = 1.0f;  // (a fill in the phrase's last bar only)
  const PitchRun ref = pitchRun(p);
  REQUIRE(ref.ons.size() > 20);
  CHECK(ref.rtViolations == 0);
  for (const PitchOn& o : ref.ons) CHECK(o.hz == e::drumKeyHz(o.key));  // bit-exact: the notes as before DS.4
  CHECK(ref.glides.empty());
  // Pitch +1200 on the snare: its notes an octave up (twice the Hz), the same times; every other note untouched.
  e::DrumSeqParams up = p;
  e::setDrumSeqStageParam(up, e::drumPitchParam(e::DrumRole::Snare), 1200.0f);
  const PitchRun oct = pitchRun(up);
  REQUIRE(oct.ons.size() == ref.ons.size());
  size_t snares = 0;
  for (size_t i = 0; i < ref.ons.size(); ++i) {
    CHECK(oct.ons[i].t == ref.ons[i].t);
    CHECK(oct.ons[i].key == ref.ons[i].key);
    if (ref.ons[i].key == snare) {
      ++snares;
      CHECK(oct.ons[i].hz == doctest::Approx(2.0f * ref.ons[i].hz).epsilon(1e-6));
    } else {
      CHECK(oct.ons[i].hz == ref.ons[i].hz);
    }
  }
  CHECK(snares > 2);
  // Variation 300 c on the kick: each kick within ± 300 c, not all alike; the same Seed the same pitches, another Seed others.
  e::DrumSeqParams var = p;
  e::setDrumSeqStageParam(var, e::drumPitchVarParam(e::DrumRole::Kick), 300.0f);
  const PitchRun v1 = pitchRun(var), v2 = pitchRun(var);
  std::vector<double> c1, c2;
  for (const PitchOn& o : v1.ons)
    if (o.key == kick) c1.push_back(centsOf(o));
  for (const PitchOn& o : v2.ons)
    if (o.key == kick) c2.push_back(centsOf(o));
  REQUIRE(c1.size() > 2);
  CHECK(c1 == c2);
  CHECK(*std::max_element(c1.begin(), c1.end()) - *std::min_element(c1.begin(), c1.end()) > 30.0);
  for (const double c : c1) CHECK(std::fabs(c) <= 300.01);
  var.pattern.seed = 7;
  std::vector<double> c3;
  for (const PitchOn& o : pitchRun(var).ons)
    if (o.key == kick) c3.push_back(centsOf(o));
  CHECK(c3 != c1);
  // The fill ramp (+600 c on every drum): notes outside the fill bar stay at 0; in the fill they rise toward 600.
  e::DrumSeqParams fill = p;
  for (int r = 0; r < e::kDrumRoleCount; ++r) e::setDrumSeqStageParam(fill, e::drumFillPitchParam(static_cast<e::DrumRole>(r)), 600.0f);
  const PitchRun fr = pitchRun(fill);
  double before = 0.0, in = 0.0, last = -1.0;
  bool rising = true;
  for (const PitchOn& o : fr.ons) {
    const double c = centsOf(o);
    if (o.t < 3 * kBar) before = std::max(before, std::fabs(c));
    else if (o.t < 4 * kBar && c > 0.5) {
      in = std::max(in, c);
      rising = rising && c >= last - 1e-3;
      last = c;
    }
    CHECK(c <= 600.01);
  }
  CHECK(before < 1e-3);
  CHECK(in > 100.0);
  CHECK(rising);
  // Bend −1200 c over 100 ms on the snare: each snare note-on is followed by a glide to half its Hz over 4800 frames.
  e::DrumSeqParams bend = p;
  e::setDrumSeqStageParam(bend, e::drumBendParam(e::DrumRole::Snare), -1200.0f);
  e::setDrumSeqStageParam(bend, e::drumBendMsParam(e::DrumRole::Snare), 100.0f);
  const PitchRun br = pitchRun(bend);
  CHECK(br.rtViolations == 0);
  size_t glides = 0;
  for (const PitchOn& o : br.ons) {
    const auto it = br.glides.find(o.id);
    if (o.key != snare) {
      CHECK(it == br.glides.end());
      continue;
    }
    REQUIRE(it != br.glides.end());
    ++glides;
    CHECK(it->second.first == doctest::Approx(o.hz * 0.5f).epsilon(1e-6));
    CHECK(it->second.second == 4800u);
  }
  CHECK(glides == snares);
  // The clamps.
  e::setDrumSeqStageParam(bend, e::drumPitchParam(e::DrumRole::Snare), 9999.0f);
  CHECK(bend.pitchCents[static_cast<size_t>(e::DrumRole::Snare)] == e::kDrumPitchMaxCents);
  e::setDrumSeqStageParam(bend, e::drumPitchVarParam(e::DrumRole::Snare), -5.0f);
  CHECK(bend.pitchVar[static_cast<size_t>(e::DrumRole::Snare)] == 0.0f);
  e::setDrumSeqStageParam(bend, e::drumBendMsParam(e::DrumRole::Snare), 0.0f);
  CHECK(bend.bendMs[static_cast<size_t>(e::DrumRole::Snare)] == e::kDrumBendMinMs);
}

// ---- GL.6: the groove's metric grid and additive groupings ------------------------------------------------------------
namespace {

// A section of `beats` beats × `sub` steps per beat over a 4/4 bar (straight; `beats` 0: an old-style section that
// leaves the beats to the signature).
std::shared_ptr<e::DrumSeqImage> meterImage(int32_t beats, int32_t sub, int32_t n = -1) {
  auto im = imageOf();
  e::DrumSeqSection sec;
  sec.start = 0;
  sec.end = 64 * kBarTicks;
  sec.period = kBarTicks;
  const int32_t B = beats > 0 ? beats : 4;
  sec.n = n > 0 ? n : B * sub;
  sec.beats = beats;
  sec.sub = sub;
  const int32_t per = sec.n / B;  // (steps per beat as written: an old-style section's 16 are 4 per beat)
  for (int32_t k = 0; k < B; ++k)
    for (int32_t j = 0; j < per; ++j) {
      const Ticks c0 = pq::tupletPosition(0, kBarTicks, B, k), c1 = pq::tupletPosition(0, kBarTicks, B, k + 1);
      sec.src[static_cast<size_t>(k * per + j)] = pq::tupletPosition(c0, c1 - c0, per, j);
    }
  im->sections.push_back(sec);
  return im;
}

// Bar `bar` of the phrase through the stage's own function (drumSeqBar) on the written steps.
std::unique_ptr<e::DrumBar> meterBar(const e::DrumSeqImage& im, const e::DrumSeqParams& p, int32_t bar, e::DrumCarry& carry,
                                     e::DrumCycleShape* shapeOut = nullptr) {
  e::DrumCycleShape shape;
  e::drumCycleAt(im, nullptr, 0, shape);
  std::array<double, e::kDrumMaxSteps + 1> at{};
  for (int32_t k = 0; k < shape.n; ++k) at[static_cast<size_t>(k)] = static_cast<double>(shape.src[static_cast<size_t>(k)]);
  at[static_cast<size_t>(shape.n)] = static_cast<double>(shape.length);
  auto fig = std::make_unique<e::DrumFigure>();
  auto out = std::make_unique<e::DrumBar>();
  REQUIRE(e::drumSeqBar(shape, at.data(), 2000.0, p, e::kDrumGateFullVelocity, im.kit, bar, carry, *fig, *out));
  if (shapeOut != nullptr) *shapeOut = shape;
  return out;
}

std::set<int32_t> stepsOf(const e::DrumBar& b, e::DrumRole role) {  // the main hits (no fills, ghosts)
  std::set<int32_t> s;
  for (int32_t i = 0; i < b.count; ++i) {
    const e::DrumEvent& ev = b.events[static_cast<size_t>(i)];
    if (ev.role == role && ev.step >= 0 && (ev.flags & (e::kDrumEventFill | e::kDrumEventGhost)) == 0) s.insert(ev.step);
  }
  return s;
}

}  // namespace

TEST_CASE("drum seq (GL.6): the cycle's beats and sub-beats are the groove's; ÷4 × 4 in 4/4 plays exactly as before") {
  e::DrumCycleShape s;
  e::drumCycleAt(*meterImage(7, 3), nullptr, 0, s);
  CHECK(s.n == 21);
  CHECK(s.beats == 7);
  CHECK(s.sub == 3);
  CHECK_FALSE(s.straight);
  // A section that leaves the beats to the signature (beats 0) reads the bar's, as before GL.6.
  e::drumCycleAt(*meterImage(0, 1, 16), nullptr, 0, s);
  CHECK(s.beats == 4);
  CHECK(s.sub == 1);
  // ÷4 × 4 (16 steps, beats 4 from the groove) = the same 16 steps with the signature's 4 beats: bar for bar.
  for (const e::DrumFeel feel : {e::DrumFeel::Backbeat, e::DrumFeel::Depth, e::DrumFeel::Push}) {
    e::DrumSeqParams p = plain();
    p.pattern.feel = feel;
    e::DrumCarry c1, c2;
    for (int32_t bar = 0; bar < 8; ++bar) {
      const auto a = meterBar(*meterImage(4, 4), p, bar, c1);
      const auto b = meterBar(*meterImage(0, 1, 16), p, bar, c2);
      REQUIRE(a->count == b->count);
      for (int32_t i = 0; i < a->count; ++i) {
        const e::DrumEvent &x = a->events[static_cast<size_t>(i)], &y = b->events[static_cast<size_t>(i)];
        CHECK(x.phase == y.phase);
        CHECK(x.velocity == y.velocity);
        CHECK(x.role == y.role);
        CHECK(x.step == y.step);
      }
    }
  }
}

TEST_CASE("drum seq (GL.6): in a bar of 7 (2+2+3) kick and snare land only on the groups' starts — beats 0, 2, 4") {
  for (const int32_t sub : {1, 3, 4}) {
    for (const e::DrumFeel feel : {e::DrumFeel::Even, e::DrumFeel::Backbeat, e::DrumFeel::Depth}) {
      for (const int32_t seed : {0, 7, 1234}) {
        CAPTURE(sub);
        CAPTURE(static_cast<int>(feel));
        CAPTURE(seed);
        e::DrumSeqParams p = plain();
        p.pattern.feel = feel;
        p.pattern.seed = seed;
        p.pattern.fill = 0.0f;  // (a fill plays on every step it reaches)
        const auto im = meterImage(7, sub);
        e::DrumCarry carry;
        std::set<int32_t> kicks, snares;
        for (int32_t bar = 0; bar < 4; ++bar) {
          const auto b = meterBar(*im, p, bar, carry);
          for (const int32_t k : stepsOf(*b, e::DrumRole::Kick)) kicks.insert(k);
          for (const int32_t k : stepsOf(*b, e::DrumRole::Snare)) snares.insert(k);
        }
        const std::set<int32_t> starts{0, 2 * sub, 4 * sub};
        CHECK(kicks.count(0) == 1);
        for (const int32_t k : kicks) CHECK(starts.count(k) == 1);
        for (const int32_t k : snares) CHECK(starts.count(k) == 1);
        CHECK(snares.count(2 * sub) == 1);  // the snare answers on the second group's start
      }
    }
  }
  // 3+2 (Auto 5): kick on the 1, snare on the second group (beat 3); 2+2+2+3 (Auto 9): kick 0, 4, snare 2, 6.
  e::DrumSeqParams p = plain();
  p.pattern.fill = 0.0f;
  e::DrumCarry carry;
  auto five = meterBar(*meterImage(5, 2), p, 1, carry);
  CHECK(stepsOf(*five, e::DrumRole::Kick) == std::set<int32_t>{0});
  CHECK(stepsOf(*five, e::DrumRole::Snare) == std::set<int32_t>{6});
  auto nine = meterBar(*meterImage(9, 2), p, 1, carry);
  CHECK(stepsOf(*nine, e::DrumRole::Kick) == std::set<int32_t>{0, 8});
  CHECK(stepsOf(*nine, e::DrumRole::Snare) == std::set<int32_t>{4, 12});
}

TEST_CASE("drum seq (GL.6): a grouping inside the beat accents its starts; Grouping picks and varies the groups") {
  // 4 beats × 5 (khanda: 3+2): the hat is louder on each beat's third sub-beat (the second group's start) than on the
  // sub-beats around it.
  e::DrumSeqParams p = plain();
  p.pattern.fill = 0.0f;
  p.pattern.open = 0.0f;  // (an open hat takes the closed hat's step)
  e::DrumCarry carry;
  const auto b = meterBar(*meterImage(4, 5), p, 1, carry);
  std::array<float, 20> hat{};
  for (int32_t i = 0; i < b->count; ++i) {
    const e::DrumEvent& ev = b->events[static_cast<size_t>(i)];
    if (ev.role == e::DrumRole::Hat && ev.step >= 0 && (ev.flags & e::kDrumEventOrnament) == 0) hat[static_cast<size_t>(ev.step)] = ev.velocity;
  }
  for (int32_t beat = 0; beat < 4; ++beat) {
    CAPTURE(beat);
    const auto v = [&](int32_t j) { return hat[static_cast<size_t>(beat * 5 + j)]; };
    CHECK(v(3) > v(2));
    CHECK(v(3) > v(4));
  }
  // The same bar of 4 × 4 (2+2 inside: equal) has no such accent: the frame carries no inner grouping.
  const e::DrumFrame even = e::drumSeqFrame(4, 4, false, 16, p, 0, 2000.0);
  CHECK(even.subGroups.count == 2);  // 2+2 (equal: adds nothing)
  const e::DrumFrame khanda = e::drumSeqFrame(4, 5, false, 20, p, 0, 2000.0);
  CHECK(khanda.subGroups.count == 2);
  CHECK(khanda.subGroups.size[0] == 3);
  CHECK(khanda.accent == e::DrumAccent::Lattice);  // (4 beats: 2+2, the backbeat)
  // Grouping: an item of the list; Vary changes it at the phrase boundary (phrase 4 bars: bars 4 … 7 are phrase 1).
  p.grouping = e::kDrumGroupingFirstItem + 1;  // 7 = 3+2+2
  e::DrumFrame f = e::drumSeqFrame(7, 1, false, 7, p, 0, 2000.0);
  CHECK(f.groups.size[0] == 3);
  CHECK(f.accent == e::DrumAccent::Starts);
  p.grouping = e::kDrumGroupingVary;
  p.pattern.phrase = 4;
  const e::DrumFrame a = e::drumSeqFrame(7, 3, false, 21, p, 3, 2000.0), v = e::drumSeqFrame(7, 3, false, 21, p, 4, 2000.0);
  CHECK(a.groups.size[2] == 3);  // phrase 0: the convention, 2+2+3
  CHECK(v.groups.size[2] != 3);  // phrase 1: another grouping of 7
  CHECK(a.subGroups.size[0] == 3);
  CHECK(v.subGroups.count == 1);  // (3 has one grouping: inside the beat it stays)
  // and the kick follows it: in phrase 1 the kicks sit on that grouping's starts
  e::DrumCarry c2;
  p.pattern.fill = 0.0f;
  const auto im = meterImage(7, 1);
  const auto vb = meterBar(*im, p, 5, c2);
  std::set<int32_t> starts;
  for (int32_t i = 0, at = 0; i < v.groups.count; at += v.groups.size[static_cast<size_t>(i)], ++i) starts.insert(at);
  for (const int32_t k : stepsOf(*vb, e::DrumRole::Kick)) CHECK(starts.count(k) == 1);
  for (const int32_t k : stepsOf(*vb, e::DrumRole::Snare)) CHECK(starts.count(k) == 1);
}

// ---- DF.1: live changes (drum_seq.h "Live changes") ------------------------------------------------------------------

TEST_CASE("drum seq (DF.1): an unchanged input plays the same notes — a slot that moves without changing a param, an "
          "identical image re-posted") {
  const e::DrumSeqParams p = plain();
  using M = e::DrumSeqStage::Mapping;
  const std::vector<M> map = {{e::DrumSeqParamId::Grouping, 0, 5.0f, 0.0f}};
  Harness h;
  h.params = {0.0f};
  e::DrumSeqStage base(p, map, imageOf());
  const std::vector<Hit> same = hits(h.run(base, {{0, gateOn(1)}}, {}, 2 * kBar, 64));
  // Grouping = round(5 · v): 0 → 0.04 is still Auto: no rebuild
  Harness h2;
  h2.params = {0.0f};
  h2.paramsAt[kBar / 3 - (kBar / 3) % 64] = {0.04f};
  auto box = std::make_shared<e::DrumSeqMailbox>();
  e::DrumSeqStage st(p, map, imageOf(), box);
  SampleTime pos = 0;
  std::vector<Ev> out = h2.run(st, {{0, gateOn(1)}}, {}, kBar / 2, 64, 0, &pos);
  CHECK(st.liveRebuilds() == 0);
  // an identical image: rebuilt (an image is not compared), the same notes (the same seed and bar)
  box->post(std::make_unique<e::DrumSeqImage>(*imageOf()));
  const std::vector<Ev> rest = h2.run(st, {}, {}, 2 * kBar, 64, kBar / 2, &pos);
  out.insert(out.end(), rest.begin(), rest.end());
  CHECK(st.liveRebuilds() == 1);
  CHECK(hits(out) == same);
  checkPaired(out);
  CHECK(h2.rtViolations == 0);
}

TEST_CASE("drum seq (DF.1): a note that sounded ahead of its step (negative Nudge) is not played again by a rebuild") {
  e::DrumSeqParams p = plain();
  using M = e::DrumSeqStage::Mapping;
  // the Kick's Nudge from slot 0 (ms), Density from slot 1 (knob 0 … 2)
  const std::vector<M> map = {{e::DrumSeqParamId::NudgeKick, 0, 1.0f, 0.0f}, {e::DrumSeqParamId::Density, 1, 2.0f, 0.0f}};
  const auto im = imageOf();
  const int kick = im->kit.key[static_cast<size_t>(e::DrumRole::Kick)];
  auto kicksNear = [&](const std::vector<Hit>& v, int64_t at) {
    return std::count_if(v.begin(), v.end(), [&](const Hit& x) { return x.key == kick && x.t > at - 3000 && x.t < at + 3000; });
  };
  // bar 1's downbeat kick sounds 40 ms (1920 samples) early, inside bar 0; 640 samples before the line the Nudge goes
  // to 0 and Density moves (a real rebuild of both bars): the kick at the line must not sound a second time
  Harness h;
  h.params = {-40.0f, 0.5f};
  h.paramsAt[kBar - 640] = {0.0f, 0.55f};
  e::DrumSeqStage st(p, map, im);
  const std::vector<Ev> out = h.run(st, {{0, gateOn(1)}}, {}, 2 * kBar, 64);
  const std::vector<Hit> got = hits(out);
  CHECK(st.liveRebuilds() == 1);
  CHECK(kicksNear(got, kBar) == 1);
  CHECK(std::any_of(got.begin(), got.end(), [&](const Hit& x) { return x.key == kick && x.t == kBar - 1920; }));
  checkPaired(out);
  CHECK(h.rtViolations == 0);
}

TEST_CASE("drum seq (DF.1): a control that keeps moving rebuilds at most every kDrumSeqLiveMs; its last value is built; RtScope") {
  e::DrumSeqParams p = plain();
  using M = e::DrumSeqStage::Mapping;
  const std::vector<M> map = {{e::drumLevelParam(e::DrumRole::Hat), 0, 2.0f, 0.0f}};  // the Hat's Level (0 … 2)
  const auto im = imageOf();
  const int hat = im->kit.key[static_cast<size_t>(e::DrumRole::Hat)];
  Harness h;
  h.params = {0.5f};
  // a ramp every block (64 samples) over [kBar / 4, kBar / 2), then still at 0.25 (Level 0.5)
  for (int64_t t = kBar / 4; t < kBar / 2; t += 64) h.paramsAt[t] = {0.5f - 0.25f * static_cast<float>(t - kBar / 4) / static_cast<float>(kBar / 4)};
  h.paramsAt[kBar / 2] = {0.25f};
  e::DrumSeqStage st(p, map, im);
  const std::vector<Ev> out = h.run(st, {{0, gateOn(1)}}, {}, kBar, 64);
  CHECK(h.rtViolations == 0);
  const int64_t window = static_cast<int64_t>(e::kDrumSeqLiveMs * kSr / 1000.0);
  const auto blocks = static_cast<uint64_t>((kBar / 4) / 64);
  CHECK(st.liveRebuilds() >= 5);
  CHECK(st.liveRebuilds() <= static_cast<uint64_t>((kBar / 4) / window) + 2);
  CHECK(st.liveRebuilds() < blocks / 4);
  // after the ramp (and one window) the hats play at Level 0.5 exactly: the kernel's velocity × 0.5
  e::DrumCarry carry;
  const std::vector<Hit> k0 = kernelBar(straightBar(h.tempo, 0), {}, 4, p, im->kit, 0, carry, 0, kGrace);
  std::vector<Hit> want, got;
  for (const Hit& x : within(k0, kBar / 2 + window, kBar - 6000))
    if (x.key == hat) want.push_back({x.t, x.key, std::clamp(x.vel * 0.5f, 0.0f, 1.0f)});
  for (const Hit& x : within(hits(out), kBar / 2 + window, kBar - 6000))
    if (x.key == hat) got.push_back(x);
  REQUIRE_FALSE(want.empty());
  CHECK(got == want);
  checkPaired(out);
}

TEST_CASE("drum seq (DF.1): the free clock rebuilds too (transport stopped)") {
  const e::DrumSeqParams p = plain();
  using M = e::DrumSeqStage::Mapping;
  const std::vector<M> map = {{e::DrumSeqParamId::Density, 0, 2.0f, 0.0f}};
  Transport stopped;
  stopped.playing = false;
  auto runWith = [&](std::map<int64_t, std::vector<float>> at, uint64_t* live) {
    Harness h;
    h.params = {0.5f};
    h.paramsAt = std::move(at);
    e::DrumSeqStage st(p, map, imageOf());
    const std::vector<Hit> r = hits(h.run(st, {{0, gateOn(1)}}, stopped, kBar, 64));
    CHECK(h.rtViolations == 0);
    if (live != nullptr) *live = st.liveRebuilds();
    return r;
  };
  uint64_t live = 0;
  const std::vector<Hit> before = runWith({}, nullptr);
  const std::vector<Hit> after = runWith({{0, {0.95f}}}, nullptr);
  const std::vector<Hit> got = runWith({{kBar / 2, {0.95f}}}, &live);
  CHECK(live == 1);
  CHECK(within(got, 0, kBar / 2) == within(before, 0, kBar / 2));
  CHECK(within(got, kBar / 2, kBar - 6000) == within(after, kBar / 2, kBar - 6000));
  CHECK(within(after, kBar / 2, kBar - 6000) != within(before, kBar / 2, kBar - 6000));
}

TEST_CASE("drum seq (DF.1, ticket 12-14_23-48-34): sub-beats 2 → 7 change the running bar at once") {
  const e::DrumSeqParams p = plain();
  auto sectioned = [](int32_t sub) {
    auto im = imageOf();
    e::DrumSeqSection s;
    s.start = 0;
    s.end = 64 * kBarTicks;
    s.period = kBarTicks;
    s.beats = 4;
    s.sub = sub;
    s.n = 4 * sub;
    for (int32_t k = 0; k < s.n; ++k) s.src[static_cast<size_t>(k)] = k * kBarTicks / s.n;
    im->sections.push_back(s);
    return im;
  };
  auto alone = [&](int32_t sub) {
    e::DrumSeqStage st(p, {}, sectioned(sub));
    Harness h;
    return hits(h.run(st, {{0, gateOn(1)}}, {}, 2 * kBar, 64));
  };
  const std::vector<Hit> two = alone(2), seven = alone(7);
  CHECK(within(two, 0, kBar) != within(seven, 0, kBar));  // the generator reads the sub-beats
  // 2 sub-beats, then the image with 7 arrives mid-bar: the rest of the bar is the 7's
  auto box = std::make_shared<e::DrumSeqMailbox>();
  e::DrumSeqStage st(p, {}, sectioned(2), box);
  Harness h;
  SampleTime pos = 0;
  std::vector<Ev> out = h.run(st, {{0, gateOn(1)}}, {}, kBar / 2, 64, 0, &pos);
  box->post(std::make_unique<e::DrumSeqImage>(*sectioned(7)));
  const std::vector<Ev> rest = h.run(st, {}, {}, 2 * kBar, 64, kBar / 2, &pos);
  out.insert(out.end(), rest.begin(), rest.end());
  const std::vector<Hit> got = hits(out);
  CHECK(st.liveRebuilds() == 1);
  CHECK(within(got, 0, kBar / 2) == within(two, 0, kBar / 2));
  CHECK(within(got, kBar / 2, 2 * kBar) == within(seven, kBar / 2, 2 * kBar));
  checkPaired(out);
  CHECK(h.rtViolations == 0);
}

TEST_SUITE_END();
