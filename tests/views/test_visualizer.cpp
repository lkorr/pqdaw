// VS.2: the Visualizer window (src/views/src/visualizer): which sources it shows and in which colours (pure functions), the
// composing of a column, the picture's upkeep (only what changed), the window through the real pointer and key dispatch
// (legend: hover, click, double-click, Esc; time and frequency zoom and scroll; a click places the start marker and never
// plays; follow; splitter and views), nothing done while it is closed and no frame while it is still; the stereo image
// (the newest columns while playing, the print at the start marker while not, the order of ribbons over each other);
// goldens. The cases "visualizer pictures" and "visualizer stereo pictures" leave visualizer_*.png in the test's working
// directory for a person to look at; "visualizer costs" and "visualizer stereo costs" (perf) print what a frame costs.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../../src/views/src/shell/shell_widgets.h"
#include "../../src/views/src/visualizer/print_compose.h"
#include "../../src/views/src/visualizer/print_pane.h"
#include "../../src/views/src/visualizer/source_colours.h"
#include "../../src/views/src/visualizer/source_set.h"
#include "../../src/views/src/visualizer/stereo_pane.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../ui/golden_check.h"
#include "../ui/thread_cpu.h"
#include "pq/core/denormal_guard.h"
#include "pq/document/commands.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/visualizer.h"
#include "views_test_util.h"
#include "visualizer_fixture.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::centre;
using pq::views::vtest::kBar;
using pq::views::vtest::kBeatsPerBar;
using pq::views::vtest::Stage;
using pq::views::vtest::TestVisualizerPort;

// ---- pure functions ---------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer: which sources are shown (solo state, split, one alone)") {
  Stage s;
  s.song();
  const auto& all = s.port.list;
  auto names = [&](std::vector<const char*> soloed, const SourcePick& pick) {
    std::vector<doc::TrackId> solo;
    for (const char* n : soloed) solo.push_back(s.port.byName(n)->track);
    std::string out;
    for (const uint32_t i : shownSources(all, solo, pick)) out += (out.empty() ? "" : " ") + all[i].name;
    return out;
  };
  SourcePick none;
  CHECK(names({}, none) == "Drums Bass Pad Keys Lead Vocals Texture Reverb");
  s.port.byName("Reverb")->sounds = false;  // a return nothing is sent to
  CHECK(names({}, none) == "Drums Bass Pad Keys Lead Vocals Texture");
  s.port.byName("Reverb")->sounds = true;
  CHECK(names({"Drums"}, none) == "Kick Snare Hats");             // exactly one group: its members
  CHECK(names({"Bass"}, none) == "Bass");                          // a track
  CHECK(names({"Drums", "Bass"}, none) == "Drums Bass");           // several: themselves
  CHECK(names({"Kick", "Bass", "Vocal"}, none) == "Kick Bass Vocal");  // out of their groups too
  CHECK(names({"Drums", "Kick"}, none) == "Kick Snare Hats");      // the Kick is in the group's sound
  CHECK(names({"Drums", "Kick", "Bass"}, none) == "Drums Bass");
  // Split without soloing; the way back.
  SourcePick p;
  const doc::TrackId drums = s.port.byName("Drums")->track, kick = s.port.byName("Kick")->track;
  p.split(drums);
  CHECK(names({}, p) == "Kick Snare Hats");
  p.toggleOnly(kick);
  CHECK(names({}, p) == "Kick Snare Hats");  // (the names stay; only() says what is drawn)
  CHECK(p.only() == kick);
  CHECK(p.back());
  CHECK_FALSE(p.only().valid());
  CHECK(p.splitGroup() == drums);
  CHECK(p.back());
  CHECK_FALSE(p.back());
  // VS.34: a solo inside what is opened is what is shown of it; one that is elsewhere leaves it as it is.
  p.split(drums);
  CHECK(names({"Snare"}, p) == "Snare");
  CHECK(names({"Hats", "Kick"}, p) == "Kick Hats");
  CHECK(names({"Hats", "Bass"}, p) == "Hats");
  CHECK(names({"Bass"}, p) == "Kick Snare Hats");
  CHECK(names({"Drums"}, p) == "Kick Snare Hats");
  CHECK(names({"Drums", "Snare"}, p) == "Kick Snare Hats");
  p.toggleOnly(kick);
  CHECK(names({"Snare"}, p) == "Kick Snare Hats");  // (the Kick alone, whoever is soloed)
  p.toggleOnly(kick);
  SourcePick whole = p;
  whole.inSpiteOfSolo();
  CHECK(names({"Snare"}, whole) == "Kick Snare Hats");
  // Several tracks, one of them a group.
  const auto id = [&](const char* n) { return s.port.byName(n)->track; };
  const SourcePick few = SourcePick::selected(all, {}, std::vector<doc::TrackId>{id("Drums"), id("Bass"), id("Pad")});
  CHECK(names({}, few) == "Drums Bass Pad");
  CHECK(names({"Bass"}, few) == "Bass");
  CHECK(names({"Snare", "Pad"}, few) == "Snare Pad");
  CHECK(names({"Drums"}, few) == "Kick Snare Hats");
  CHECK(names({"Lead"}, few) == "Drums Bass Pad");
  // When the solo changes, the group it is in stays opened, and the one it was in when it ends; no other.
  const auto after = [&](SourcePick q, std::vector<doc::TrackId> was, std::vector<doc::TrackId> now) {
    q.resolo(all, was, now);
    return q;
  };
  CHECK(after(p, {}, {id("Snare")}).splitGroup() == drums);
  CHECK(after(p, {id("Snare")}, {}).splitGroup() == drums);
  CHECK(after(p, {id("Bass")}, {id("Snare")}).splitGroup() == drums);
  CHECK_FALSE(after(p, {id("Snare")}, {id("Bass")}).splitGroup().valid());
  CHECK_FALSE(after(p, {id("Bass")}, {}).splitGroup().valid());
  CHECK_FALSE(after(p, {id("Snare")}, {id("Snare"), id("Bass")}).splitGroup().valid());  // (both are heard)
  p.back();
  // The group is gone: so is its split.
  p.split(drums);
  std::vector<VisualizerSource> left;
  for (const VisualizerSource& v : all)
    if (v.track != drums && v.parent != drums) left.push_back(v);
  p.prune(left);
  CHECK_FALSE(p.splitGroup().valid());
}

namespace {
doc::TrackId trackNo(uint32_t i) { return doc::TrackId{i + 1}; }
std::vector<SourceColours::Source> sourcesOf(uint32_t from, std::initializer_list<uint32_t> rgb) {
  std::vector<SourceColours::Source> out;
  for (const uint32_t c : rgb) out.push_back({trackNo(from + static_cast<uint32_t>(out.size())), c});
  return out;
}
float hueApart(float a, float b) { return std::fabs(std::remainder(a - b, 360.0f)); }
// The nearest two; `light`: what their lightness counts for.
float least(const std::vector<Oklch>& c, float light = 1.0f) {
  float d = 1e9f;
  for (size_t i = 0; i < c.size(); ++i)
    for (size_t j = 0; j < i; ++j) d = std::min(d, distance({light * c[i].L, c[i].C, c[i].h}, {light * c[j].L, c[j].C, c[j].h}));
  return d;
}
}  // namespace

TEST_CASE("visualizer: source colours: there and back, and along the frequencies") {
  for (const uint32_t rgb : {0xEF7B7Bu, 0x4BB416u, 0x8499F0u, 0x102030u, 0xFFFFFFu, 0x000000u, 0xC4C4C4u}) {
    const Rgbf c = rgbOf(oklchOf(rgb));
    CHECK(std::lround(c.r * 255.0f) == static_cast<long>((rgb >> 16) & 255u));
    CHECK(std::lround(c.g * 255.0f) == static_cast<long>((rgb >> 8) & 255u));
    CHECK(std::lround(c.b * 255.0f) == static_cast<long>(rgb & 255u));
  }
  // One colour, a little earlier in hue and deeper at the bottom.
  for (const uint32_t rgb : {0xEF7B7Bu, 0x4BB416u, 0x8499F0u, 0xE0B32Au}) {
    const Oklch c = ownColour(rgb), lo = rampAt(c, 0.0f), hi = rampAt(c, 1.0f);
    CHECK(hueApart(lo.h, hi.h) > 10.0f);
    CHECK(hueApart(lo.h, hi.h) < 30.0f);
    CHECK(hi.L > lo.L);
    CHECK(distance(rampAt(c, 0.5f), c) < 1e-3f);
  }
}

TEST_CASE("visualizer: a source has its track's colour, and moves only a little for another one") {
  // Far enough apart: each has his own, as the arrangement has it (what is too dark or too pale to be seen on black, a little better).
  const std::vector<SourceColours::Source> four = sourcesOf(0, {0xEF7B7B, 0x4BB416, 0x8499F0, 0xE0B32A});
  const std::vector<Oklch> c4 = SourceColours().assign(four);
  for (size_t i = 0; i < 4; ++i) {
    CHECK(c4[i] == ownColour(four[i].rgb));
    CHECK(distance(c4[i], oklchOf(four[i].rgb)) < 0.05f);
  }
  CHECK(ownColour(0x101060).L == doctest::Approx(0.66f));
  CHECK(ownColour(0xFFF0F0).L == doctest::Approx(0.86f));
  // A pale one is pale (and light, however dark its track's is), and another colour than a vivid one of its hue: neither moves.
  const std::vector<Oklch> pale = SourceColours().assign(sourcesOf(0, {0xE0B32A, 0x9A8F7A, 0xC4C4C4}));
  CHECK(pale == std::vector<Oklch>{ownColour(0xE0B32A), ownColour(0x9A8F7A), ownColour(0xC4C4C4)});
  CHECK(pale[1].C < 0.08f);
  for (const uint32_t rgb : {0x9A8F7Au, 0x102030u, 0xFFD8D8u}) CHECK(ownColour(rgb).L > 0.80f);
  // Eight new tracks, in the colours they get. (The gold one, the seventh, was cyan here.) To the red-green blind they are eight, too.
  const std::vector<SourceColours::Source> fresh = sourcesOf(0, {0xEF7B7B, 0x90A815, 0x46A5E8, 0xE68632, 0x16B64C, 0xBB86F0, 0xB39E16, 0x18ADC4});
  const std::vector<SourceColours::Source> usual = sourcesOf(0, {0xEF7B7B, 0xF0A35E, 0x4BB416, 0x8499F0, 0x18ADC4, 0xE0B32A, 0xE86CC4, 0xC4C4C4});
  for (const auto& eight : {fresh, usual}) {
    const std::vector<Oklch> c = SourceColours().assign(eight);
    CHECK(least(c) >= kApart - 1e-4f);
    for (size_t i = 0; i < 8; ++i) {
      CAPTURE(i);
      if (c[i].C > 0.0f) CHECK(hueApart(c[i].h, oklchOf(eight[i].rgb).h) < 10.0f);
      for (size_t j = 0; j < i; ++j) {
        const RedGreenBlind x = redGreenBlind(c[i]), y = redGreenBlind(c[j]);
        CHECK(std::hypot(x.deutan[0] - y.deutan[0], x.deutan[1] - y.deutan[1], x.deutan[2] - y.deutan[2]) > 0.025f);
        CHECK(std::hypot(x.protan[0] - y.protan[0], x.protan[1] - y.protan[1], x.protan[2] - y.protan[2]) > 0.025f);
      }
    }
  }
  // Whatever the colours, and however many: who shares his with nobody who is known longer stays near it.
  std::mt19937 rng(5);
  for (int n = 0; n < 300; ++n) {
    CAPTURE(n);
    std::vector<SourceColours::Source> some;
    for (uint32_t i = 0; i < 2 + rng() % 14; ++i) some.push_back({trackNo(i), static_cast<uint32_t>(rng() & 0xFFFFFFu)});
    SourceColours colours;
    const std::vector<Oklch> c = colours.assign(some);
    std::vector<Oklch> firsts;
    for (size_t i = 0; i < some.size(); ++i) {
      CAPTURE(i);
      const Oklch track = oklchOf(some[i].rgb), own = ownColour(some[i].rgb);
      CHECK(c[i].L >= 0.64f);
      CHECK(c[i].L <= 0.86f);
      if (std::any_of(firsts.begin(), firsts.end(), [&](Oklch f) { return f.C < 0.03f || track.C < 0.03f ? f.C < 0.03f && track.C < 0.03f : hueApart(f.h, track.h) <= 8.0f && std::fabs(f.C - track.C) < kApart; })) continue;
      firsts.push_back(track);
      CHECK(hueApart(c[i].h, own.h) <= kOwnHue + 0.1f);
      CHECK(std::fabs(c[i].L - own.L) <= kOwnLight + 1e-3f);
      CHECK(c[i].C == own.C);
    }
    // … and it is not the order in the list that says whose it is.
    std::vector<size_t> at(some.size());
    for (size_t i = 0; i < at.size(); ++i) at[i] = i;
    std::shuffle(at.begin(), at.end(), rng);
    std::vector<SourceColours::Source> mixed;
    for (const size_t i : at) mixed.push_back(some[i]);
    const std::vector<Oklch> m = colours.assign(mixed);
    for (size_t i = 0; i < at.size(); ++i) CHECK(m[i] == c[at[i]]);
  }
}

TEST_CASE("visualizer: of tracks that share a colour the first keeps it, the others get hues of their own") {
  // As the tracks of a group have it, and light and dark ones of one hue. Hues, not shades: a shade of it would look like a level.
  for (const auto& kit : {sourcesOf(0, {0x46A5E8, 0x46A5E8, 0x46A5E8, 0x46A5E8}), sourcesOf(0, {0xEF7B7B, 0xEF7B7B, 0xEF7B7B, 0xEF7B7B}), sourcesOf(0, {0x4BB416, 0x4BB416, 0x2F7A0C, 0x8FDD66})}) {
    const std::vector<Oklch> c = SourceColours().assign(kit);
    CHECK(c[0] == ownColour(kit[0].rgb));
    CHECK(least(c, 0.0f) >= 0.095f);
  }
  // Nobody loses his colour to one of them.
  const std::vector<SourceColours::Source> blues = sourcesOf(0, {0x46A5E8, 0x46A5E8, 0x46A5E8, 0x46A5E8, 0x16B64C, 0xEF7B7B});
  const std::vector<Oklch> c = SourceColours().assign(blues);
  CHECK(c[4] == ownColour(0x16B64C));
  CHECK(c[5] == ownColour(0xEF7B7B));
  CHECK(least(c) >= kApart - 1e-4f);
  // Twelve of nearly one colour, and 64 of one (the most there can be): all different.
  std::vector<SourceColours::Source> many;
  for (uint32_t i = 0; i < 12; ++i) many.push_back({trackNo(i), 0xE07060u + i * 0x000301u});
  CHECK(least(SourceColours().assign(many)) >= kApart - 1e-4f);
  many.clear();
  for (uint32_t i = 0; i < 64; ++i) many.push_back({trackNo(i), 0x46A5E8});
  CHECK(least(SourceColours().assign(many)) > 0.012f);
}

TEST_CASE("visualizer: one grey track is grey, the others of them get free hues") {
  const std::vector<SourceColours::Source> all = sourcesOf(0, {0xC4C4C4, 0xEF7B7B, 0x808080, 0x46A5E8, 0x303030});
  const std::vector<Oklch> c = SourceColours().assign(all);
  CHECK(c[0].C == 0.0f);
  CHECK(c[0].L >= 0.80f);  // (what is added on the way is a darker grey)
  CHECK(c[1] == ownColour(0xEF7B7B));
  CHECK(c[3] == ownColour(0x46A5E8));
  for (const size_t i : {2, 4}) CHECK(c[i].C > 0.08f);
  CHECK(least(c, 0.0f) >= 0.095f);
  std::vector<SourceColours::Source> many;
  for (uint32_t i = 0; i < 64; ++i) many.push_back({trackNo(i), 0x808080});
  CHECK(least(SourceColours().assign(many)) > 0.012f);
}

TEST_CASE("visualizer: a colour that had to move comes back when the reason is gone, and stays until then") {
  // 0, 1 and 2 are one blue; 3 is a red, 4 one that is too near to it.
  const std::vector<SourceColours::Source> all = sourcesOf(0, {0x46A5E8, 0x46A5E8, 0x46A5E8, 0xEF7B7B, 0xEA805D});
  using Some = std::vector<SourceColours::Source>;
  SourceColours colours;
  const std::vector<Oklch> c = colours.assign(all);
  for (const size_t i : {0, 3}) CHECK(c[i] == ownColour(all[i].rgb));
  for (const size_t i : {1, 2, 4}) CHECK(c[i] != ownColour(all[i].rgb));
  // Alone each has his own.
  for (const auto& s : all) CHECK(colours.assign(Some{s})[0] == ownColour(s.rgb));
  CHECK(colours.assign(Some{all[4], all[0]}) == std::vector<Oklch>{ownColour(all[4].rgb), ownColour(all[0].rgb)});
  // Together again they are as they were, and with others who come and go.
  CHECK(colours.assign(all) == c);
  CHECK(colours.assign(Some{all[2], all[0]}) == std::vector<Oklch>{c[2], c[0]});
  CHECK(colours.assign(Some{all[2], all[0], {trackNo(9), 0xE86CC4}, all[1]}) == std::vector<Oklch>{c[2], c[0], ownColour(0xE86CC4), c[1]});
  // The first is not there: now the next one is.
  const std::vector<Oklch> two = colours.assign(Some{all[1], all[2]});
  CHECK(two[0] == ownColour(all[1].rgb));
  CHECK(two[1] == c[2]);
  // Its track recoloured: that one, whatever it had before.
  Some changed = all;
  changed[1].rgb = 0x16B64C;
  const std::vector<Oklch> cc = colours.assign(changed);
  CHECK(cc[1] == ownColour(0x16B64C));
  for (const size_t i : {0, 3, 4}) CHECK(cc[i] == c[i]);
}

TEST_CASE("visualizer: heights: a dB is as high at every frequency, tilted by the slope; a loud low keeps its peak; there and back") {
  const auto composed = [](const RowHeights& law, double db) {  // … of a level in all rows
    const std::vector<uint8_t> levels(kRows, 161);
    REQUIRE(PrintStore::levelDb(161) == doctest::Approx(-30.0));
    const std::vector<float> gain(kRows, static_cast<float>(std::pow(10.0, 0.1 * (db + 30.0)))), white(4 * kRowGroups, 200.0f);
    const auto steps = static_cast<int8_t>(std::clamp(std::lround(2.0 * (db + 30.0)), -127L, 127L));
    const PrintLayer y{levels.data(), gain.data(), white.data(), steps, steps};
    std::pair<std::vector<uint32_t>, std::vector<uint16_t>> out{std::vector<uint32_t>(kRows), std::vector<uint16_t>(kRows)};
    (void)composeColumn(&y, 1, out.first.data(), out.second.data(), &law);
    return out;
  };
  const auto rowAt = [](double hz) { return static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(hz))); };
  const auto octaves = [](uint32_t a, uint32_t b) { return std::log2(static_cast<double>(dsp::sourceRowHz(static_cast<float>(b) + 0.5f)) / static_cast<double>(dsp::sourceRowHz(static_cast<float>(a) + 0.5f))); };
  for (const float slope : {-3.0f, 0.0f, 1.5f, 3.0f, 4.5f, 6.0f}) {
    CAPTURE(slope);
    const RowHeights law(slope);
    std::vector<uint16_t> was(kRows, 0);
    for (double db = -90.0; db <= 0.01; db += 1.0) {
      CAPTURE(db);
      const auto [texels, h] = composed(law, db);
      for (uint32_t r = 0; r < kRows; r += 7) {
        CAPTURE(r);
        const double is = static_cast<double>(h[r]) / 65535.0;
        CHECK(std::fabs(is - static_cast<double>(law.heightOf(r, static_cast<float>(db)))) < 4e-4);  // (fastLog2)
        if (h[r] > 40 && h[r] < 65000) CHECK(law.levelDb(r, static_cast<float>(is)) == doctest::Approx(db).epsilon(0.2).scale(1.0));
        if (was[r] > 40) CHECK(std::fabs(static_cast<double>(law.moved(r, static_cast<float>(was[r]) / 65535.0f, 1.0f)) - is) < 1.5e-3);  // as if it were composed louder
        CHECK((was[r] == 0 || h[r] > was[r]));  // louder is higher, up to full scale at every slope
        CHECK(h[r] < 65535);
        CHECK((texels[r] >> 24 != 0 || h[r] < 3300));  // what is black hardly stands up (VS.51: not at all before; a trace of the lows is 4 %)
        was[r] = h[r];
      }
    }
    // Over the knee and under full scale: the slope less 3, and nothing else.
    const std::vector<uint16_t> even = composed(law, -30.0).second;
    const auto tall = [&](uint32_t r) { return static_cast<double>(even[r]) / 65535.0 / static_cast<double>(kHeightPerDb); };
    for (const auto& [a, b] : {std::pair{60.0, 250.0}, std::pair{250.0, 1000.0}, std::pair{1000.0, 4000.0}}) {
      const uint32_t from = rowAt(a), to = rowAt(b);
      if (law.ground[to] < -100.0f || law.knee[to] > -30.0f || law.heightOf(to, -30.0f) > kFullHeight) continue;
      CHECK(tall(to) - tall(from) == doctest::Approx((static_cast<double>(slope) - 3.0103) * octaves(from, to)).epsilon(0.05).scale(1.0));
    }
    // An 808: 3 dB are to be seen up to 0 dBFS.
    const uint32_t low = rowAt(45.0);
    for (const float db : {-6.0f, -3.0f}) CHECK(law.heightOf(low, db + 3.0f) - law.heightOf(low, db) > 2.0f * kHeightPerDb);
  }
}

TEST_CASE("visualizer: nothing that sounds is gone, however the land is tilted, and silence is the ground (VS.51)") {
  const auto hzAt = [](uint32_t r) { return dsp::sourceRowHz(static_cast<float>(r) + 0.5f); };
  const auto rowAt = [](double hz) { return static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(hz))); };
  for (const float slope : {-3.0f, -2.0f, 0.0f, 1.5f, 3.0f, 6.0f}) {
    CAPTURE(slope);
    const RowHeights law(slope);
    alignas(32) std::array<float, kRows> high, back;
    for (uint32_t r = 0; r < kRows; r += 5) {
      CAPTURE(r);
      CHECK(law.heightOf(r, kSilenceDb) == 0.0f);
      CHECK(law.levelDb(r, 0.0f) == doctest::Approx(static_cast<double>(kSilenceDb)));
      // All a print can hold: louder is higher, and back again.
      float was = 0.0f;
      for (float db = PrintStore::kDbFloor; db < 6.0f; db += 0.5f) {
        const float is = law.heightOf(r, db);
        CHECK(is > was);
        CHECK(std::fabs(law.levelDb(r, is) - db) < 0.05f);
        was = is;
      }
      // From the knee on a dB is a dB; it is met without a step, and without an edge where the lows aren't pressed harder.
      const float knee = law.knee[r], over = law.heightOf(r, knee + 1.0f) - law.heightOf(r, knee), under = law.heightOf(r, knee) - law.heightOf(r, knee - 1.0f);
      CHECK(law.heightOf(r, knee) == doctest::Approx(static_cast<double>((knee - law.ground[r]) * kHeightPerDb)));
      CHECK(over == doctest::Approx(static_cast<double>(kHeightPerDb)).epsilon(0.01));
      CHECK(under > 0.9f * kHeightPerDb);
      if (hzAt(r) > kLowBendHz) CHECK(under == doctest::Approx(static_cast<double>(kHeightPerDb)).epsilon(0.08));
    }
    // Eight rows at a time it is the same.
    for (const float db : {-150.0f, kSilenceDb, -110.0f, -87.3f, -60.0f, -31.7f, -4.0f, 9.0f})
      for (uint32_t r = 0; r < kRows; r += 8) {
        _mm256_store_ps(high.data() + r, law.heightsOf(r, _mm256_set1_ps(db)));
        _mm256_store_ps(back.data() + r, law.levelsDb(r, _mm256_load_ps(high.data() + r)));
        for (uint32_t k = r; k < r + 8; ++k) {
          CHECK_UNARY(std::fabs(high[k] - law.heightOf(k, db)) < 1e-6f);
          CHECK_UNARY(std::fabs(back[k] - std::max(db, kSilenceDb)) < 0.05f);
        }
      }
    // The ticket: at Tilt −2 there was nothing over 1 kHz. A hi-hat of −60 dB a row is well over the ground at any tilt; what is 40 dB quieter
    // is a trace.
    for (const double hz : {2000.0, 5000.0, 12000.0}) {
      CHECK(law.heightOf(rowAt(hz), -60.0f) > 0.035f);
      CHECK(law.heightOf(rowAt(hz), -100.0f) > 0.004f);
      if (slope <= 3.0f) CHECK(law.heightOf(rowAt(hz), -100.0f) < 0.03f);
    }
  }
  // As bright as that whatever the tilt; the quietest hi-hat is told from the ground.
  float was = 0.0f;
  for (float db = PrintStore::kDbFloor; db < 6.0f; db += 0.5f) CHECK(brightnessAt(5000.0f, db) > std::exchange(was, brightnessAt(5000.0f, db)));
  CHECK(brightnessAt(5000.0f, kSilenceDb) == 0.0f);
  CHECK(brightnessAt(5000.0f, -98.0f) > kLeastBright);
  CHECK(brightnessAt(60.0f, -80.0f) < kLeastBright);  // (what a note leaves in the window of the lows)
  // Silence is silence next to what sounds, of any number of tracks, and nothing raises it.
  std::vector<uint8_t> levels(kRows, 0);
  for (uint32_t r = 0; r < kRows; r += 8) levels[r] = 100;
  const std::vector<float> gain(kRows, 1.0f), much(kRows, 1e4f), white(4 * kRowGroups, 200.0f);
  std::vector<PrintLayer> layers(16, PrintLayer{levels.data(), gain.data(), white.data()});
  std::vector<uint32_t> texels(kRows), colours(kRows);
  std::vector<uint16_t> heights(kRows), mixed(kRows);
  const RowHeights law(-2.0f);
  const auto silent = [&] {
    for (uint32_t r = 0; r < kRows; ++r) CHECK_UNARY((heights[r] == 0) == (r % 8 != 0) && (texels[r] == 0 || r % 8 == 0));
  };
  (void)composeColumn(layers.data(), 16, texels.data(), heights.data(), &law);
  silent();
  (void)mixColumn(layers.data(), 16, mixed.data(), colours.data());
  lightColumn(mixed.data(), colours.data(), much.data(), texels.data(), heights.data(), &law);
  silent();
}

TEST_CASE("visualizer: a cell has the hue of its strongest source and the brightness of the total") {
  // Two sources over all rows; a scalar reference of what composeColumn does.
  std::mt19937 rng(3);
  PrintStore store;
  std::vector<std::vector<uint8_t>> levels(5, std::vector<uint8_t>(kRows));
  std::vector<std::vector<float>> gain(5, std::vector<float>(kRows, 1.0f)), colour(5, std::vector<float>(4 * kRowGroups));
  for (size_t s = 0; s < 5; ++s)
    for (uint32_t r = 0; r < kRows; ++r) {
      levels[s][r] = static_cast<uint8_t>(rng() % 3 == 0 ? 0 : 60 + rng() % 140);
      gain[s][r] = s == 2 ? std::pow(10.0f, -0.1f * static_cast<float>(r % 24)) : 1.0f;
      colour[s][r % 4 + 4 * (r / 8)] = static_cast<float>(rng() % 256);
    }
  std::vector<PrintLayer> layers;
  for (size_t s = 0; s < 5; ++s) layers.push_back({levels[s].data(), gain[s].data(), colour[s].data(), static_cast<int8_t>(s == 2 ? -46 : 0), 0});
  std::vector<uint32_t> out(kRows);
  CHECK(composeColumn(layers.data(), 5, out.data()) > 4 * kRowGroups);
  int off = 0;
  for (uint32_t r = 0; r < kRows; ++r) {
    double sum = 0.0, weights = 0.0, c[3] = {};
    for (size_t s = 0; s < 5; ++s) {
      const double p = static_cast<double>(store.levelPower(levels[s][r])) * gain[s][r];
      const double w = std::pow(1e4 * p, 4.0);
      sum += p, weights += w;
      for (uint32_t k = 0; k < 3; ++k) c[k] += w * colour[s][4 * (r / 8) + k];
    }
    const double b = std::min(static_cast<double>(brightnessAt(dsp::sourceRowHz(static_cast<float>(r) + 0.5f), static_cast<float>(10.0 * std::log10(std::max(sum, 1e-30))))), 1.15);
    if (weights > 0.0) {  // the darker, the more chroma: away from its grey
      const double grey = (0.30 * c[0] + 0.59 * c[1] + 0.11 * c[2]) / weights, more = 1.0 + kVivid * std::max(0.0, 1.0 - b);
      for (double& x : c) x = weights * std::max(0.0, grey + (x / weights - grey) * more);
    }
    const double shown = b * (0.62 * b + 0.38), k = shown + 1.9 * std::pow(std::max(b - 0.8, 0.0), 2.0);
    for (uint32_t j = 0; j < 3; ++j) {
      const double want = std::min(255.0, weights > 0.0 ? c[j] / weights * k : 0.0);
      off = std::max(off, static_cast<int>(std::fabs(static_cast<double>((out[r] >> (8 * j)) & 255u) - want) + 0.5));
    }
    off = std::max(off, static_cast<int>(std::fabs(static_cast<double>(out[r] >> 24) - std::min(255.0, 255.0 * shown)) + 0.5));
  }
  CHECK(off <= 2);
  // Nothing there: nothing drawn.
  const PrintLayer none{kNoLevels, gain[0].data(), colour[0].data()};
  CHECK(composeColumn(&none, 1, out.data()) == 0);
  CHECK(std::all_of(out.begin(), out.end(), [](uint32_t v) { return v == 0; }));
  // 10 dB more is enough to own the cell: its weight is 10000 : 1.
  std::vector<uint8_t> loud(kRows, 170), quiet(kRows, 150);
  std::vector<float> red(4 * kRowGroups, 0.0f), blue(4 * kRowGroups, 0.0f);
  for (uint32_t g = 0; g < kRowGroups; ++g) red[4 * g] = blue[4 * g + 2] = 200.0f;
  const PrintLayer two[] = {{loud.data(), gain[0].data(), red.data()}, {quiet.data(), gain[0].data(), blue.data()}};
  CHECK(composeColumn(two, 2, out.data()) == 2 * kRowGroups);
  CHECK((out[200] & 255u) > 50u * std::max(1u, (out[200] >> 16) & 255u));
  // The loudest there can be, 60 dB up: still a colour (the weights are 4th powers).
  const std::vector<uint8_t> most(kRows, 255);
  const std::vector<float> up(kRows, 1e6f);
  const PrintLayer huge[] = {{most.data(), up.data(), red.data(), 120, 120}, {most.data(), up.data(), blue.data(), 120, 120}};
  CHECK(composeColumn(huge, 2, out.data()) == 2 * kRowGroups);
  CHECK((out[200] & 255u) > 60u);
  CHECK((out[200] & 255u) == ((out[200] >> 16) & 255u));
  // 25 dB under a louder one a source is left out (from 16 dB on), unless its gain may lift it.
  std::fill(quiet.begin(), quiet.end(), static_cast<uint8_t>(120));
  CHECK(composeColumn(two, 2, out.data()) == kRowGroups);
  const PrintLayer lifted[] = {two[0], {quiet.data(), gain[0].data(), blue.data(), 0, 20}};
  CHECK(composeColumn(lifted, 2, out.data()) == 2 * kRowGroups);
}

// ---- the picture's upkeep (no GPU: everything but the texture) -----------------------------------------------------------------

TEST_CASE("visualizer: the picture composes only what came into view, was printed or changed its looks") {
  PrintStore store;
  constexpr double kC = static_cast<double>(PrintStore::kColumnTicks);
  dsp::SourceColumn loud;
  loud.silent = false;
  loud.power.fill(1e-4f);
  auto print = [&](uint32_t source, int64_t c0, int64_t c1, uint32_t revision = 1) {
    for (int64_t c = c0; c < c1; ++c) store.write(source, static_cast<double>(c) * kC, static_cast<double>(c + 1) * kC, revision, loud);
    store.flush(source);
  };
  print(0, 0, 1000);
  print(1, 0, 600);
  PrintPicture p;
  std::vector<PrintPicture::Source> sources{{0, 1, {0.75f, 0.15f, 20.0f}}, {1, 1, {0.75f, 0.15f, 200.0f}}};
  p.setSources(sources);
  PrintPicture::Span span{0.0, 1.0 / kC, 0.0f, 800.0f};  // a pixel a column
  auto composed = [&](PrintPicture::Look look = PrintPicture::Look::All, double from = 0.0, double to = 0.0) {
    const uint64_t before = p.stats().columns;
    (void)p.sync(nullptr, store, span, look, from, to);
    return p.stats().columns - before;
  };
  CHECK(composed() == 801);  // what is in view and a column to the right for the filter
  CHECK(p.level() == 0);
  CHECK(composed() == 0);
  // Never printed: from column 1000 on, for all shown sources together.
  span.from = 500.0 * kC;
  CHECK(composed() == 500);  // scrolled by 500: the new ones
  std::vector<std::pair<double, double>> bare;
  auto unprinted = [&] {
    bare.clear();
    p.unprinted(span, [&](double a, double b) { bare.emplace_back(a / kC, b / kC); });
  };
  unprinted();
  REQUIRE(bare.size() == 1);
  CHECK(bare[0] == std::pair{1000.0, 1300.0});
  // A new print: its columns, found only where it is looked for.
  print(1, 700, 710);
  CHECK(composed(PrintPicture::Look::None) == 0);
  CHECK(composed(PrintPicture::Look::Near, 720.0 * kC, 760.0 * kC) == 0);
  const PrintPicture::Change c = [&] {
    const uint64_t before = p.stats().columns;
    const PrintPicture::Change r = p.sync(nullptr, store, span, PrintPicture::Look::Near, 690.0 * kC, 705.0 * kC);
    CHECK(p.stats().columns - before >= 6);
    CHECK(p.stats().columns - before <= 7);
    return r;
  }();
  CHECK(c.from == 700.0 * kC);
  CHECK(composed() >= 3);  // the rest
  CHECK(composed() == 0);
  // Silence counts as printed.
  store.write(0, 1100.0 * kC, 1120.0 * kC, 1, dsp::SourceColumn{});
  store.flush(0);
  (void)composed();
  unprinted();
  CHECK(bare.size() == 2);
  // An edit of source 1: only the columns that show it (500 … 600 and 700 … 710) change their looks.
  sources[1].revision = 2;
  p.setSources(sources);
  CHECK(composed() == 100 + 10 + 1);  // (and the filter's margin)
  // Another edit while it is outdated already: nothing to draw.
  sources[1].revision = 3;
  p.setSources(sources);
  CHECK(composed() == 0);
  // Printed anew: just those.
  print(1, 510, 520, 3);
  CHECK(composed() == 10);
  // A hover: everything in view.
  sources[0].dimmed = true;
  p.setSources(sources);
  CHECK(composed() == 802);
  // Zoomed out: the level with at least half a pixel a column.
  span.pxPerTick = 0.4 / kC;
  (void)composed();
  CHECK(p.level() == 1);
  span.pxPerTick = 0.009 / kC;
  (void)composed();
  CHECK(p.level() == 3);
}

// ---- the window, through the real dispatch ---------------------------------------------------------------------------------

TEST_CASE("visualizer window: opens over a port only, listens while it is open, remembers its place") {
  Stage s;
  s.song();
  s.ctx.setVisualizerPort(nullptr);
  toggleVisualizer(*s.from, s.ctx);
  CHECK_FALSE(visualizerOpen(*s.from));
  s.ctx.setVisualizerPort(&s.port);
  CHECK_FALSE(s.port.looking);
  ViewPrefs saved;
  s.ctx.setViewPrefsListener([&](const ViewPrefs& p) { saved = p; });
  VisualizerWindow& w = s.open();
  CHECK(s.port.looking);
  CHECK(w.rect().w >= 640);  // (the first time: low over the app and wide)
  CHECK(w.rect().bottom() <= 640);
  // Moved by its title and resized by its corner: the settings hear it.
  const IRect r0 = w.rect();
  s.d.drag({static_cast<float>(r0.x + 200), static_cast<float>(r0.y + 10)}, {static_cast<float>(r0.x + 150), static_cast<float>(r0.y - 90)});
  CHECK(w.rect().x == r0.x - 50);
  CHECK(w.rect().y == r0.y - 100);
  const IRect r1 = w.rect();
  s.d.drag({static_cast<float>(r1.right() - 3), static_cast<float>(r1.bottom() - 3)}, {static_cast<float>(r1.right() + 57), static_cast<float>(r1.bottom() + 37)});
  CHECK(w.rect().w == r1.w + 60);
  CHECK(w.rect().h == r1.h + 40);
  CHECK(saved.visualizerX == static_cast<float>(r1.x));
  CHECK(saved.visualizerY == static_cast<float>(r1.y));
  CHECK(saved.visualizerW == static_cast<float>(r1.w + 60));
  CHECK(saved.visualizerH == static_cast<float>(r1.h + 40));
  // × closes it: nobody listens any more.
  s.d.click(centre(w.closeButton().rect()));
  CHECK_FALSE(visualizerOpen(*s.from));
  CHECK_FALSE(s.port.looking);
  CHECK(s.port.changed == nullptr);
  s.d.advance(0.1);
  // Open again: where it was. Esc in it closes it.
  VisualizerWindow& again = s.open();
  CHECK(s.port.looking);
  CHECK(again.rect() == IRect{r1.x, r1.y, r1.w + 60, r1.h + 40});
  s.d.click(centre(again.print().axisRect()));
  s.d.press("Escape");
  CHECK_FALSE(visualizerOpen(*s.from));
  CHECK_FALSE(s.port.looking);
  CHECK(s.port.looks == 4);  // on, off, on, off
}

TEST_CASE("visualizer window: nothing is done while it is closed, no frame is drawn while nothing changes") {
  Stage s;
  s.song();
  s.ctx.play();
  s.d.advance(1.0);
  CHECK_FALSE(s.port.looking);
  s.ctx.togglePlay();
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.d.advance(0.5);
  const uint64_t frames = s.d.framesDrawn();
  const PrintPicture::Stats stats = w.print().picture().stats();
  CHECK_FALSE(s.d.tree().needsFrame());
  s.d.advance(5.0);
  CHECK(s.d.framesDrawn() == frames);
  CHECK(s.port.looking);  // still, but there
  // Told of a change that changes nothing in view: looked once, drew nothing.
  s.port.changed();
  s.d.advance(1.0);
  CHECK(s.d.framesDrawn() == frames);
  CHECK(s.port.looks == 1);
  CHECK(w.print().picture().stats().columns == stats.columns);
  // Playing where nothing is printed yet: every frame drawn moves the playhead by a pixel.
  s.bars(w, 0, 24);
  s.d.step();
  s.ctx.play();
  uint64_t drawn = s.d.framesDrawn();
  double at = 8.0;
  for (int i = 0; i < 144; ++i) {
    at += 1.0 / 288.0;  // bars: 120 BPM at 144 Hz
    s.transport.setPlayheadTick(static_cast<Ticks>(at * static_cast<double>(kBar)));
    s.d.advance(1.0 / 144.0);
  }
  drawn = s.d.framesDrawn() - drawn;
  CHECK(drawn >= 20);  // half a bar at 51 px a bar: 26 steps
  CHECK(drawn <= 32);
  // Closed while it plays: silence.
  s.d.click(centre(w.closeButton().rect()));
  s.d.advance(0.1);
  const uint64_t closed = s.d.framesDrawn();
  s.d.advance(1.0);
  CHECK(s.d.framesDrawn() == closed);
}

TEST_CASE("visualizer window: it looks while a view is on the screen, moving or not; hidden it follows nothing") {
  Stage s;
  s.stereo = true;
  s.song();
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 24);
  s.d.setFrameRate(60.0);
  s.d.advance(0.1);
  using View = VisualizerWindow::View;
  double at = 8.0;  // bars
  auto play = [&](double seconds) {
    for (int i = 0; i < std::lround(seconds * 60.0); ++i) {
      at += 1.0 / 120.0;
      s.transport.setPlayheadTick(static_cast<Ticks>(at * static_cast<double>(kBar)));
      s.d.advance(1.0 / 60.0);
    }
  };
  CHECK(s.port.looking);
  const uint64_t still = s.d.framesDrawn();
  s.d.advance(5.0);  // stopped: it stands still, and is there when Play comes
  CHECK(s.port.looking);
  CHECK(s.d.framesDrawn() == still);
  s.ctx.play();
  play(0.5);
  // The spectrogram hidden: the stereo image is there, so it goes on looking; the hidden view follows nothing.
  w.setShown(View::Spectrogram, false);
  play(0.3);
  CHECK(s.port.looking);
  uint64_t looked = w.print().picture().stats().fullLooks;
  const uint64_t frames = s.d.framesDrawn();
  play(1.0);
  CHECK(w.print().picture().stats().fullLooks == looked);
  CHECK(s.d.framesDrawn() == frames);
  // Shown again: with what it missed, and at the playhead.
  w.setShown(View::Spectrogram, true);
  play(0.05);
  CHECK(w.print().picture().stats().fullLooks > looked);
  REQUIRE(w.print().playhead().has_value());
  CHECK(static_cast<double>(*w.print().playhead()) == doctest::Approx(at * static_cast<double>(kBar)).epsilon(0.005));
  // Both hidden: nobody looks. One of them back: at once.
  w.setShown(View::Stereo, false);
  s.d.tree().layoutNow();
  CHECK(s.port.looks == 1);
  w.print().setVisible(false);
  play(0.15);
  CHECK_FALSE(s.port.looking);
  w.print().setVisible(true);
  play(0.05);
  CHECK(s.port.looking);
  // The whole window hidden while it plays: found out by itself, and back again.
  play(0.1);
  w.setVisible(false);
  play(0.3);
  CHECK_FALSE(s.port.looking);
  looked = w.print().picture().stats().fullLooks;
  s.port.changed();
  play(1.0);
  CHECK(w.print().picture().stats().fullLooks == looked);
  w.setVisible(true);
  play(0.05);
  CHECK(s.port.looking);
  CHECK(w.print().picture().stats().fullLooks > looked);
}

TEST_CASE("visualizer window: the application minimised, it goes on printing but asks for nothing and draws nothing; restored, both views go on") {
  Stage s;
  s.stereo = true;
  s.song();
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 24);
  s.d.setFrameRate(60.0);
  s.d.advance(0.1);
  double at = 8.0;  // bars
  auto play = [&](double seconds) {
    for (int i = 0; i < std::lround(seconds * 60.0); ++i) {
      at += 1.0 / 120.0;
      s.transport.setPlayheadTick(static_cast<Ticks>(at * static_cast<double>(kBar)));
      s.d.advance(1.0 / 60.0);
    }
  };
  auto looks = [&] { return w.print().picture().stats().fullLooks; };
  // While it plays.
  s.ctx.play();
  play(0.5);
  CHECK(s.port.looking);
  s.d.tree().setPresented(false);
  play(0.1);  // (its next look finds out)
  int asked = s.port.asked;
  uint64_t looked = looks(), frames = s.d.framesDrawn();
  s.port.changed();
  play(1.0);
  CHECK(s.port.asked == asked);
  CHECK(looks() == looked);
  CHECK(s.d.framesDrawn() == frames);
  CHECK(s.port.looking);  // (the print is a recording of the song)
  s.d.tree().setPresented(true);
  play(0.05);
  CHECK(s.port.asked > asked);
  CHECK(looks() > looked);
  REQUIRE(w.print().playhead().has_value());
  CHECK(static_cast<double>(*w.print().playhead()) == doctest::Approx(at * static_cast<double>(kBar)).epsilon(0.005));
  // Playback ends while it is minimised: restored it shows the start marker's place, and is there when Play comes.
  // (It ends by itself: nobody says so, the sleeping views find out, and ask no more.)
  s.d.tree().setPresented(false);
  play(0.3);
  CHECK(std::isfinite(s.d.tree().nextWakeTime()));
  s.transport.stop();
  s.d.advance(0.3);
  CHECK_FALSE(std::isfinite(s.d.tree().nextWakeTime()));
  s.port.changed();
  s.d.advance(0.5);
  looked = looks();
  asked = s.port.asked;
  s.d.advance(0.5);
  CHECK(looks() == looked);
  s.d.tree().setPresented(true);
  s.d.advance(1.0);
  CHECK(looks() > looked);
  CHECK_FALSE(w.stereo().moving());
  // … and then it stands still.
  frames = s.d.framesDrawn();
  looked = looks();
  s.d.advance(3.0);
  CHECK(s.d.framesDrawn() == frames);
  CHECK(looks() == looked);
  CHECK(s.port.asked == asked);
  s.ctx.play();
  play(0.1);
  CHECK(s.port.asked > asked);
  // The window closed while the application is minimised: nobody looks.
  CHECK(s.port.looking);
  CHECK(s.port.looks == 1);
  s.d.tree().setPresented(false);
  s.d.click(centre(w.closeButton().rect()));
  s.d.advance(0.1);
  CHECK_FALSE(s.port.looking);
}

TEST_CASE("visualizer window: after a long stop the first column that is printed is drawn") {
  Stage s;
  (void)s.track("Lead", 0xE0B32A);
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 1);  // 6 px a column
  s.d.advance(10.0);
  CHECK(s.port.looking);
  s.ctx.play();
  CHECK(s.port.looking);
  s.d.advance(0.05);
  // The first column of the song, 130 ms after its sound.
  constexpr double kC = static_cast<double>(PrintStore::kColumnTicks);
  s.transport.setPlayheadTick(static_cast<Ticks>(12.0 * kC));
  s.d.advance(0.02);
  dsp::SourceColumn c;
  c.silent = false;
  c.power.fill(1e-3f);
  s.port.store.write(0, 0.0, kC, 1, c);
  s.port.store.write(0, kC, 1.5 * kC, 1, c);  // (the next one has begun: the first is complete)
  s.transport.setPlayheadTick(static_cast<Ticks>(12.3 * kC));
  s.d.advance(0.05);
  double bare = -1.0;
  const IRect r = w.print().plotRect();
  w.print().picture().unprinted({0.0, w.print().devicePxPerTick(), static_cast<float>(r.x), static_cast<float>(r.right())},
                                [&](double a, double) { bare = bare < 0.0 ? a / kC : bare; });
  CHECK(bare == 1.0);
  const Image img = s.picture();
  const uint8_t* px = img.pixel(static_cast<uint32_t>(w.print().xOfTick(0.4 * kC)), static_cast<uint32_t>(r.y + r.h / 2));
  CHECK(px[0] > 120);  // gold
  CHECK(px[1] > 90);
  CHECK(px[2] < 90);
}

TEST_CASE("visualizer window: the names: point, click, double-click, Esc; the solo state") {
  Stage s;
  s.song();
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.d.step();
  auto drawn = [&] {
    std::string out;
    for (const uint32_t i : w.drawn()) out += (out.empty() ? "" : " ") + s.port.list[i].name;
    return out;
  };
  auto name = [&](const char* n) {
    for (size_t i = 0; i < w.legend().items().size(); ++i)
      if (w.legend().items()[i].name == n) return centre(w.legend().itemRect(i));
    FAIL("no name " << n);
    return Vec2{};
  };
  auto arrow = [&](const char* n) {
    for (size_t i = 0; i < w.legend().items().size(); ++i)
      if (w.legend().items()[i].name == n) return Vec2{static_cast<float>(w.legend().itemRect(i).right() - 8), centre(w.legend().itemRect(i)).y};
    return Vec2{};
  };
  const std::string all = "Drums Bass Pad Keys Lead Vocals Texture Reverb";
  CHECK(drawn() == all);
  const uint64_t columns = w.print().picture().stats().columns;
  s.d.move(name("Vocals"));  // the others step back: the picture is composed anew
  s.d.advance(0.1);
  CHECK(w.print().picture().stats().columns > columns);
  CHECK(drawn() == all);
  s.d.move(centre(w.print().plotRect()));
  s.d.advance(0.1);
  // One alone, and all again.
  s.d.click(name("Bass"));
  CHECK(drawn() == "Bass");
  CHECK(w.legend().items().size() == 8);
  s.d.click(name("Pad"));
  CHECK(drawn() == "Pad");
  s.d.click(name("Pad"));
  CHECK(drawn() == all);
  // A group opened by a double-click, by its arrow; one of its members alone; Esc undoes the last each time.
  s.d.doubleClick(name("Drums"));
  CHECK(drawn() == "Kick Snare Hats");
  s.d.click(name("Hats"));
  CHECK(drawn() == "Hats");
  s.d.press("Escape");
  CHECK(drawn() == "Kick Snare Hats");
  s.d.press("Escape");
  CHECK(drawn() == all);
  s.d.click(arrow("Vocals"));
  CHECK(drawn() == "Vocal Double");
  s.d.click(centre(w.back().backRect()));
  CHECK(drawn() == all);
  s.d.doubleClick(name("Bass"));  // no group: as a click
  CHECK(drawn() == "Bass");
  s.d.press("Escape");
  CHECK(visualizerOpen(*s.from));
  // Soloing (in the mixer) decides what is shown, and ends what was picked here; nothing is soloed by the window.
  s.d.doubleClick(name("Drums"));
  auto solo = [&](const char* n, bool on) { REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{s.port.byName(n)->track, on}).ok()); };
  solo("Vocals", true);
  CHECK(drawn() == "Vocal Double");
  solo("Bass", true);
  CHECK(drawn() == "Bass Vocals");
  solo("Vocals", false);
  CHECK(drawn() == "Bass");
  solo("Bass", false);
  CHECK(drawn() == all);
  doc::forEachTrack(*s.ctx.doc(), [&](const doc::Track& t, const doc::Track*) { CHECK_FALSE(t.mixer.solo); });
}

TEST_CASE("visualizer window: what was picked ends with the project") {
  Stage s;
  s.track("Bass", 0x4BB416);
  s.track("Pad", 0x8499F0);
  s.track("Keys", 0x18ADC4);
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.d.step();
  s.d.click(centre(w.legend().itemRect(0)));
  REQUIRE(w.drawn() == std::vector<uint32_t>{0});
  // Another project, whose first tracks have the same ids.
  s.ctx.store().reset(std::make_shared<const doc::Project>(*s.ctx.doc()));
  for (VisualizerSource& v : s.port.list) v.source += 3, v.name = "Other " + v.name;
  s.port.changed();
  s.d.step();
  CHECK(w.drawn() == std::vector<uint32_t>{0, 1, 2});
}

TEST_CASE("visualizer window: a click places the start marker and plays nothing") {
  Stage s;
  s.song();
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 16);
  s.d.step();
  s.transport.calls.clear();
  const IRect r = w.print().plotRect();
  const float y = static_cast<float>(r.y + r.h / 2);
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 2;  // 1/4
  s.ctx.setGrid(g);
  auto played = [&] {
    return std::any_of(s.transport.calls.begin(), s.transport.calls.end(), [](const FakeTransport::Record& c) { return c.call == FakeTransport::Call::Play || c.call == FakeTransport::Call::Continue; });
  };
  s.d.click({w.print().xOfTick(5.27 * static_cast<double>(kBar)), y});
  CHECK(s.ctx.startMarker() == 5 * kBar + kBar / 4);
  s.d.click({std::round(w.print().xOfTick(6.3 * static_cast<double>(kBar))), y}, mod::kShift);  // free of the grid
  CHECK(std::fabs(static_cast<double>(s.ctx.startMarker()) - 6.3 * static_cast<double>(kBar)) < 1.0 / w.print().devicePxPerTick());
  CHECK_FALSE(played());
  // While it plays the marker moves and playback goes on.
  s.ctx.play();
  s.transport.calls.clear();
  s.d.click({w.print().xOfTick(2.0 * static_cast<double>(kBar)), y});
  CHECK(s.ctx.startMarker() == 2 * kBar);
  CHECK(s.transport.playhead().playing);
  CHECK(s.transport.calls.empty());
}

TEST_CASE("visualizer window: time and frequency zoom and scroll with the arrangement's gestures") {
  Stage s;
  s.song();
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  PrintPane& p = w.print();
  s.bars(w, 4, 20);
  const IRect r = p.plotRect();
  const Vec2 at{static_cast<float>(r.x + r.w / 3), static_cast<float>(r.y + r.h / 4)};
  // Ctrl+wheel: about the pointer.
  const double tick = p.tickAtX(at.x), zoom = p.pxPerTick();
  s.d.wheel(at, 1.0f, 0.0f, mod::kCtrl);
  CHECK(p.pxPerTick() == doctest::Approx(1.25 * zoom));
  CHECK(p.tickAtX(at.x) == doctest::Approx(tick));
  s.d.wheel(at, -1.0f, 0.0f, mod::kCtrl);
  CHECK(p.pxPerTick() == doctest::Approx(zoom));
  // Shift+wheel, and a wheel that goes sideways: time.
  const double origin = p.originTick();
  s.d.wheel(at, -1.0f, 0.0f, mod::kShift);
  CHECK((p.originTick() - origin) * p.devicePxPerTick() == doctest::Approx(48.0));
  s.d.wheel(at, 0.0f, -1.0f);
  CHECK(p.originTick() == doctest::Approx(origin));
  // Ctrl+Alt+wheel: the frequencies about the pointer; the wheel scrolls them.
  const double row = p.rowAtY(at.y);
  s.d.wheel(at, 6.0f, 0.0f, mod::kCtrl | mod::kAlt);
  CHECK(p.row1() - p.row0() == doctest::Approx(kRows / std::pow(1.15, 6.0)));
  CHECK(p.rowAtY(at.y) == doctest::Approx(row));
  const double row0 = p.row0(), seen = p.row1() - p.row0();
  s.d.wheel(at, -1.0f);
  CHECK(p.row0() == doctest::Approx(row0 - 48.0 * seen / r.h));
  CHECK(p.row1() - p.row0() == doctest::Approx(seen));
  // Middle drag: both, the picture under the pointer.
  const double t1 = p.tickAtX(at.x), r1 = p.rowAtY(at.y);
  const Vec2 to{at.x + 60.0f, at.y - 25.0f};
  s.d.drag(at, to, 4, mod::kNone, PointerButton::Middle);
  CHECK(p.tickAtX(to.x) == doctest::Approx(t1));
  CHECK(p.rowAtY(to.y) == doctest::Approx(r1));
  // The axis: up and down scrolls, sideways zooms about the pressed frequency; a double-click shows all.
  const Vec2 axis = centre(p.axisRect());
  const double r2 = p.rowAtY(axis.y);
  s.d.drag(axis, {axis.x, axis.y + 30.0f});
  CHECK(p.rowAtY(axis.y + 30.0f) == doctest::Approx(r2));
  const double before = p.row1() - p.row0(), r3 = p.rowAtY(axis.y);
  s.d.drag(axis, {axis.x + 40.0f, axis.y});
  CHECK(p.row1() - p.row0() == doctest::Approx(before * std::exp(-0.4)));
  CHECK(p.rowAtY(axis.y) == doctest::Approx(r3));
  s.d.doubleClick(axis);
  CHECK(p.row0() == 0.0);
  CHECK(p.row1() == kRows);
  // The ruler: down zooms in about the pressed tick (as the arrangement's).
  const Vec2 ruler{at.x, static_cast<float>(r.y - 38)};
  const double t2 = p.tickAtX(ruler.x), z2 = p.pxPerTick();
  s.d.drag(ruler, {ruler.x, ruler.y + 60.0f});
  CHECK(p.pxPerTick() > 1.2 * z2);
  CHECK(p.tickAtX(ruler.x) == doctest::Approx(t2).epsilon(0.001));
  // Keys, once clicked in: = and − (about the start marker), Z the whole song, X back.
  s.d.click(at);
  const double z3 = p.pxPerTick(), o3 = p.originTick();
  s.d.press("=");
  CHECK(p.pxPerTick() == doctest::Approx(2.0 * z3));
  s.d.press("-");
  CHECK(p.pxPerTick() == doctest::Approx(z3));
  s.d.press("Z");
  CHECK(p.originTick() == 0.0);
  CHECK(p.tickAtX(static_cast<float>(r.right())) >= 16.0 * static_cast<double>(kBar));  // the loop's end
  CHECK(p.tickAtX(static_cast<float>(r.right())) <= 17.0 * static_cast<double>(kBar));
  s.d.press("X");
  CHECK(p.pxPerTick() == doctest::Approx(z3));
  CHECK(p.originTick() == doctest::Approx(o3).epsilon(1e-6));
  // As far as it goes: the finest columns 32 px wide, the coarsest half a pixel; never before the song.
  for (int i = 0; i < 60; ++i) s.d.wheel(at, 2.0f, 0.0f, mod::kCtrl);
  CHECK(p.devicePxPerTick() * static_cast<double>(PrintStore::kColumnTicks) == doctest::Approx(32.0));
  s.d.step();
  CHECK(p.picture().level() == 0);
  for (int i = 0; i < 90; ++i) s.d.wheel(at, -2.0f, 0.0f, mod::kCtrl);
  CHECK(p.devicePxPerTick() * 64.0 * static_cast<double>(PrintStore::kColumnTicks) == doctest::Approx(0.5));
  CHECK(p.originTick() == 0.0);
  s.d.step();
  CHECK(p.picture().level() == 3);
}

TEST_CASE("visualizer window: it pages after the playhead unless the user looks elsewhere") {
  Stage s;
  s.song();
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  PrintPane& p = w.print();
  s.bars(w, 0, 4);
  s.ctx.setStartMarker(0);
  s.d.step();
  s.ctx.play();
  s.transport.setPlayheadTick(3 * kBar);
  s.d.advance(0.2);
  CHECK(p.originTick() == 0.0);
  s.transport.setPlayheadTick(4 * kBar + kBar / 8);
  s.d.advance(0.2);
  CHECK(p.originTick() == static_cast<double>(4 * kBar + kBar / 8));
  // Scrolled away: it stays there while the playhead is out of view.
  s.bars(w, 16, 20);
  s.transport.setPlayheadTick(5 * kBar);
  s.d.advance(0.2);
  CHECK(p.originTick() == static_cast<double>(16 * kBar));
  // Held during a gesture, done when it ends.
  s.bars(w, 5, 9);
  s.d.advance(0.1);
  const Vec2 axis = centre(p.axisRect());
  s.d.down(axis);
  s.transport.setPlayheadTick(9 * kBar + kBar / 2);
  s.d.advance(0.2);
  CHECK(p.originTick() == static_cast<double>(5 * kBar));
  s.d.up(axis);
  s.d.advance(0.2);
  CHECK(p.originTick() == static_cast<double>(9 * kBar + kBar / 2));
  // Follow switched off.
  s.ctx.setFollow(false);
  s.transport.setPlayheadTick(15 * kBar);
  s.d.advance(0.2);
  CHECK(p.originTick() == static_cast<double>(9 * kBar + kBar / 2));
}

TEST_CASE("visualizer window: what is printed while it plays appears, only its columns are composed") {
  Stage s;
  const doc::TrackId t = s.track("Lead", 0xE0B32A);
  (void)t;
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 6);
  s.d.step();
  s.ctx.play();
  auto stretch = [&] {
    double to = 0.0;
    PrintPicture::Span view{w.print().originTick(), w.print().devicePxPerTick(), static_cast<float>(w.print().plotRect().x), static_cast<float>(w.print().plotRect().right())};
    w.print().picture().unprinted(view, [&](double a, double) { to = to == 0.0 ? a : to; });
    return to / static_cast<double>(kPpq);
  };
  s.d.advance(0.3);
  const uint64_t columns = w.print().picture().stats().columns;
  double beat = 0.0;
  for (int i = 0; i < 60; ++i) {
    const double next = beat + 1.0 / 15.0;
    vtest::print(s.port.store, 0, 1, "Lead", beat, next);
    beat = next;
    s.transport.setPlayheadTick(static_cast<Ticks>((beat + 0.25) * static_cast<double>(kPpq)));
    s.d.advance(1.0 / 30.0);
  }
  CHECK(stretch() == doctest::Approx(4.0).epsilon(0.02));
  const uint64_t took = w.print().picture().stats().columns - columns;
  CHECK(took >= 4 * 48);
  CHECK(took <= 4 * 48 * 3);  // (each printed in up to three pieces here)
  // Stopped: the tail that is printed later shows when the port says so.
  s.ctx.togglePlay();
  s.d.advance(0.1);
  vtest::print(s.port.store, 0, 1, "Lead", 4.0, 4.5);
  s.port.changed();
  s.d.advance(0.1);
  CHECK(stretch() == doctest::Approx(4.5).epsilon(0.02));
}

TEST_CASE("visualizer window: two views share it by a splitter, one of them can be hidden") {
  Stage s;
  s.stereo = true;
  s.song();
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  using View = VisualizerWindow::View;
  auto* stereoToggle = dynamic_cast<Toggle*>(s.d.find("overlay/visualizer/show-stereo"));
  auto* printToggle = dynamic_cast<Toggle*>(s.d.find("overlay/visualizer/show-spectrogram"));
  REQUIRE(stereoToggle != nullptr);
  REQUIRE(printToggle != nullptr);
  w.setShown(View::Stereo, false);
  s.d.tree().layoutNow();
  const int32_t whole = w.print().rect().h;
  w.setShown(View::Stereo, true);
  s.d.tree().layoutNow();
  Widget* image = &w.stereo();
  CHECK(w.shown(View::Stereo));
  CHECK(image->rect().h == 220);
  CHECK(w.print().rect().h < whole - 200);
  // The splitter dragged: remembered.
  const float y = static_cast<float>(image->rect().bottom()) + 2.0f;
  s.d.drag({600.0f, y}, {600.0f, y + 40.0f});
  s.d.tree().layoutNow();
  CHECK(image->rect().h == 260);
  CHECK(s.ctx.viewPrefs().visualizerSplit == 260.0f);
  // Hidden and shown; the last one never goes.
  s.d.click(centre(printToggle->rect()));
  s.d.tree().layoutNow();
  CHECK_FALSE(w.shown(View::Spectrogram));
  CHECK(image->rect().h > 500);
  CHECK_FALSE(s.ctx.viewPrefs().visualizerSpectrogram);
  s.d.click(centre(stereoToggle->rect()));
  s.d.tree().layoutNow();
  CHECK_FALSE(w.shown(View::Stereo));
  CHECK(w.shown(View::Spectrogram));
  CHECK(w.print().rect().h == whole);
  // The next window has them as they were left.
  s.d.click(centre(w.closeButton().rect()));
  s.d.advance(0.1);
  VisualizerWindow& next = s.open();
  CHECK_FALSE(next.shown(View::Stereo));
  next.setShown(View::Stereo, true);
  s.d.tree().layoutNow();
  CHECK(next.splitter().position() == 260.0f);
}

// ---- the stereo image -------------------------------------------------------------------------------------------------------

namespace {

// A tone's analysed column: all its power in one row.
dsp::SourceColumn tone(float hz, float db, float pos, float width, double centre = 0.0) {
  dsp::SourceColumn c;
  const auto row = static_cast<uint32_t>(dsp::sourceRowOf(hz));
  c.power[row] = std::pow(10.0f, 0.1f * db);
  c.side[row] = pos * c.power[row];
  c.width[row / dsp::SourceColumn::kWidthRows] = width;
  c.centre = centre, c.frames = 512.0;
  c.silent = false;
  return vtest::steady(c);
}
// As bright as it is drawn there, untouched. Under 800 Hz the floor is higher, by the spectrogram's part of the range.
float levelAt(float hz, float db) {
  constexpr VisualizerResponse r;
  const float k = (kCeilDb - kFloorDb) / (kCeilDb - floorDbAt(hz));
  return StereoPane::curve(1.0f + k * (db + kTiltDb * std::log2(hz / 1000.0f) - r.ceilDb) / (r.ceilDb - r.floorDb), r.contrast);
}

}  // namespace

TEST_CASE("visualizer stereo: pan and frequency to pixels and back") {
  Stage s(1000, 700, 1.5f);
  s.stereo = true;
  s.song();
  const StereoImagePlot m = s.open({0, 0, 660, 460}).stereo().plot();
  const IRect r = findVisualizer(*s.from)->stereo().rect();
  CHECK(m.plot.x0 >= static_cast<float>(r.x));
  CHECK(m.plot.y1 < static_cast<float>(r.bottom()));
  CHECK(m.xOf(0.0f) == doctest::Approx(0.5f * (m.plot.x0 + m.plot.x1)));
  CHECK(m.yOf(20.0f) == doctest::Approx(m.plot.y1));
  CHECK(m.yOf(20000.0f) == doctest::Approx(m.plot.y0));
  for (const float pos : {-1.0f, -0.3f, 0.0f, 0.72f, 1.0f}) CHECK(m.posAt(m.xOf(pos)) == doctest::Approx(pos).epsilon(1e-4));
  for (const float hz : {25.0f, 110.0f, 1000.0f, 15000.0f}) CHECK(m.hzAt(m.yOf(hz)) == doctest::Approx(hz).epsilon(1e-3));
}

TEST_CASE("visualizer stereo: a sound is at its pan, as wide and as bright as it is; silent, it fades with the module's ballistics") {
  Stage s;
  s.stereo = true;
  (void)s.track("Lead", 0xE0B32A);
  (void)s.track("Pad", 0x8499F0);
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  const StereoPane& p = w.stereo();
  s.d.setFrameRate(60.0);
  s.d.advance(0.5);
  CHECK(p.empty() == StereoPane::Empty::NotPrinted);
  CHECK_FALSE(p.moving());
  CHECK(s.port.asked == 0);  // stopped: what is printed, not what sounds
  s.port.live[0] = tone(1000.0f, -40.0f, 0.5f, 0.0f);
  s.port.live[1] = tone(1000.0f, -30.0f, 0.4f, 0.4f);
  s.ctx.play();
  CHECK(p.empty() == StereoPane::Empty::No);
  s.d.advance(3.0);
  CHECK(p.shown(0, 1000.0f).pos == doctest::Approx(0.5f).epsilon(0.01));
  CHECK(p.shown(0, 1000.0f).width == doctest::Approx(0.0f).epsilon(0.01));
  CHECK(p.shown(0, 1000.0f).level == doctest::Approx(levelAt(1000.0f, -40.0f)).epsilon(0.02));
  CHECK(p.shown(1, 1000.0f).pos == doctest::Approx(0.4f).epsilon(0.01));
  CHECK(p.shown(1, 1000.0f).width == doctest::Approx(0.4f).epsilon(0.02));
  CHECK(p.shown(1, 1000.0f).level == doctest::Approx(levelAt(1000.0f, -30.0f)).epsilon(0.02));
  CHECK(p.shown(1, 4000.0f).level == 0.0f);
  // The narrow one lies on the wide one: both are found where they are drawn.
  const StereoImagePlot m = p.plot();
  const float y = m.yOf(1000.0f);
  CHECK(p.sourceAt({m.xOf(0.5f), y}) == std::optional<uint32_t>(0));
  CHECK(p.sourceAt({m.xOf(0.25f), y}) == std::optional<uint32_t>(1));
  CHECK(p.sourceAt({m.xOf(0.75f), y}) == std::optional<uint32_t>(1));
  CHECK_FALSE(p.sourceAt({m.xOf(-0.5f), y}).has_value());
  CHECK_FALSE(p.sourceAt({m.xOf(0.5f), m.yOf(4000.0f)}).has_value());
  // Asked at the readouts' pace, not at the frames'.
  const int asked = s.port.asked;
  s.d.advance(1.0);
  CHECK(s.port.asked - asked <= 2 * 61);
  CHECK(s.port.asked - asked >= 2 * 25);
  // Silent: down by the release (400 ms) from where it was, in dB, and then nothing is drawn any more.
  s.port.live.erase(0);
  s.d.advance(0.1);
  const float db = -140.0f + 100.0f * std::exp(-0.1f / 0.4f);
  CHECK(p.shown(0, 1000.0f).level == doctest::Approx(levelAt(1000.0f, db)).epsilon(0.12));
  CHECK(p.shown(0, 1000.0f).pos == doctest::Approx(0.5f).epsilon(0.01));  // it stays where it was
  s.d.advance(1.5);
  CHECK(p.shown(0, 1000.0f).level == 0.0f);
  CHECK(p.shown(1, 1000.0f).level > 0.8f);
  s.port.live.clear();
  s.d.advance(2.0);
  const uint64_t frames = s.d.framesDrawn();
  s.d.advance(2.0);
  CHECK(s.d.framesDrawn() == frames);
  // Asking costs no spinning loop either (AQ.3). (The spectrogram has a pace of its own: it follows the playhead.)
  w.setShown(VisualizerWindow::View::Spectrogram, false);
  s.d.advance(0.1);
  const TestDriver::Loop loop = s.d.runLoop(1.0);
  CHECK(loop.turns <= 75);
  CHECK(loop.frames == 0);
}

// The user's: "when a sound is really wide and then fades to silence, it keeps that width and then smoothly interpolates from
// that width to mono next time it hears a sound". By the real analyser, a step of it for every frame.
TEST_CASE("visualizer stereo: after a wide sound, staccato mono is drawn mono from its first frame on; after one on the left, on the right") {
  pq::DenormalGuard dg;
  static constexpr double kTones[] = {110.0, 277.0, 700.0, 1500.0, 4000.0, 9000.0};
  struct Result {
    double worst = 0.0;    // the farthest off a hit is drawn, where it is seen
    double settled = 0.0;  // ms from the first hit to the last frame it was over 0.02 off
    int seen = 0;
  };
  // 0.4 s of the first sound, the pause, hits of 30 ms every 80 ms.
  auto run = [](bool fromLeft, double pauseMs, float hitDb, double lowest) {
    Stage s;
    s.stereo = true;
    (void)s.track("Pluck", 0xE0B32A);
    VisualizerWindow& w = s.open({0, 0, 1280, 640});
    s.d.setFrameRate(60.0);
    s.ctx.play();
    dsp::SourceKernel kernel(48000.0);
    dsp::SourceAnalyzer a(kernel);
    std::mt19937 rng(5);
    std::normal_distribution<float> noise(0.0f, 0.2f);
    const double start = 24000.0 + 48.0 * pauseMs;
    std::vector<float> l(800), r(800);
    Result out;
    for (double at = 0.0; at < start + 0.4 * 48000.0; at += 800.0) {
      for (size_t i = 0; i < l.size(); ++i) {
        const double t = at + static_cast<double>(i), hit = std::fmod(t - start, 3840.0);
        float tones = 0.0f;
        for (const double hz : kTones) tones += static_cast<float>(0.1 * std::sin(vtest::kTau * hz * t / 48000.0));
        const float fade = static_cast<float>(std::clamp(std::min(hit, 1440.0 - hit) / 96.0, 0.0, 1.0)) * std::pow(10.0f, 0.05f * hitDb);
        l[i] = r[i] = 0.0f;
        if (t > 4800.0 && t < 24000.0) l[i] = fromLeft ? tones : noise(rng), r[i] = fromLeft ? 0.0f : noise(rng);
        else if (t >= start) l[i] = fromLeft ? 0.0f : fade * tones, r[i] = fade * tones;
      }
      a.push(l.data(), r.data(), 800, [](const dsp::SourceColumn&) {});
      dsp::SourceColumn& now = s.port.live[0];
      a.newest(now);
      s.d.advance(1.0 / 60.0);
      const double ms = (now.centre - start) / 48.0;
      if (now.silent || ms < 0.0) continue;
      for (const double hz : kTones) {
        const auto row = static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(hz)));
        const StereoPane::Shown p = w.stereo().shown(0, static_cast<float>(hz));
        if (hz < lowest || p.level <= 0.0f || now.power[row] + now.power[row + 1] < 1e-7f) continue;
        const double off = fromLeft ? std::fabs(p.pos - 1.0f) : p.width;
        out.worst = std::max(out.worst, off), ++out.seen;
        if (off > 0.02) out.settled = std::max(out.settled, ms);
      }
    }
    return out;
  };
  for (const bool left : {false, true})
    for (const float db : {0.0f, -20.0f}) {
      CAPTURE(left);
      CAPTURE(db);
      const Result longer = run(left, 200.0, db, 50.0), shorter = run(left, 50.0, db, 650.0), lows = run(left, 50.0, db, 50.0), none = run(left, 0.0, db, 50.0);
      CHECK(longer.seen > 20);
      CHECK(shorter.seen > 20);
      CHECK(longer.worst < 0.02);
      CHECK(shorter.worst < 0.02);
      MESSAGE(std::string(left ? "left, then right" : "wide, then mono") << " (" << db << " dB): right within 0.02 " << lows.settled << " ms into hits 50 ms later (under 600 Hz; above at once), "
                                                                             << none.settled << " ms into hits right after it");
      CHECK(lows.settled < 70.0);   // (the lows' window, 128 ms, still holds the end of the first sound)
      CHECK(none.settled < 100.0);  // (it was over 360 ms in every one of these)
    }
}

TEST_CASE("visualizer stereo: a quiet mono sound beside a loud wide one is not drawn wide") {
  Stage s;
  s.stereo = true;
  (void)s.track("Keys", 0xE0B32A);
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.d.setFrameRate(60.0);
  s.ctx.play();
  double at = 0.0;
  for (const float hz : {80.0f, 700.0f, 5000.0f})
    for (const float under : {12.0f, 24.0f}) {
      CAPTURE(hz);
      CAPTURE(under);
      const float up = hz * std::exp2(1.0f / 3.0f);
      dsp::SourceColumn c = tone(hz, -20.0f, -0.5f, 1.0f, at += 512.0);
      const dsp::SourceColumn quiet = tone(up, -20.0f - under, 0.5f, 0.0f);
      for (uint32_t r = 0; r < dsp::SourceColumn::kRows; ++r) c.power[r] += quiet.power[r], c.side[r] += quiet.side[r];
      s.port.live[0] = vtest::steady(c);
      s.d.advance(3.0);
      CHECK(w.stereo().shown(0, hz).width == doctest::Approx(1.0f).epsilon(0.02));
      CHECK(w.stereo().shown(0, hz).pos == doctest::Approx(-0.5f).epsilon(0.02));
      CHECK(w.stereo().shown(0, up).level > 0.0f);
      CHECK(w.stereo().shown(0, up).width < 0.03f);  // (it was 0.45 wide 12 dB under, 0.93 24 dB under)
      CHECK(w.stereo().shown(0, up).pos == doctest::Approx(0.5f).epsilon(0.05));
    }
}

TEST_CASE("visualizer stereo: standing still it is the print at the start marker") {
  Stage s;
  s.stereo = true;
  (void)s.track("Lead", 0xE0B32A);
  (void)s.track("Pad", 0x8499F0);
  constexpr auto kBeat = static_cast<double>(kPpq);
  // The Lead moves from the left to the right after a bar, both rest for the third; then nothing was played.
  s.port.store.write(0, 0.0, 4.0 * kBeat, 1, tone(500.0f, -30.0f, -0.6f, 0.1f));
  s.port.store.write(0, 4.0 * kBeat, 8.0 * kBeat, 1, tone(500.0f, -36.0f, 0.6f, 0.5f));
  s.port.store.write(0, 8.0 * kBeat, 12.0 * kBeat, 1, dsp::SourceColumn{});
  s.port.store.write(1, 0.0, 12.0 * kBeat, 1, dsp::SourceColumn{});
  s.port.store.flush(0);
  s.port.store.flush(1);
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  const StereoPane& p = w.stereo();
  s.bars(w, 0, 6);
  s.d.advance(1.0);
  auto is = [&](float pos, float width, float db) {
    CHECK(p.empty() == StereoPane::Empty::No);
    CHECK(p.shown(0, 500.0f).pos == doctest::Approx(pos).epsilon(0.02));
    CHECK(p.shown(0, 500.0f).width == doctest::Approx(width).epsilon(0.03));
    CHECK(p.shown(0, 500.0f).level == doctest::Approx(levelAt(500.0f, db)).epsilon(0.02));
    CHECK(p.shown(1, 500.0f).level == 0.0f);
  };
  is(-0.6f, 0.1f, -30.0f);
  CHECK_FALSE(p.moving());
  CHECK_FALSE(s.d.tree().needsFrame());
  // A click in the spectrogram: that place, in a moment, and then it stands still.
  const float y = centre(w.print().plotRect()).y;
  s.d.click({w.print().xOfTick(4.0 * kBeat), y});
  REQUIRE(s.ctx.startMarker() == kBar);
  s.d.advance(1.0);
  is(0.6f, 0.5f, -36.0f);
  s.d.leave();
  s.d.advance(0.1);
  const uint64_t frames = s.d.framesDrawn();
  s.port.changed();  // told of nothing new
  s.d.advance(2.0);
  CHECK(s.d.framesDrawn() == frames);
  CHECK_FALSE(p.moving());
  // The track was edited: the print is older. Printed again: it is there at once.
  s.port.list[0].revision = 2;
  s.port.changed();
  s.d.advance(0.5);
  CHECK(p.shown(0, 500.0f).outdated);
  is(0.6f, 0.5f, -36.0f);
  s.port.store.write(0, 4.0 * kBeat, 8.0 * kBeat, 2, tone(500.0f, -24.0f, 0.0f, 0.0f));
  s.port.store.flush(0);
  s.port.changed();
  s.d.advance(1.0);
  CHECK_FALSE(p.shown(0, 500.0f).outdated);
  is(0.0f, 0.0f, -24.0f);
  // Silence, and nothing at all.
  s.ctx.setStartMarker(2 * kBar);
  s.d.advance(1.0);
  CHECK(p.empty() == StereoPane::Empty::Silent);
  CHECK(p.shown(0, 500.0f).level == 0.0f);
  s.ctx.setStartMarker(4 * kBar);
  s.d.advance(0.1);
  CHECK(p.empty() == StereoPane::Empty::NotPrinted);
  // Played from the middle and stopped: back at the marker.
  s.ctx.setStartMarker(0);
  s.d.advance(1.0);
  is(-0.6f, 0.1f, -30.0f);
  s.port.live[0] = tone(500.0f, -30.0f, 0.9f, 0.0f);
  s.ctx.play();
  s.d.advance(2.0);
  is(0.9f, 0.0f, -30.0f);
  s.ctx.setStartMarker(kBar);  // (while it plays: what is heard goes on)
  s.d.advance(0.2);
  is(0.9f, 0.0f, -30.0f);
  s.ctx.togglePlay();
  s.d.advance(1.0);
  is(0.0f, 0.0f, -24.0f);
}

TEST_CASE("visualizer stereo: stopped after everything fell silent, the print at the start marker is drawn") {
  Stage s;
  s.stereo = true;
  (void)s.track("Lead", 0xE0B32A);
  s.port.store.write(0, 0.0, 4.0 * static_cast<double>(kPpq), 1, tone(500.0f, -30.0f, -0.6f, 0.1f));
  s.port.store.flush(0);
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  w.setShown(VisualizerWindow::View::Spectrogram, false);  // (it draws for reasons of its own)
  s.d.setFrameRate(60.0);
  s.d.advance(0.5);
  s.port.live[0] = tone(500.0f, -30.0f, 0.5f, 0.0f);
  s.ctx.play();
  s.d.advance(1.0);
  s.port.live.clear();  // past the end of the song
  s.d.advance(3.0);
  REQUIRE(w.stereo().shown(0, 500.0f).level == 0.0f);
  const uint64_t frames = s.d.framesDrawn();
  s.ctx.togglePlay();
  s.d.advance(1.0);
  CHECK(w.stereo().shown(0, 500.0f).level > 0.8f);
  CHECK(s.d.framesDrawn() > frames);  // (what is shown was painted)
  s.d.advance(1.0);
  CHECK_FALSE(w.stereo().moving());
}

TEST_CASE("visualizer stereo: closed or hidden nothing runs; the names dim it, one alone is alone") {
  Stage s;
  s.stereo = true;
  (void)s.track("Lead", 0xE0B32A);
  (void)s.track("Pad", 0x8499F0);
  s.port.live[0] = tone(1000.0f, -30.0f, 0.5f, 0.0f);
  s.port.live[1] = tone(1000.0f, -30.0f, -0.5f, 0.0f);
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  StereoPane& p = w.stereo();
  s.ctx.play();
  s.d.advance(1.0);
  // One alone: the other is not asked for; both again: it comes from silence.
  s.d.click(centre(w.legend().itemRect(0)));
  int asked = s.port.asked;
  s.d.advance(1.0);
  CHECK(s.port.asked - asked <= 61);
  CHECK(p.shown(0, 1000.0f).level > 0.8f);
  CHECK(p.shown(1, 1000.0f).level == 0.0f);
  s.d.press("Escape");
  s.d.advance(1.0);
  CHECK(p.shown(1, 1000.0f).level > 0.8f);
  // Its switch off: the spectrogram goes on, the image asks for nothing. On again: at once.
  using View = VisualizerWindow::View;
  w.setShown(View::Stereo, false);
  s.d.advance(0.1);
  CHECK_FALSE(p.moving());
  asked = s.port.asked;
  s.d.advance(1.0);
  CHECK(s.port.asked == asked);
  CHECK(s.port.looking);
  w.setShown(View::Stereo, true);
  s.d.advance(0.1);
  CHECK(s.port.asked > asked);
  // Alone in the window, the window hidden while it plays: it finds out, nobody looks; and back.
  w.setShown(View::Spectrogram, false);
  s.d.advance(0.2);
  CHECK(s.port.looking);
  w.setVisible(false);
  s.d.advance(0.5);
  CHECK_FALSE(s.port.looking);
  asked = s.port.asked;
  s.d.advance(1.0);
  CHECK(s.port.asked == asked);
  w.setVisible(true);
  s.d.advance(0.5);
  CHECK(s.port.looking);
  CHECK(s.port.asked > asked);
  s.d.click(centre(w.closeButton().rect()));
  s.d.advance(0.1);
  asked = s.port.asked;
  s.d.advance(1.0);
  CHECK(s.port.asked == asked);
}

TEST_CASE("visualizer stereo: ribbons over each other: at every height the widest first, the vertices of one shared") {
  constexpr uint32_t n = 33;
  // A narrow one, given first; one that is wide at the bottom and narrow at the top; a middling one. The last is silent.
  std::array<std::array<float, n>, 4> half{}, level{};
  std::array<float, n> pos{};
  std::array<Rgba, n> red, green, blue;
  red.fill(rgba(255, 0, 0)), green.fill(rgba(0, 255, 0)), blue.fill(rgba(0, 0, 255));
  for (uint32_t i = 0; i < n; ++i) {
    half[0][i] = 0.1f, half[1][i] = 0.9f - 0.028f * static_cast<float>(i), half[2][i] = 0.5f, half[3][i] = 0.3f;
    level[0][i] = level[1][i] = level[2][i] = 0.5f;
  }
  level[0][0] = level[0][1] = level[0][2] = 0.0f;  // the narrow one begins higher
  const std::array<Rgba, n>* colour[4] = {&red, &green, &blue, &red};
  std::vector<stereo::RibbonStack::Ribbon> ribbons;
  for (size_t k = 0; k < 4; ++k) ribbons.push_back({pos.data(), half[k].data(), level[k].data(), colour[k]->data(), colour[k]->data(), 1.0f});
  StereoImagePlot plot;
  plot.plot = {0.0f, 0.0f, 400.0f, 320.0f};
  DrawList dl;
  dl.reset(400, 320);
  stereo::RibbonStack stack;
  stack.draw(dl, plot, ribbons, n, 1.0f);
  CHECK(stack.quads() == (2 * 32 + 30) * 6);
  REQUIRE(dl.indices().size() == 6 * stack.quads());
  CHECK(dl.vertices().size() == (2 * 33 + 31) * 7);
  // The order of the colours in each strip between two rows.
  std::vector<std::string> strips;
  float at = -1.0f;
  for (size_t q = 0; q < stack.quads(); q += 6) {
    const Vertex& v = dl.vertices()[dl.indices()[6 * q]];
    if (v.pos.y != at) strips.emplace_back(), at = v.pos.y;
    strips.back() += redOf(v.col) != 0 ? 'r' : greenOf(v.col) != 0 ? 'g' : 'b';
  }
  REQUIRE(strips.size() == 32);
  CHECK(strips[0] == "gb");
  CHECK(strips[5] == "gbr");
  CHECK(strips[20] == "bgr");
  CHECK(strips[31] == "brg");
  // Where one takes more than half of the image (the green one, at the bottom) its edge is a line; the others have a halo.
  auto across = [&](Rgba colour, float y) {
    std::vector<uint32_t> a;
    for (const Vertex& v : dl.vertices())
      if (std::fabs(v.pos.y - y) < 0.01f && (v.col | 0xFF000000u) == colour) a.push_back(alphaOf(v.col));
    return a;
  };
  const std::vector<uint32_t> wide = across(green[0], 320.0f), middling = across(blue[0], 320.0f), narrow = across(green[32], 0.0f);
  REQUIRE(wide.size() == 7);
  REQUIRE(middling.size() == 7);
  REQUIRE(narrow.size() == 7);
  CHECK(wide[1] > wide[2] + 30);
  CHECK(wide[5] == wide[1]);
  CHECK(middling[1] < middling[2]);
  CHECK(narrow[1] < narrow[2]);
}

TEST_CASE("visualizer stereo: between a sound at the left and the next one up at the right nothing is drawn") {
  constexpr uint32_t n = 17;
  std::array<float, n> pos{}, half{}, level{};
  std::array<Rgba, n> red;
  red.fill(rgba(255, 0, 0)), half.fill(0.01f), level.fill(0.5f);
  StereoImagePlot plot;
  plot.plot = {0.0f, 0.0f, 400.0f, 320.0f};
  // The most opaque vertex of each row.
  auto draw = [&] {
    const std::array<stereo::RibbonStack::Ribbon, 1> one{{{pos.data(), half.data(), level.data(), red.data(), red.data(), 1.0f}}};
    DrawList dl;
    dl.reset(400, 320);
    stereo::RibbonStack().draw(dl, plot, one, n, 1.0f);
    std::array<uint32_t, n> a{};
    for (const Vertex& v : dl.vertices()) {
      uint32_t& most = a[static_cast<size_t>(std::lround((320.0f - v.pos.y) / 20.0f))];
      most = std::max(most, alphaOf(v.col));
    }
    return a;
  };
  for (uint32_t i = 0; i < n; ++i) pos[i] = i < 7 ? -0.6f : i > 9 ? 0.6f : -0.6f + 0.3f * static_cast<float>(i - 6);
  const std::array<uint32_t, n> jump = draw();
  for (uint32_t i = 0; i < n; ++i) {
    CAPTURE(i);
    if (i < 7 || i > 9) CHECK(jump[i] > 100);  // the two sounds, up to their last rows
    else CHECK(jump[i] < 12);
  }
  // One row alone on the other side is a sound; and one that drifts is as bright as one that stands.
  pos.fill(-0.6f);
  const uint32_t still = draw()[8];
  pos[8] = 0.6f;
  CHECK(draw()[8] == still);
  for (uint32_t i = 0; i < n; ++i) pos[i] = 0.02f * static_cast<float>(i);
  CHECK(draw()[8] == still);
}

// ---- pictures and costs ----------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer goldens") {
  auto check = [](const std::string& name, const Image& img) {
    auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
    if (!ref.ok()) {
      REQUIRE(writePng(name + ".actual.png", img).ok());
      FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
      return;
    }
    CHECK(ui::test::matchesGolden(name, img, *ref));
  };
  {  // The whole song: sources over each other, the Lead's older half faded, the end never printed; loop, marker, playhead.
    Stage s(860, 340);
    REQUIRE(s.d.enableGpu().ok());
    s.song();
    VisualizerWindow& w = s.open({0, 0, 860, 340});
    s.bars(w, 0, 24);
    s.ctx.play();
    s.transport.setPlayheadTick(17 * kBar + kBar / 2);
    s.d.advance(0.3);
    check("visualizer-song", s.picture());
    s.ctx.togglePlay();
    // Close, part of the frequencies, the Vocals pointed at.
    s.bars(w, 13.0, 14.0);
    w.print().setRows(120, 330);
    s.d.move(centre(w.legend().itemRect(5)));
    check("visualizer-close-hover", s.picture());
  }
  {  // Narrow, a group split, at 150 %.
    Stage s(690, 480, 1.5f);
    REQUIRE(s.d.enableGpu().ok());
    s.song();
    VisualizerWindow& w = s.open({0, 0, 460, 320});
    s.bars(w, 8, 12);
    s.d.doubleClick(centre(w.legend().itemRect(0)));
    s.d.leave();
    check("visualizer-split-narrow", s.picture());
  }
  {  // Nothing printed yet.
    Stage s(520, 260);
    REQUIRE(s.d.enableGpu().ok());
    s.song();
    TestVisualizerPort empty;
    empty.list = s.port.list;
    s.ctx.setVisualizerPort(&empty);
    (void)s.open({0, 0, 520, 260});
    check("visualizer-empty", s.picture());
    s.d.tree().setRoot(std::make_unique<Widget>());  // (before its port goes)
  }
  {  // The stereo image, playing: a wide pad under everything, kick and bass both in the middle, a panned lead; then with
     // the Bass pointed at.
    Stage s(760, 320);
    s.stereo = true;
    REQUIRE(s.d.enableGpu().ok());
    struct {
      const char* name;
      uint32_t rgb;
      size_t column;
    } const parts[] = {{"Kick", 0xEF7B7B, 6}, {"Bass", 0x4BB416, 12}, {"Pad", 0x8499F0, 60}, {"Lead", 0xE0B32A, 60}};
    for (const auto& part : parts) {
      (void)s.track(part.name, part.rgb);
      s.port.live[s.port.byName(part.name)->source] = vtest::analysed(part.name).columns[part.column];
    }
    VisualizerWindow& w = s.open({0, 0, 760, 320});
    w.setShown(VisualizerWindow::View::Spectrogram, false);
    s.d.setFrameRate(60.0);
    s.ctx.play();
    s.d.advance(3.0);
    check("visualizer-stereo-playing", s.picture());
    s.d.move(centre(w.legend().itemRect(1)));
    s.d.advance(0.1);
    check("visualizer-stereo-hover", s.picture());
  }
  {  // Standing still: what is printed at the start marker (the Lead's older than its last edit), the pointer on it; both
     // views. And where nothing was printed.
    Stage s(860, 480);
    s.stereo = true;
    REQUIRE(s.d.enableGpu().ok());
    s.song();
    VisualizerWindow& w = s.open({0, 0, 860, 480});
    s.bars(w, 0, 24);
    s.d.setFrameRate(60.0);
    s.d.advance(1.0);
    const StereoImagePlot m = w.stereo().plot();
    s.d.move({m.xOf(0.0f) + 2.0f, m.yOf(100.0f)});
    check("visualizer-stereo-marker", s.picture());
    s.d.leave();
    s.ctx.setStartMarker(22 * kBar);
    s.d.advance(1.0);
    check("visualizer-stereo-empty", s.picture());
  }
}

TEST_CASE("visualizer stereo pictures" * doctest::test_suite("slow")) {
  {
    Stage s(1400, 760);
    s.stereo = true;
    s.song();
    VisualizerWindow& w = s.open({0, 0, 1400, 760});
    s.bars(w, 0, 24);
    auto at = [&](double bar, const std::string& name) {
      s.ctx.setStartMarker(static_cast<Ticks>(bar * static_cast<double>(kBar)));
      s.d.advance(1.0);
      s.save(name);
    };
    at(8.0, "stereo_song");
    at(12.5, "stereo_song_b");
    at(17.0, "stereo_song_c");
    s.d.move(centre(w.legend().itemRect(2)));  // Pad
    s.save("stereo_hover_pad");
    s.d.move({700.0f, 250.0f});
    s.save("stereo_pointer");
    s.d.doubleClick(centre(w.legend().itemRect(0)));
    s.d.leave();
    s.d.advance(1.0);
    s.save("stereo_split");
    s.d.press("Escape");
    at(22.0, "stereo_empty");
  }
  {
    Stage s(1400, 760);
    s.stereo = true;
    s.many(16);
    (void)s.open({0, 0, 1400, 760});
    s.ctx.setStartMarker(kBar);
    s.d.advance(1.0);
    s.save("stereo_sixteen");
  }
}

TEST_CASE("visualizer pictures" * doctest::test_suite("slow")) {
  {
    Stage s(1600, 620);
    s.song();
    VisualizerWindow& w = s.open({0, 0, 1600, 620});
    s.bars(w, 0, 24);
    s.save("song");
    s.bars(w, 8, 12);
    s.save("four_bars");
    s.bars(w, 13.0, 14.0);
    s.save("one_bar");
    w.print().setRows(150, 290);
    s.save("one_bar_mids");
    w.print().setRows(0, kRows);
    s.bars(w, 8, 16);
    s.d.move(centre(w.legend().itemRect(5)));  // Vocals
    s.save("hover_vocals");
    s.d.click(centre(w.legend().itemRect(4)));  // Lead alone: its first half is outdated
    s.d.leave();
    s.save("only_lead");
    s.d.press("Escape");
    s.d.doubleClick(centre(w.legend().itemRect(0)));
    s.d.leave();
    s.save("split_drums");
  }
  {
    Stage s(1600, 620);
    s.many(16);
    VisualizerWindow& w = s.open({0, 0, 1600, 620});
    s.bars(w, 0, 8);
    s.save("sixteen");
  }
  {
    Stage s(420, 420);
    s.song();
    VisualizerWindow& w = s.open({0, 0, 420, 420});
    s.bars(w, 0, 24);
    s.save("narrow");
  }
  {
    Stage s(1400, 520);
    (void)s.open({0, 0, 1400, 520});
    s.save("empty");
    s.track("Lead", 0xE0B32A);
    vtest::print(s.port.store, 0, 1, "Vocal", 0.0, 32.0);
    s.port.changed();
    s.save("one_source");
  }
  {
    Stage s(2560, 700, 1.5f);
    s.song();
    REQUIRE(s.d.enableGpu().ok());
    auto t = loadTheme(themePresetPath("cream-board"));
    REQUIRE(t.ok());
    REQUIRE(s.d.setTheme(std::make_shared<const Theme>(std::move(*t))).ok());
    VisualizerWindow& w = s.open({0, 0, 1706, 466});
    s.bars(w, 4, 24);
    s.ctx.play();
    s.transport.setPlayheadTick(17 * kBar + kBar / 3);
    s.d.advance(0.3);
    s.save("wide_cream");
  }
  {  // Over the app, where it opens the first time.
    FakeTransport transport;
    ViewContext ctx{transport};
    TestDriver d{1600, 1000};
    REQUIRE(d.enableGpu().ok());
    REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
    auto shell = Shell::create(d.tree(), ctx);
    REQUIRE(shell.ok());
    TestVisualizerPort port;
    static constexpr const char* kNames[8] = {"Drums", "Bass", "Pad", "Keys", "Lead", "Vocals", "Texture", "Reverb"};
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track* parent) {
      if (t.kind == doc::TrackKind::Master) return;
      VisualizerSource v;
      v.source = static_cast<uint32_t>(port.list.size());
      v.track = t.id;
      if (parent != nullptr) v.parent = parent->id;
      v.name = t.name;
      v.rgb = t.colour.rgb;
      v.group = t.kind == doc::TrackKind::Group;
      v.isReturn = t.kind == doc::TrackKind::Return;
      vtest::print(port.store, v.source, 1, kNames[v.source % 8], 0.0, 40.0);
      port.list.push_back(v);
    });
    ctx.setVisualizerPort(&port);
    toggleVisualizer(*d.root(), ctx);
    for (int i = 0; i < 3; ++i) REQUIRE(d.render().ok());
    auto img = d.render();
    REQUIRE(img.ok());
    REQUIRE(writePng("visualizer_over_app.png", *img).ok());
    d.tree().setRoot(std::make_unique<Widget>());
  }
}

// What it costs (release, offscreen): 16 sources that all sound over 30 s at 2560 × 1440, playing at 144 Hz while the
// writer prints over what is there, then a hover and a colour change; the UI thread's update and paint (the texture's
// copies included, the GPU not).
TEST_CASE("visualizer costs (perf)" * doctest::test_suite("perf")) {
  using Clock = std::chrono::steady_clock;
  const auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
  const auto pct = [](std::vector<double> v, double p) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
  };
  Stage s(2560, 1440);
  REQUIRE(s.d.enableGpu().ok());
  s.many(16);
  VisualizerWindow& w = s.open({0, 0, 2560, 1440});
  s.bars(w, 0, 15);  // 30 s at 120 BPM
  for (int i = 0; i < 6; ++i) REQUIRE(s.d.render().ok());
  auto frame = [&] {
    const double c0 = pq::test::threadCpuUs();
    const auto t0 = Clock::now();
    const bool drew = s.d.step();
    const auto t1 = Clock::now();
    return std::tuple{drew, ms(t1 - t0), (pq::test::threadCpuUs() - c0) / 1000.0};
  };
  // Playing from bar 3.
  s.ctx.setStartMarker(2 * kBar);
  s.ctx.play();
  std::vector<double> wall, cpu, empty;
  constexpr double kFrame = 1.0 / 144.0;
  s.d.setFrameRate(144.0);
  std::vector<const vtest::Analysed*> sound;
  for (int i = 0; i < 16; ++i) {
    static constexpr const char* kNames[8] = {"Kick", "Hats", "Bass", "Pad", "Keys", "Lead", "Vocal", "Snare"};
    sound.push_back(&vtest::analysed(kNames[i % 8]));
  }
  const double step = sound[0]->hop * vtest::kTicksPerFrame;
  auto written = static_cast<int64_t>(2.0 * static_cast<double>(kBar) / step);
  const PrintPicture::Stats before = w.print().picture().stats();
  uint64_t drawn = 0, polls = 0;
  for (int f = 0; f < 144 * 6; ++f) {
    const double seconds = 4.0 + f * kFrame, tick = seconds * vtest::kBpm / 60.0 * static_cast<double>(kPpq);
    s.transport.setPlayheadTick(static_cast<Ticks>(tick));
    const auto upTo = static_cast<int64_t>((tick - 0.129 * vtest::kBpm / 60.0 * static_cast<double>(kPpq)) / step);
    for (; written < upTo; ++written)
      for (uint32_t i = 0; i < 16; ++i)
        s.port.store.write(i, (static_cast<double>(written) - 0.5) * step, (static_cast<double>(written) + 0.5) * step, 1,
                           sound[i]->columns[static_cast<size_t>(written) % sound[i]->columns.size()]);
    s.d.advance(0.0);
    const uint64_t frames = s.d.framesDrawn();
    const double c0 = pq::test::threadCpuUs();
    const auto t0 = Clock::now();
    s.d.advance(kFrame);
    const double took = ms(Clock::now() - t0), c = (pq::test::threadCpuUs() - c0) / 1000.0;
    ++polls;
    if (s.d.framesDrawn() != frames) wall.push_back(took), cpu.push_back(c), ++drawn;
    else empty.push_back(took);
    if (f % 16 == 15) REQUIRE(s.d.render().ok());  // (takes the queued texels along)
  }
  const PrintPicture::Stats after = w.print().picture().stats();
  MESSAGE("playing, 16 sources, 30 s in view: " << drawn << " frames of " << polls << "; UI thread per frame p50 " << pct(wall, 0.5) << " ms, p95 "
                                                << pct(wall, 0.95) << " ms, p99 " << pct(wall, 0.99) << " ms (CPU p50 " << pct(cpu, 0.5) << " ms); a frame without a change "
                                                << pct(empty, 0.5) << " ms; columns composed " << after.columns - before.columns << ", looks at everything "
                                                << after.fullLooks - before.fullLooks);
  s.ctx.togglePlay();
  for (int i = 0; i < 4; ++i) REQUIRE(s.d.render().ok());
  {  // The composing alone, without the texture.
    PrintPicture p;
    std::vector<PrintPicture::Source> all;
    for (uint32_t i = 0; i < 16; ++i) all.push_back({i, 1, {0.75f, 0.15f, 22.0f * static_cast<float>(i)}});
    const PrintPicture::Span view{0.0, w.print().devicePxPerTick(), 0.0f, static_cast<float>(w.print().plotRect().w)};
    std::vector<double> took;
    for (int k = 0; k < 12; ++k) {
      for (size_t i = 0; i < 16; ++i) all[i].dimmed = i != static_cast<size_t>(k);
      p.setSources(all);
      const uint64_t cells = p.stats().cells, columns = p.stats().columns;
      const auto t0 = Clock::now();
      while (p.sync(nullptr, s.port.store, view, PrintPicture::Look::All).more) {}
      took.push_back(ms(Clock::now() - t0));
      if (k == 0) MESSAGE("everything in view: " << p.stats().columns - columns << " columns, " << (p.stats().cells - cells) / 1024 << " k cells");
    }
    MESSAGE("composing alone p50 " << pct(took, 0.5) << " ms");
  }
  // A hover: everything in view recoloured.
  for (const std::string what : {"hover", "recolour"}) {
    std::vector<double> total, longest, frames;
    for (int k = 0; k < 12; ++k) {
      if (what[0] == 'h') {
        s.d.move(centre(w.legend().itemRect(static_cast<size_t>(k % 16))));
      } else {
        s.port.list[2].rgb = k % 2 != 0 ? 0xFF3040 : 0x30FF60;
        s.port.changed();
      }
      double sum = 0.0, most = 0.0, n = 0.0;
      for (int i = 0; i < 12; ++i) {
        const auto [drew, took, c] = frame();
        if (!drew) continue;
        sum += took, most = std::max(most, took), n += 1.0;
      }
      total.push_back(sum), longest.push_back(most), frames.push_back(n);
      REQUIRE(s.d.render().ok());
    }
    MESSAGE(what << ": everything in view composed anew in " << pct(total, 0.5) << " ms (p50) over " << pct(frames, 0.5) << " frames, the longest frame p50 "
                 << pct(longest, 0.5) << " ms, worst " << pct(longest, 0.99) << " ms");
  }
}

// The stereo image's own: everything a frame does in the window with the spectrogram hidden, 16 sources sounding.
TEST_CASE("visualizer stereo costs (perf)" * doctest::test_suite("perf")) {
  using Clock = std::chrono::steady_clock;
  const auto pct = [](std::vector<double> v, double p) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
  };
  static constexpr const char* kNames[8] = {"Kick", "Hats", "Bass", "Pad", "Keys", "Lead", "Vocal", "Snare"};
  for (const bool sounding : {true, false}) {
    Stage s(2560, 1440);
    s.stereo = true;
    REQUIRE(s.d.enableGpu().ok());
    s.many(16);
    VisualizerWindow& w = s.open({0, 0, 2560, 1440});
    w.setShown(VisualizerWindow::View::Spectrogram, false);
    for (int i = 0; i < 4; ++i) REQUIRE(s.d.render().ok());
    constexpr double kFrame = 1.0 / 144.0;
    s.d.setFrameRate(144.0);
    s.ctx.play();
    std::vector<double> wall, cpu, still;
    for (int f = 0; f < 144 * 6; ++f) {
      if (sounding && f % 2 == 0)  // a new column every 14 ms or so, as the service gives them
        for (uint32_t i = 0; i < 16; ++i) {
          const auto& columns = vtest::analysed(kNames[i % 8]).columns;
          s.port.live[i] = columns[static_cast<size_t>(f / 2) % columns.size()];
        }
      s.d.advance(0.0);
      const uint64_t frames = s.d.framesDrawn();
      const double c0 = pq::test::threadCpuUs();
      const auto t0 = Clock::now();
      s.d.advance(kFrame);
      const double took = std::chrono::duration<double, std::milli>(Clock::now() - t0).count(), c = (pq::test::threadCpuUs() - c0) / 1000.0;
      if (s.d.framesDrawn() != frames) wall.push_back(took), cpu.push_back(c);
      else still.push_back(took);
      if (f % 16 == 15) REQUIRE(s.d.render().ok());
    }
    MESSAGE("stereo image, 16 sources " << std::string(sounding ? "sounding" : "silent") << ", 2560 x 1440, 6 s at 144 Hz: " << wall.size() << " frames drawn; UI thread per frame p50 " << pct(wall, 0.5)
                                        << " ms, p95 " << pct(wall, 0.95) << " ms, p99 " << pct(wall, 0.99) << " ms (CPU p50 " << pct(cpu, 0.5) << " ms); a turn that draws nothing p50 "
                                        << pct(still, 0.5) << " ms");
  }
}

TEST_CASE("visualizer entry (VS.1): Ctrl+Alt+V and View > Visualizer open and close it over the shell") {
  FakeTransport transport;
  ViewContext ctx{transport};
  TestVisualizerPort port;
  TestDriver d{1280, 800};
  auto made = Shell::create(d.tree(), ctx);
  REQUIRE_MESSAGE(made.ok(), (made.ok() ? "" : made.error().message));
  std::unique_ptr<Shell> shell = std::move(*made);
  d.tree().layoutNow();
  auto* bar = dynamic_cast<shell::MenuBar*>(d.find("main/menu-bar"));
  REQUIRE(bar != nullptr);
  auto item = [&] {
    for (const MenuItem& m : bar->items(3))
      if (m.action == "view.toggleVisualizer") return m;
    return MenuItem{};
  };
  CHECK(item().label == "Visualizer");
  CHECK(d.press("Ctrl+Alt+V") == KeyResult::Unhandled);  // without a port there is nothing to show
  ctx.setVisualizerPort(&port);
  CHECK(d.press("Ctrl+Alt+V") == KeyResult::Action);
  d.tree().layoutNow();
  CHECK(visualizerOpen(shell->overlay()));
  CHECK(item().checked);
  CHECK(port.looking);
  CHECK(d.press("Ctrl+Alt+V") == KeyResult::Action);
  d.tree().layoutNow();
  CHECK_FALSE(visualizerOpen(shell->overlay()));
  CHECK_FALSE(port.looking);
  CHECK_FALSE(item().checked);
  // By the menu.
  bar->open(3);
  d.tree().layoutNow();
  views::test::clickMenuItem(d, shell->overlay(), "Visualizer");
  d.tree().layoutNow();
  CHECK(visualizerOpen(shell->overlay()));
  CHECK(port.looking);
  d.tree().setRoot(std::make_unique<Widget>());
  shell.reset();
}
