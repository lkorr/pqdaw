// ZW.8: where the waveform of the sample view comes from (src/audio_clip/warped_wave.h): the passes a clip plays over its content, and
// the pieces of the clip's render, of the render before (stretched to the markers as they are now) and of the sample.

#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <vector>

#include "../../src/views/src/audio_clip/warped_wave.h"
#include "pq/core/time.h"
#include "pq/document/model.h"
#include "pq/views/waveforms.h"

using namespace pq;
using namespace pq::views;
using namespace pq::views::audio_clip;

namespace {

constexpr Ticks P = kPpq;
constexpr double kBeat = 24000.0;  // frames of a beat: 120 BPM at 48 kHz, the sample's rate and the renders'
constexpr double at(double beats) { return beats * static_cast<double>(P); }

const TempoMap& tempo() {
  static const TempoMap m = [] {
    auto r = TempoMap::create(std::vector<TempoPoint>{{0, 120.0}});
    REQUIRE(r.ok());
    return std::move(*r);
  }();
  return m;
}

// Eight beats at bar 2; unwarped, content beat b is source frame b * kBeat.
doc::AudioClip clip() {
  doc::AudioClip c;
  c.id = doc::ClipId{7};
  c.start = 4 * P;
  c.length = 8 * P;
  c.warp = doc::AudioWarp::Beats;
  c.sourceBpm = 120.0;
  return c;
}
RenderedWave rendered(const doc::AudioClip& c) {
  RenderedWave w;
  w.clip = std::make_shared<const doc::AudioClip>(c);
  return w;
}
std::vector<WavePiece> pieces(const doc::AudioClip& c, const WaveSources& src, double from, double to) {
  std::vector<WavePiece> out;
  const PlayedPasses p = playedPasses(c);
  wavePieces(c, 48000.0, tempo(), p.view(), src, at(from), at(to), 0.0, out);
  // In order, without a gap.
  REQUIRE_FALSE(out.empty());
  CHECK(out.front().c0 == doctest::Approx(at(from)));
  CHECK(out.back().c1 == doctest::Approx(at(to)));
  for (size_t i = 1; i < out.size(); ++i) CHECK(out[i].c0 == doctest::Approx(out[i - 1].c1));
  return out;
}
// Piece i: beats a … b show beats fa … fb of `from`.
void is(const std::vector<WavePiece>& v, size_t i, WaveFrom from, double a, double b, double fa, double fb) {
  CAPTURE(i);
  REQUIRE(i < v.size());
  CHECK(v[i].from == from);
  CHECK(v[i].c0 / at(1) == doctest::Approx(a));
  CHECK(v[i].c1 / at(1) == doctest::Approx(b));
  CHECK(std::abs(v[i].f0 / kBeat - fa) < 1e-4);
  CHECK(std::abs(v[i].f1 / kBeat - fb) < 1e-4);
}

}  // namespace

TEST_CASE("warped wave (ZW.8): the passes: each place where it is played first, in the order of the content") {
  doc::AudioClip c = clip();
  c.contentStart = P;
  PlayedPasses p = playedPasses(c);
  REQUIRE(p.count == 1);
  CHECK(p.pass[0].c0 == at(1));
  CHECK(p.pass[0].c1 == at(9));
  CHECK(p.pass[0].songAt(at(3)) == at(6));
  CHECK(p.pass[0].contentAt(at(6)) == at(3));
  c.loop = {true, 0, 4 * P};  // from beat 1 to the brace's end, then round: beat 0 comes three beats in
  p = playedPasses(c);
  REQUIRE(p.count == 2);
  CHECK(p.pass[0].c0 == 0.0);
  CHECK(p.pass[0].c1 == at(1));
  CHECK(p.pass[0].songAt(0.0) == at(7));
  CHECK(p.pass[1].c0 == at(1));
  CHECK(p.pass[1].c1 == at(4));
  CHECK(p.pass[1].songAt(at(1)) == at(4));
  c.length = 3 * P + P / 2;  // half a beat of the next round
  p = playedPasses(c);
  REQUIRE(p.count == 2);
  CHECK(p.pass[0].c1 == at(0.5));
  c.length = 2 * P;  // not as far as the brace's end
  p = playedPasses(c);
  REQUIRE(p.count == 1);
  CHECK(p.pass[0].c1 == at(3));
  c = clip();
  c.reverse = true;
  p = playedPasses(c);
  REQUIRE(p.count == 1);
  CHECK(p.pass[0].songAt(0.0) == at(12));
  CHECK(p.pass[0].songAt(at(8)) == at(4));
}

TEST_CASE("warped wave (ZW.8): what plays from the render, the rest from the sample; without a render all of it, from marker to marker") {
  doc::AudioClip c = clip();
  const RenderedWave now = rendered(c);
  WaveSources src;
  std::vector<WavePiece> v = pieces(c, src, -1.0, 10.0);
  REQUIRE(v.size() == 1);
  is(v, 0, WaveFrom::File, -1.0, 10.0, -1.0, 10.0);
  src.now = &now;
  v = pieces(c, src, -1.0, 10.0);
  REQUIRE(v.size() == 3);
  is(v, 0, WaveFrom::File, -1.0, 0.0, -1.0, 0.0);
  is(v, 1, WaveFrom::Now, 0.0, 8.0, 0.0, 8.0);
  is(v, 2, WaveFrom::File, 8.0, 10.0, 8.0, 10.0);
  v = pieces(c, src, 2.0, 3.0);  // zoomed in: only what is in view
  REQUIRE(v.size() == 1);
  is(v, 0, WaveFrom::Now, 2.0, 3.0, 2.0, 3.0);
  c.reverse = true;
  v = pieces(c, src, 0.0, 8.0);
  REQUIRE(v.size() == 1);
  is(v, 0, WaveFrom::Now, 0.0, 8.0, 8.0, 0.0);
  c = clip();
  c.contentStart = P;
  c.loop = {true, 0, 4 * P};
  v = pieces(c, src, 0.0, 5.0);
  REQUIRE(v.size() == 3);
  is(v, 0, WaveFrom::Now, 0.0, 1.0, 3.0, 4.0);
  is(v, 1, WaveFrom::Now, 1.0, 4.0, 0.0, 3.0);
  is(v, 2, WaveFrom::File, 4.0, 5.0, 4.0, 5.0);
  c = clip();
  c.markers = {{0.0, 0}, {4 * kBeat, 5 * P}, {8 * kBeat, 8 * P}};
  v = pieces(c, WaveSources{}, 0.0, 8.0);
  REQUIRE(v.size() == 2);
  is(v, 0, WaveFrom::File, 0.0, 5.0, 0.0, 4.0);
  is(v, 1, WaveFrom::File, 5.0, 8.0, 4.0, 8.0);
}

TEST_CASE("warped wave (ZW.8): while a render is on its way the one before is stretched to the markers as they are now; its parts come over it") {
  doc::AudioClip was = clip();
  was.markers = {{0.0, 0}, {4 * kBeat, 4 * P}, {8 * kBeat, 8 * P}};
  const RenderedWave last = rendered(was);
  doc::AudioClip c = was;
  c.markers[1].content = 5 * P;  // a marker dragged a beat on
  WaveSources src;
  src.last = &last;
  std::vector<WavePiece> v = pieces(c, src, 0.0, 9.0);
  REQUIRE(v.size() == 3);
  is(v, 0, WaveFrom::Last, 0.0, 5.0, 0.0, 4.0);
  is(v, 1, WaveFrom::Last, 5.0, 8.0, 4.0, 8.0);
  is(v, 2, WaveFrom::File, 8.0, 9.0, 8.0, 8.0 + 4.0 / 3.0);
  PartialWave parts;
  parts.wave = rendered(c);
  parts.done = {{static_cast<int64_t>(2 * kBeat), static_cast<int64_t>(3 * kBeat)}, {static_cast<int64_t>(6 * kBeat), static_cast<int64_t>(8 * kBeat)}};
  src.parts = &parts;
  v = pieces(c, src, 0.0, 8.0);
  REQUIRE(v.size() == 5);
  is(v, 0, WaveFrom::Last, 0.0, 2.0, 0.0, 1.6);
  is(v, 1, WaveFrom::Now, 2.0, 3.0, 2.0, 3.0);
  is(v, 2, WaveFrom::Last, 3.0, 5.0, 2.4, 4.0);
  is(v, 3, WaveFrom::Last, 5.0, 6.0, 4.0, 4.0 + 4.0 / 3.0);
  is(v, 4, WaveFrom::Now, 6.0, 8.0, 6.0, 8.0);
  // The start marker moved, or the clip: what it held is where that is now; what it did not hold is the sample's.
  c = was;
  c.start += P;
  c.contentStart = 2 * P;
  src.parts = nullptr;
  v = pieces(c, src, 2.0, 10.0);
  REQUIRE(v.size() == 2);
  is(v, 0, WaveFrom::Last, 2.0, 8.0, 2.0, 8.0);
  is(v, 1, WaveFrom::File, 8.0, 10.0, 8.0, 10.0);
}
