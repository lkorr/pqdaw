// DR.3: the Drum Sequencer note stage (pq/engine/drum_seq.h).
//   - a held note plays the kernel's bars (drumBar on the played figure, bar after bar of the phrase) at the steps'
//     played samples, on the kit's pad keys; every note-on gets its note-off;
//   - the gate: on / off mid-bar, the phrase counted from the gate's bar, a press just before a line / after a step,
//     the velocity scales Density;
//   - a param change lands at the next bar; the groove (the region warp) moves the played times, the events stay on
//     the figure's steps; the cycle rule (tiled periods, a period of k bars, straight 16ths);
//   - no kit: silence; a role without a pad is dropped; Toms high → low;
//   - the free clock; a locate restarts the phrase; the same events at any block size; no allocation (RtScope);
//   - the handover: flush ends the notes and hands the gate on, adopt continues.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <set>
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
};

struct Harness {
  pq::TempoMap tempo;
  pq::TimeSigMap sigs;
  pq::TimeWarp warp;
  std::vector<float> params;
  std::map<int64_t, std::vector<float>> paramsAt;  // from that engine time on (block starts)
  uint64_t rtViolations = 0;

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
      for (uint32_t f = 0; f < frames; ++f) {
        const int64_t t = T + f;
        const bool play = tr.playing && t < tr.stop;
        for (const auto& l : tr.locates)
          if (l.first == t) pos = l.second;
        if (!segs.empty() && segs.back().song == play && (!play || segs.back().pos + segs.back().len == pos)) ++segs.back().len;
        else segs.push_back({f, 1, play, play ? pos : 0});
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
      b.clock.warp = warp;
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
  e::DrumFrame frame;
  frame.beats = beats;
  frame.groups = e::drumGroupsOf(p.groups, beats);
  frame.barMs = (t1 - t0) / kSr * 1000.0;
  e::DrumParams dp = p.pattern;
  dp.density = std::clamp(dp.density * (gateVel / e::kDrumGateFullVelocity), 0.0f, 2.0f);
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
  // a second, harder note pressed in bar 0 sets bar 1
  e::DrumSeqStage two(p, {}, im);
  const std::vector<Hit> got = hits(h.run(two, {{0, gateOn(1, 0.35f)}, {kBar / 2, gateOn(2, 1.0f)}, {kBar / 2 + 100, gateOff(1)}}, {},
                                          2 * kBar - 6000, 64));
  CHECK(within(got, 0, kBar - 6000) == lo);
  e::DrumCarry c2;
  (void)kernelBar(straightBar(h.tempo, 0), {}, 4, p, im->kit, 0, c2, 0, kGrace, 0.35f);
  CHECK(within(got, kBar, 2 * kBar - 6000) == within(kernelBar(straightBar(h.tempo, 1), {}, 4, p, im->kit, 1, c2, 0, 0, 1.0f), kBar, 2 * kBar - 6000));
}

TEST_CASE("drum seq (DR.3): a param change (a mapped slot) lands at the next bar") {
  const e::DrumSeqParams p = plain();
  const auto im = imageOf();
  using M = e::DrumSeqStage::Mapping;
  // Density from slot 0 as a knob position (0 … 2), Feel from slot 1, Groups from slot 2
  const std::vector<M> map = {{e::DrumSeqParamId::Density, 0, 2.0f, 0.0f}, {e::DrumSeqParamId::Feel, 1, 6.0f, 0.0f},
                              {e::DrumSeqParamId::Groups, 2, 9.0f, 0.0f}};
  Harness h;
  h.params = {0.5f, 1.0f / 6.0f, 0.0f};
  e::DrumSeqStage base(p, map, im);
  const std::vector<Hit> same = hits(h.run(base, {{0, gateOn(1)}}, {}, 3 * kBar, 64));
  Harness h2;
  h2.params = {0.5f, 1.0f / 6.0f, 0.0f};
  h2.paramsAt[kBar / 2] = {0.9f, 4.0f / 6.0f, 0.0f};  // mid bar 0: Density 1.8, Push
  e::DrumSeqStage moved(p, map, im);
  const std::vector<Hit> got = hits(h2.run(moved, {{0, gateOn(1)}}, {}, 3 * kBar, 64));
  CHECK(within(got, 0, kBar - 6000) == within(same, 0, kBar - 6000));  // bar 0 as it was built
  e::DrumSeqParams q = p;
  q.pattern.density = 1.8f;
  q.pattern.feel = e::DrumFeel::Push;
  e::DrumCarry carry;
  (void)kernelBar(straightBar(h.tempo, 0), {}, 4, p, im->kit, 0, carry, 0, kGrace);
  std::vector<Hit> want = kernelBar(straightBar(h.tempo, 1), {}, 4, q, im->kit, 1, carry, 0, 0);
  const std::vector<Hit> b2 = kernelBar(straightBar(h.tempo, 2), {}, 4, q, im->kit, 2, carry, 0, 0);
  want.insert(want.end(), b2.begin(), b2.end());
  std::sort(want.begin(), want.end());
  CHECK(within(got, kBar, 3 * kBar - 6000) == within(want, kBar, 3 * kBar - 6000));
  CHECK(within(got, kBar, 2 * kBar) != within(same, kBar, 2 * kBar));
  // Groups: a preset that adds up (2+2) is Auto's 4/4; 3+3+2 over 4 beats does not add up: Auto
  e::DrumSeqParams g;
  e::setDrumSeqStageParam(g, e::DrumSeqParamId::Groups, 2.0f);
  CHECK(g.groups == 2);
  CHECK(e::drumGroupsOf(2, 4).count == e::autoDrumGroups(4).count);
  CHECK(e::drumGroupsOf(2, 8).count == 3);
  CHECK(e::drumGroupsOf(3, 7).size[0] == 3);
  e::setDrumSeqStageParam(g, e::DrumSeqParamId::Groups, 99.0f);
  CHECK(g.groups == 9);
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

TEST_CASE("drum seq (DR.3): a new image (kit, figures) through the mailbox plays from the next bar; AllNotesOff passes") {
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
  for (const Hit& x : got) CHECK(x.key == (x.t < kBar - 6000 ? 36 : 40));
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
