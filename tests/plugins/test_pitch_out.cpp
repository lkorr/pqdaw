// VP.5: the pitch-out translator (pq/plugins/pitch_out.h) on its own: the MPE zone setup, bends before note-ons, 20
// overlapping notes on 15 members (the oldest stolen, no stuck note), Tuning's expressions after the note-on, Raw's keys,
// moving notes as points every 32 frames from the ramp formula (static notes send nothing after their note-on), pressure /
// timbre forwarded, a mode change ending the held notes, the table running full, and every block under RtScope.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <vector>

#include "pq/core/alloc_trap.h"
#include "pq/core/rt_scope.h"
#include "pq/engine/note_events.h"
#include "pq/plugins/pitch_out.h"
#include "pq/tuning/mpe.h"

namespace {

namespace eng = pq::engine;
using pq::plugins::NoteExpr;
using pq::plugins::PitchOut;
using pq::plugins::PitchOutMode;
using pq::plugins::PluginEvent;
using K = PluginEvent::Kind;

constexpr uint32_t kBlock = 256;
constexpr uint32_t kCap = 1024;

double keyHz(double key) { return 440.0 * std::exp2((key - 69.0) / 12.0); }
float edo31(int deg) { return float(261.6255653005986 * std::exp2(deg / 31.0)); }

struct Run {
  PitchOut po;
  std::vector<PluginEvent> out;  // every block's events, offsets made absolute (block · kBlock + offset)
  uint32_t blocks = 0;
  // One block of `events` in `mode`, under RtScope (no allocation allowed).
  std::vector<PluginEvent> block(PitchOutMode mode, std::vector<eng::NoteEvent> events, uint32_t frames = kBlock,
                                 uint32_t cap = kCap) {
    std::vector<PluginEvent> buf(cap);
    eng::EventList list{events.data(), uint32_t(events.size())};
    uint32_t n = 0;
    pq::alloc_trap::ExpectViolations expect;
    {
      pq::RtScope rt;
      n = po.run(mode, &list, frames, buf.data(), 0, cap);
    }
    CHECK(expect.count() == 0);
    buf.resize(n);
    for (PluginEvent e : buf) {
      e.offset += blocks * kBlock;
      out.push_back(e);
    }
    ++blocks;
    return buf;
  }
};

std::vector<PluginEvent> only(const std::vector<PluginEvent>& v, K k) {
  std::vector<PluginEvent> r;
  for (const PluginEvent& e : v)
    if (e.kind == k) r.push_back(e);
  return r;
}

}  // namespace

TEST_CASE("VP.5 pitch out, MPE: the zone setup, each note on a member with its bend before its note-on (<= 0.293 c)") {
  Run r;
  const auto b = r.block(PitchOutMode::Mpe, {eng::noteOn(5, 1, edo31(10), 0.8f), eng::noteOn(5, 2, edo31(18), 0.6f)});
  // MCM on channel 1: 101 0, 100 6, 6 15; RPN 0 on each member: 101 0, 100 0, 6 48, 38 0.
  REQUIRE(b.size() >= 63);
  CHECK(b[0].kind == K::Cc);
  CHECK(b[0].channel == 0);
  CHECK(b[2].key == 6);
  CHECK(std::lround(b[2].value * 127) == 15);
  for (int16_t ch = 1; ch <= 15; ++ch) {
    const PluginEvent& d = b[3 + 4 * (ch - 1) + 2];
    CHECK(d.channel == ch);
    CHECK(d.key == 6);
    CHECK(std::lround(d.value * 127) == 48);
  }
  std::map<int, double> bend;
  int ons = 0;
  for (size_t i = 63; i < b.size(); ++i) {
    const PluginEvent& e = b[i];
    CHECK(e.offset == 5);
    if (e.kind == K::ChannelBend) bend[e.channel] = e.value;
    if (e.kind == K::NoteOn) {
      ++ons;
      REQUIRE(bend.count(e.channel) == 1);  // the bend came first
      const double hz = keyHz(e.key + bend[e.channel] * 48.0);
      const double want = e.noteId == 1 ? edo31(10) : edo31(18);
      CHECK(std::fabs(1200.0 * std::log2(hz / want)) <= 0.2931);
      CHECK(std::abs(e.key - (69 + 12 * std::log2(want / 440.0))) <= 0.5);
    }
  }
  CHECK(ons == 2);
  CHECK(only(b, K::NoteOn)[0].channel != only(b, K::NoteOn)[1].channel);
  // The next block: two static notes send nothing (no setup again, no points).
  CHECK(r.block(PitchOutMode::Mpe, {}).empty());
  CHECK(r.po.moving() == 0);
}

TEST_CASE("VP.5 pitch out, MPE: 20 overlapping notes take 15 channels, the oldest stolen, no stuck notes") {
  Run r;
  std::vector<eng::NoteEvent> ons;
  for (uint32_t i = 0; i < 20; ++i) ons.push_back(eng::noteOn(i * 10, 100 + i, edo31(int(i) * 3), 0.7f));
  (void)r.block(PitchOutMode::Mpe, ons);
  std::vector<eng::NoteEvent> offs;
  for (uint32_t i = 0; i < 20; ++i) offs.push_back(eng::noteOff(i, 100 + i));
  (void)r.block(PitchOutMode::Mpe, offs);
  CHECK(r.po.held() == 0);
  CHECK(r.po.stolen() == 5);
  // Per (channel, key) the ons and offs balance at every point: never two notes on one member at once, none left on.
  std::map<std::pair<int, int>, int> sounding;
  std::set<int> channels;
  std::vector<int> stolenOrder;
  std::map<int, int> channelNote;  // channel → noteId sounding
  for (const PluginEvent& e : r.out) {
    if (e.kind == K::NoteOn) {
      CHECK(e.channel >= 1);
      CHECK(e.channel <= 15);
      CHECK(channelNote.count(e.channel) == 0);  // its member was free (or freed by the steal just before)
      channelNote[e.channel] = e.noteId;
      channels.insert(e.channel);
      ++sounding[{e.channel, e.key}];
    } else if (e.kind == K::NoteOff) {
      CHECK(--sounding[{e.channel, e.key}] >= 0);
      if (e.offset < kBlock) stolenOrder.push_back(e.noteId);
      channelNote.erase(e.channel);
    }
  }
  CHECK(channels.size() == 15);
  for (const auto& [k, n] : sounding) CHECK(n == 0);
  CHECK(stolenOrder == std::vector<int>{100, 101, 102, 103, 104});  // the oldest first
}

TEST_CASE("VP.5 pitch out, Tuning: the nearest key, the exact retune as a tuning expression after the note-on") {
  Run r;
  const float hz = edo31(5);
  const auto b = r.block(PitchOutMode::Tuning, {eng::noteOn(7, 3, hz, 0.5f), eng::noteOn(9, 4, edo31(6), 0.5f)});
  REQUIRE(b.size() == 4);
  CHECK(b[0].kind == K::NoteOn);
  CHECK(b[1].kind == K::NoteExpression);
  CHECK(b[1].expr == NoteExpr::Tuning);
  CHECK(b[1].noteId == b[0].noteId);
  CHECK(b[1].offset == 7);
  CHECK(std::fabs(1200.0 * std::log2(keyHz(b[0].key + b[1].value) / double(hz))) < 1e-6);
  // Degrees 5 and 6 of 31-EDO are both nearest key 62: the second takes the next channel.
  CHECK(b[0].key == b[2].key);
  CHECK(b[0].channel != b[2].channel);
}

TEST_CASE("VP.5 pitch out, Raw: the note's own key, nothing else") {
  Run r;
  eng::NoteEvent on = eng::noteOn(0, 1, edo31(31), 1.0f);
  on.key = 91;  // an Hz clip's midiKeyOf (60 + the absolute degree) or a MIDI clip's own key
  eng::NoteEvent bare = eng::noteOn(0, 2, 440.0f, 1.0f);  // no key: the nearest
  const auto b = r.block(PitchOutMode::Raw, {on, bare, eng::notePitch(10, 1, 300.0f, 100),
                                             eng::noteExpression(eng::NoteEventKind::Pressure, 10, 1, 0.7f)});
  REQUIRE(b.size() == 2);
  CHECK(b[0].key == 91);
  CHECK(b[1].key == 69);
  CHECK(r.po.moving() == 0);
  CHECK(r.block(PitchOutMode::Raw, {}).empty());
}

TEST_CASE("VP.5 pitch out: a moving note sends points every 32 frames from the ramp formula; static ones nothing") {
  for (PitchOutMode m : {PitchOutMode::Mpe, PitchOutMode::Tuning}) {
    CAPTURE(int(m));
    Run r;
    const float from = 440.0f, to = 440.0f * std::exp2(150.0f / 1200.0f);
    (void)r.block(m, {eng::noteOn(0, 1, from, 1.0f), eng::noteOn(0, 2, 330.0f, 1.0f)});
    r.out.clear();
    // A 600-frame S-curve glide from frame 40 of block 1 (absolute 296) over 150 c.
    (void)r.block(m, {eng::notePitch(40, 1, to, 600, eng::RampShape::SCurve)});
    for (int k = 0; k < 4; ++k) (void)r.block(m, {});
    const int64_t start = kBlock + 40;
    int points = 0;
    for (const PluginEvent& e : r.out) {
      const bool pitch = e.kind == K::ChannelBend || (e.kind == K::NoteExpression && e.expr == NoteExpr::Tuning);
      REQUIRE(pitch);  // nothing for note 2 (static), nothing else for note 1
      CHECK(e.offset % 32 == 0);
      const int64_t t = int64_t(e.offset);
      CHECK(t > start);
      const double u = std::min(1.0, double(t - start) / 600.0);
      const double cents = 150.0 * eng::rampShapeAt(eng::RampShape::SCurve, 0, u);
      const double semis = m == PitchOutMode::Mpe ? e.value * 48.0 : e.value;
      // (the glide's target is a float32 Hz: ~1e-4 c off the exact 150 c)
      CHECK(std::fabs(semis * 100.0 - cents) <= (m == PitchOutMode::Mpe ? 0.2931 : 1e-3));
      ++points;
    }
    // Points at 320, 352, … up to the first stride frame at or past the end (896): the target there exactly.
    CHECK(points == (896 - 320) / 32 + 1);
    CHECK(r.po.moving() == 0);
    r.out.clear();
    (void)r.block(m, {});
    CHECK(r.out.empty());
  }
}

TEST_CASE("VP.5 pitch out: pressure and timbre forwarded (MPE: channel pressure and CC 74; Tuning: expressions)") {
  {
    Run r;
    // Start values at the note-on's frame go out BEFORE it (on the member channel).
    const auto b = r.block(PitchOutMode::Mpe, {eng::noteOn(3, 1, 440.0f, 1.0f),
                                               eng::noteExpression(eng::NoteEventKind::Pressure, 3, 1, 0.25f),
                                               eng::noteExpression(eng::NoteEventKind::Timbre, 3, 1, 0.75f),
                                               eng::noteExpression(eng::NoteEventKind::Pressure, 100, 1, 1.0f)});
    std::vector<PluginEvent> tail(b.begin() + 63, b.end());
    REQUIRE(tail.size() == 5);
    CHECK(tail[0].kind == K::ChannelBend);
    CHECK(tail[1].kind == K::Cc);
    CHECK(tail[1].key == 74);
    CHECK(std::lround(tail[1].value * 127) == 95);
    CHECK(tail[2].kind == K::ChannelPressure);
    CHECK(std::lround(tail[2].value * 127) == 32);
    CHECK(tail[3].kind == K::NoteOn);
    CHECK(tail[4].kind == K::ChannelPressure);
    CHECK(tail[4].offset == 100);
    CHECK(tail[4].value == 1.0);
    for (const PluginEvent& e : tail) CHECK(e.channel == tail[3].channel);
  }
  {
    Run r;
    const auto b = r.block(PitchOutMode::Tuning, {eng::noteOn(3, 1, 440.0f, 1.0f),
                                                  eng::noteExpression(eng::NoteEventKind::Timbre, 50, 1, 0.9f, 64),
                                                  eng::noteGain(60, 1, 0.5f)});
    // note-on (exactly on key 69: no tuning expression), the volume step at 60, the brightness ramp's points at 64, 96
    // and its target at 128 (the first stride frame past its end, 114).
    REQUIRE(b.size() == 5);
    CHECK(b[0].kind == K::NoteOn);
    CHECK(b[1].expr == NoteExpr::Volume);
    CHECK(b[1].value == doctest::Approx(0.5));
    CHECK(b[2].expr == NoteExpr::Brightness);
    CHECK(b[2].offset == 64);
    CHECK(b[2].value == doctest::Approx(0.5 + 0.4 * 14.0 / 64.0));
    CHECK(b[3].offset == 96);
    CHECK(b[4].offset == 128);
    CHECK(b[4].value == doctest::Approx(0.9));
    CHECK(r.po.moving() == 0);
  }
}

TEST_CASE("VP.5 pitch out: a mode change ends the held notes first; a full table keeps note-offs") {
  Run r;
  (void)r.block(PitchOutMode::Tuning, {eng::noteOn(0, 1, 300.0f, 1.0f), eng::noteOn(0, 2, 400.0f, 1.0f)});
  const auto b = r.block(PitchOutMode::Mpe, {});
  REQUIRE(b.size() >= 2);
  CHECK(b[0].kind == K::NoteOff);
  CHECK(b[1].kind == K::NoteOff);
  CHECK(b[2].kind == K::Cc);  // then the zone setup
  CHECK(r.po.held() == 0);
  // A table with room for 40 events: the notes beyond it are dropped whole, their offs find nothing; offs of held ones
  // always fit.
  Run s;
  std::vector<eng::NoteEvent> ons;
  for (uint32_t i = 0; i < 30; ++i) ons.push_back(eng::noteOn(i, i + 1, 200.0f + 10.0f * float(i), 1.0f));
  (void)s.block(PitchOutMode::Tuning, ons, kBlock, 40);
  CHECK(s.po.dropped() > 0);
  const uint32_t held = s.po.held();
  CHECK(held > 0);
  std::vector<eng::NoteEvent> offs;
  for (uint32_t i = 0; i < 30; ++i) offs.push_back(eng::noteOff(0, i + 1));
  const auto o = s.block(PitchOutMode::Tuning, offs, kBlock, 40);
  CHECK(only(o, K::NoteOff).size() == held);
  CHECK(s.po.held() == 0);
}

TEST_CASE("VP.5 tuning::MpeChannels: round-robin from after the last taken, the oldest stolen") {
  pq::tuning::MpeChannels m;
  for (uint8_t i = 0; i < 15; ++i) CHECK(m.take(i).member == i);
  m.release(3);
  m.release(9);
  CHECK(m.take(15).member == 3);  // from after member 14: 0 … 2 busy, 3 free
  CHECK(m.take(16).member == 9);
  const auto t = m.take(17);  // all busy: member 0 started first (order 0)
  CHECK(t.stole);
  CHECK(t.member == 0);
  CHECK(pq::tuning::mpeBend(0.0) == 8192);
  CHECK(pq::tuning::mpeBend(48.0) == 16383);
  CHECK(pq::tuning::mpeBend(-48.0) == 0);
  CHECK(pq::tuning::mpeBendSemitones(pq::tuning::mpeBend(1.234)) == doctest::Approx(1.234).epsilon(0.003));
}

TEST_CASE("VP.11 pitch out, MtsEsp: the nearest key of the channel's table, its channel, no bend; off-table notes counted") {
  // Table 0: 31-EDO from key 60 (degree k - 60), key 61 unmapped; table 3: 12-TET (a track in another tuning).
  pq::engine::MtsOutput out;
  double edo[128], tet[128];
  uint64_t mapped[2] = {~0ull, ~0ull};
  uint64_t mapped0[2] = {~(1ull << 61), ~0ull};
  for (int k = 0; k < 128; ++k) {
    edo[k] = edo31(k - 60);
    tet[k] = keyHz(k);
  }
  edo[61] = edo[60];  // (an unmapped key carries its lower neighbour's Hz)
  out.write(0, true, edo, mapped0);
  out.write(3, true, tet, mapped);
  Run r;
  r.po.setMts(&out, 0);
  const auto b = r.block(PitchOutMode::MtsEsp,
                         {eng::noteOn(0, 1, edo31(10), 0.8f),                       // on the table: key 70
                          eng::noteOn(0, 2, float(edo31(1) * std::exp2(0.4 / 1200.0)), 0.8f),  // degree 1 (key 61, unmapped) + 0.4 c
                          eng::noteOn(0, 3, float(edo31(20) * std::exp2(15.0 / 1200.0)), 0.8f),  // 15 c off: counted
                          eng::notePitch(10, 1, 500.0f, 100),                        // no bends in MtsEsp
                          eng::noteExpression(eng::NoteEventKind::Pressure, 10, 1, 0.7f)});
  REQUIRE(b.size() == 3);
  for (const PluginEvent& e : b) {
    CHECK(e.kind == K::NoteOn);
    CHECK(e.channel == 0);
  }
  CHECK(b[0].key == 70);
  CHECK(b[1].key == 62);  // key 61 is unmapped: key 62 (38.3 c above) is nearer than key 60 (39.1 c below)
  CHECK(b[2].key == 80);
  CHECK(r.po.offTable() == 2);  // note 2 sits 38.3 c below key 62, note 3 15 c above key 80
  // Channel 3's table: a 12-TET track's plugin plays plain 12-TET keys on MIDI channel 4 (index 3).
  r.po.setMts(&out, 3);
  const auto c = r.block(PitchOutMode::MtsEsp, {eng::noteOn(0, 4, 440.0f, 1.0f), eng::noteOff(5, 1)});
  REQUIRE(c.size() == 2);
  CHECK(c[0].kind == K::NoteOn);
  CHECK(c[0].key == 69);
  CHECK(c[0].channel == 3);
  CHECK(c[1].kind == K::NoteOff);
  CHECK(c[1].key == 70);
  CHECK(c[1].channel == 0);  // a note ends where it began
  CHECK(r.po.offTable() == 2);
  // No table: the nearest 12-TET key.
  pq::engine::MtsOutput none;
  r.po.setMts(&none, 0);
  const auto d = r.block(PitchOutMode::MtsEsp, {eng::noteOn(0, 5, 446.0f, 1.0f)});
  REQUIRE(d.size() == 1);
  CHECK(d[0].key == 69);
  CHECK(pq::plugins::nearestTableKey(out, 0, edo31(-5)) == 55);
  CHECK(pq::plugins::nearestTableKey(none, 0, 440.0) == -1);
}
