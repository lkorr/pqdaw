// TW.2a: just intonation scales from a recipe: every kind's exact ratios, the primodal rules (rungs, pins, primes), the
// limits, and what a typed list may hold.

#include <doctest/doctest.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/tuning/ji_generate.h"
#include "pq/tuning/scale_tuning.h"

using namespace pq::tuning;

namespace {

std::string text(const Rational& r) { return std::to_string(r.num()) + "/" + std::to_string(r.den()); }

std::string text(const std::vector<Rational>& v) {
  std::string s;
  for (const Rational& r : v) s += (s.empty() ? "" : " ") + text(r);
  return s;
}

ScalaScale made(const JiRecipe& r) {
  pq::Result<ScalaScale> s = generateJi(r);
  REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
  return std::move(s).value();
}

// "1/1 9/8 5/4 | 2/1": the notes, then what they repeat at.
std::string scaleText(const JiRecipe& r) {
  const ScalaScale s = made(r);
  std::string out = "1/1";
  for (size_t i = 0; i < s.pitches.size(); ++i) {
    REQUIRE(s.pitches[i].kind == ScalaPitch::Kind::Ratio);
    out += (i + 1 == s.pitches.size() ? " | " : " ") + text(s.pitches[i].ratio);
  }
  return out;
}

size_t noteCount(const JiRecipe& r) { return made(r).pitches.size(); }  // 1/1 is implicit, the equave is listed

pq::ErrorCode errorOf(const JiRecipe& r) {
  const pq::Result<ScalaScale> s = generateJi(r);
  REQUIRE_FALSE(s.ok());
  CHECK_FALSE(s.error().message.empty());
  return s.error().code;
}

JiRecipe harmonicsOf(int32_t from, int32_t to, bool under = false, bool repeatAtSpan = false) {
  JiRecipe r;
  r.kind = JiKind::Harmonics;
  r.harmonics = {from, to, under, repeatAtSpan};
  return r;
}

JiRecipe primodalOf(int32_t denominator, int32_t notes, int32_t primeLimit = 0, std::vector<int32_t> pins = {}) {
  JiRecipe r;
  r.kind = JiKind::Primodal;
  r.primodal = {denominator, notes, primeLimit, std::move(pins)};
  return r;
}

JiRecipe fifthsOf(int32_t notes, int32_t below) {
  JiRecipe r;
  r.kind = JiKind::Fifths;
  r.fifths = {notes, below};
  return r;
}

JiRecipe ratiosOf(std::string typed, Rational equave = Rational{2}) {
  JiRecipe r;
  r.kind = JiKind::Ratios;
  r.ratios = {std::move(typed), equave};
  return r;
}

std::vector<int32_t> picked(const JiPrimodal& p) {
  std::vector<int32_t> out;
  for (const JiLeaf& l : primodalLeaves(p))
    if (l.picked) out.push_back(l.h);
  return out;
}

const JiLeaf& leaf(const std::vector<JiLeaf>& leaves, int32_t h) {
  const auto it = std::find_if(leaves.begin(), leaves.end(), [h](const JiLeaf& l) { return l.h == h; });
  REQUIRE(it != leaves.end());
  return *it;
}

using Ints = std::vector<int32_t>;

}  // namespace

TEST_CASE("ji generate: harmonics over and under, folded or repeating at their span") {
  CHECK(scaleText(harmonicsOf(8, 16)) == "1/1 9/8 5/4 11/8 3/2 13/8 7/4 15/8 | 2/1");
  CHECK(scaleText(harmonicsOf(8, 16, true)) == "1/1 16/15 8/7 16/13 4/3 16/11 8/5 16/9 | 2/1");
  CHECK(scaleText(harmonicsOf(4, 7, false, true)) == "1/1 5/4 3/2 | 7/4");
  CHECK(scaleText(harmonicsOf(4, 7, true, true)) == "1/1 7/6 7/5 | 7/4");
  CHECK(scaleText(harmonicsOf(2, 7, false, true)) == "1/1 3/2 2/1 5/2 3/1 | 7/2");  // not folded
  CHECK(scaleText(harmonicsOf(1, 7)) == "1/1 5/4 3/2 7/4 | 2/1");                   // folded, each once
  CHECK(scaleText(harmonicsOf(5, 5)) == "1/1 | 2/1");
  CHECK(made(harmonicsOf(8, 16)).description == "Harmonics 8 to 16");
  CHECK(made(harmonicsOf(8, 12, true, true)).description == "Subharmonics 8 to 12, repeating at 3/2");
  CHECK(noteCount(harmonicsOf(512, 640)) == 129);

  CHECK(errorOf(harmonicsOf(0, 4)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(harmonicsOf(513, 520)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(harmonicsOf(8, 7)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(harmonicsOf(8, 137)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(harmonicsOf(8, 8, false, true)) == pq::ErrorCode::InvalidArgument);  // repeats at 1/1
}

TEST_CASE("ji generate: primodal picks the overtones nearest to equal steps") {
  CHECK(picked(primodalOf(17, 12).primodal) == Ints{17, 18, 19, 20, 21, 23, 24, 25, 27, 29, 30, 32});
  CHECK(scaleText(primodalOf(17, 12)) ==
        "1/1 18/17 19/17 20/17 21/17 23/17 24/17 25/17 27/17 29/17 30/17 32/17 | 2/1");
  CHECK(made(primodalOf(17, 12)).description == "Primodal /17, 12 notes");
  // Primes up to 5; the denominator itself always stays.
  CHECK(picked(primodalOf(17, 12, 5).primodal) == Ints{17, 18, 20, 24, 25, 27, 30, 32});
  CHECK(made(primodalOf(17, 12, 5)).description == "Primodal /17, 8 notes, primes up to 5");
  // Fewer leaves than rungs: every leaf once, the other rungs stay empty.
  CHECK(picked(primodalOf(7, 12).primodal) == Ints{7, 8, 9, 10, 11, 12, 13});
  // 16/12 and 18/12 are exactly as far from 600 cents: the lower one.
  CHECK(picked(primodalOf(12, 2).primodal) == Ints{12, 17});
  CHECK(picked(primodalOf(12, 2, 3).primodal) == Ints{12, 16});

  const std::vector<JiLeaf> leaves = primodalLeaves(primodalOf(12, 12).primodal);
  REQUIRE(leaves.size() == 12);
  CHECK(leaf(leaves, 12).prime == 1);
  CHECK(leaf(leaves, 18).prime == 3);  // 3/2
  CHECK(leaf(leaves, 22).prime == 11);
  CHECK(leaf(leaves, 18).cents == doctest::Approx(701.955).epsilon(1e-6));
}

TEST_CASE("ji generate: primodal with all notes is the harmonics D to 2D") {
  for (const int32_t d : {2, 5, 17, 31, 128}) {
    CAPTURE(d);
    CHECK(made(primodalOf(d, JiPrimodal::kAllNotes)).pitches == made(harmonicsOf(d, 2 * d)).pitches);
  }
  CHECK(picked(primodalOf(17, JiPrimodal::kAllNotes, 5).primodal) == Ints{17, 18, 20, 24, 25, 27, 30, 32});
  for (const JiLeaf& l : primodalLeaves(primodalOf(17, JiPrimodal::kAllNotes).primodal)) CHECK(l.rung == -1);
}

TEST_CASE("ji generate: a pin takes its rung, a second click frees it") {
  JiRecipe r = primodalOf(17, 12, 5);
  JiPrimodal& p = r.primodal;
  p.primeLimit = 0;
  CHECK(togglePin(p, 22));
  CHECK(p.pins == Ints{22});
  CHECK(picked(p) == Ints{17, 18, 19, 20, 22, 23, 24, 25, 27, 29, 30, 32});  // in place of 21
  const std::vector<JiLeaf> leaves = primodalLeaves(p);
  CHECK(leaf(leaves, 22).pinned);
  CHECK(leaf(leaves, 22).rung == 4);
  CHECK_FALSE(leaf(leaves, 23).pinned);
  CHECK(togglePin(p, 21));  // the same rung: it replaces 22
  CHECK(p.pins == Ints{21});
  CHECK(togglePin(p, 21));
  CHECK(p.pins.empty());
  CHECK(picked(p) == Ints{17, 18, 19, 20, 21, 23, 24, 25, 27, 29, 30, 32});

  // A pinned leaf comes in whatever its prime, and no other rung takes it as well.
  p.primeLimit = 5;
  CHECK(togglePin(p, 23));
  CHECK(picked(p) == Ints{17, 18, 20, 23, 24, 25, 27, 30, 32});
  CHECK(noteCount(r) == 9);
  p = primodalOf(17, 12).primodal;

  // Just under the octave: the last rung, never 1/1's.
  CHECK(togglePin(p, 33));
  CHECK(picked(p) == Ints{17, 18, 19, 20, 21, 23, 24, 25, 27, 29, 30, 33});
  p = primodalOf(64, 5).primodal;
  CHECK(togglePin(p, 127));
  CHECK(leaf(primodalLeaves(p), 127).rung == 4);
  CHECK(togglePin(p, 65));  // nearer to 1/1 than to rung 1
  CHECK(leaf(primodalLeaves(p), 65).rung == 1);
  CHECK(p.pins == Ints{65, 127});
  CHECK(picked(p).front() == 64);
  CHECK(picked(p).size() == 5);

  // Not a leaf, 1/1, or no rungs: nothing changes.
  const JiPrimodal before = p;
  CHECK_FALSE(togglePin(p, 64));
  CHECK_FALSE(togglePin(p, 128));
  CHECK_FALSE(togglePin(p, 3));
  CHECK(p == before);
  p = primodalOf(17, JiPrimodal::kAllNotes).primodal;
  CHECK_FALSE(togglePin(p, 22));
}

TEST_CASE("ji generate: a new denominator or number of notes frees the pins") {
  JiPrimodal p = primodalOf(17, 12, 0, {22}).primodal;
  setDenominator(p, 17);
  setNotes(p, 12);
  CHECK(p.pins == Ints{22});  // nothing new
  setNotes(p, 7);
  CHECK(p.notes == 7);
  CHECK(p.pins.empty());
  REQUIRE(togglePin(p, 22));
  setDenominator(p, 23);
  CHECK(p.denominator == 23);
  CHECK(p.pins.empty());
}

TEST_CASE("ji generate: every denominator and number of notes starts at 1/1, ascends and has no doubles") {
  bool good = true;
  for (int32_t d = 2; d <= 64; ++d)
    for (int32_t notes = 2; notes <= 53; ++notes) {
      const JiRecipe r = primodalOf(d, notes);
      const std::vector<int32_t> hs = picked(r.primodal);
      const pq::Result<ScalaScale> s = generateJi(r);
      bool ok = s.ok() && hs.size() == static_cast<size_t>(std::min(d, notes)) && hs.front() == d && hs.back() < 2 * d &&
                s->pitches.size() == hs.size();
      for (size_t i = 1; ok && i < hs.size(); ++i) ok = hs[i] > hs[i - 1] && s->pitches[i - 1].ratio == Rational(hs[i], d);
      if (!ok) {
        CAPTURE(d);
        CAPTURE(notes);
        CHECK(ok);
        good = false;
      }
    }
  CHECK(good);
}

TEST_CASE("ji generate: primodal limits") {
  CHECK(noteCount(primodalOf(512, 53)) == 53);
  CHECK(errorOf(primodalOf(1, 12)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(primodalOf(513, 12)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(primodalOf(17, 1)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(primodalOf(17, 54)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(primodalOf(17, 12, 1)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(primodalOf(129, JiPrimodal::kAllNotes)) == pq::ErrorCode::InvalidArgument);
  CHECK(primodalLeaves(primodalOf(1, 12).primodal).empty());
  CHECK(primodalLeaves(primodalOf(-5, 12).primodal).empty());
  CHECK(picked(primodalOf(17, 54).primodal).empty());
  // Pins no click makes (a file edited by hand): not leaves, 1/1, two of one rung.
  CHECK(picked(primodalOf(17, 12, 0, {-1, 17, 21, 22, 34, 900}).primodal) == picked(primodalOf(17, 12, 0, {21}).primodal));
}

TEST_CASE("ji generate: fifths") {
  CHECK(scaleText(fifthsOf(7, 1)) == "1/1 9/8 81/64 4/3 3/2 27/16 243/128 | 2/1");
  CHECK(scaleText(fifthsOf(5, 0)) == "1/1 9/8 81/64 3/2 27/16 | 2/1");
  CHECK(scaleText(fifthsOf(3, 2)) == "1/1 4/3 16/9 | 2/1");
  CHECK(scaleText(fifthsOf(1, 0)) == "1/1 | 2/1");
  CHECK(made(fifthsOf(7, 1)).description == "Pythagorean, 7 notes, 1 below 1/1");
  // 3^39 is the last power of 3 in int64.
  CHECK(noteCount(fifthsOf(40, 0)) == 40);
  CHECK(noteCount(fifthsOf(40, 39)) == 40);
  CHECK(noteCount(fifthsOf(53, 26)) == 53);
  CHECK(errorOf(fifthsOf(41, 0)) == pq::ErrorCode::Overflow);
  CHECK(errorOf(fifthsOf(41, 40)) == pq::ErrorCode::Overflow);
  CHECK(errorOf(fifthsOf(0, 0)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(fifthsOf(54, 20)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(fifthsOf(7, 7)) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(fifthsOf(7, -1)) == pq::ErrorCode::InvalidArgument);
}

TEST_CASE("ji generate: 5-limit scales and tonality diamonds") {
  JiRecipe r;
  r.kind = JiKind::FiveLimit;
  CHECK(scaleText(r) == "1/1 9/8 5/4 4/3 3/2 5/3 15/8 | 2/1");
  r.fiveLimit = JiFiveLimit::Minor7;
  CHECK(scaleText(r) == "1/1 9/8 6/5 4/3 3/2 8/5 9/5 | 2/1");
  r.fiveLimit = JiFiveLimit::Chromatic12;
  CHECK(scaleText(r) == "1/1 16/15 9/8 6/5 5/4 4/3 45/32 3/2 8/5 5/3 9/5 15/8 | 2/1");

  r.kind = JiKind::Diamond;
  r.oddLimit = 5;
  CHECK(scaleText(r) == "1/1 6/5 5/4 4/3 3/2 8/5 5/3 | 2/1");
  const size_t counts[] = {7, 13, 19, 29, 41};
  for (int32_t i = 0; i < 5; ++i) {
    r.oddLimit = 5 + 2 * i;
    CAPTURE(r.oddLimit);
    CHECK(noteCount(r) == counts[i]);
  }
  for (const int32_t bad : {3, 6, 15, -7}) {
    r.oddLimit = bad;
    CHECK(errorOf(r) == pq::ErrorCode::InvalidArgument);
  }
}

TEST_CASE("ji generate: typed ratios and chords") {
  CHECK(scaleText(ratiosOf("1/1 9/8 5/4")) == "1/1 9/8 5/4 | 2/1");
  CHECK(scaleText(ratiosOf("4:5:6:7")) == "1/1 5/4 3/2 7/4 | 2/1");
  CHECK(scaleText(ratiosOf("3, 10/8; 5/4\n2/1 4/6")) == "1/1 5/4 4/3 3/2 | 2/1");  // folded, sorted, each once, 1/1 added
  CHECK(scaleText(ratiosOf("9/7 7/5 5/3 3", Rational{3})) == "1/1 9/7 7/5 5/3 | 3/1");
  CHECK(errorOf(ratiosOf("3/2", Rational{1})) == pq::ErrorCode::InvalidArgument);
  CHECK(errorOf(ratiosOf("")) == pq::ErrorCode::Parse);
  // What fits as typed need not fit once folded: 1/(2^63 − 1) would be 2^63 / (2^63 − 1).
  CHECK(errorOf(ratiosOf("1/9223372036854775807")) == pq::ErrorCode::Overflow);
}

TEST_CASE("ji generate: parsing a ratio list") {
  const auto parsed = [](std::string_view s) {
    const pq::Result<std::vector<Rational>> r = parseRatioList(s);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return text(*r);
  };
  CHECK(parsed("7/4 3/2, 2 10/8") == "7/4 3/2 2/1 5/4");  // as typed, reduced
  CHECK(parsed(" 10 : 12 : 15 ") == "1/1 6/5 3/2");
  CHECK(parsed("6:5:4") == "1/1 5/6 2/3");

  struct Bad {
    std::string_view typed;
    pq::ErrorCode code;
    uint32_t col;
  };
  for (const Bad& b : {Bad{"", pq::ErrorCode::Parse, 1}, Bad{" ,; ", pq::ErrorCode::Parse, 1},
                       Bad{"1/1 x 5/4", pq::ErrorCode::Parse, 5}, Bad{"1/1 5/", pq::ErrorCode::Parse, 7},
                       Bad{"/4", pq::ErrorCode::Parse, 1}, Bad{"3/2/1", pq::ErrorCode::Parse, 3},
                       Bad{"-3/2", pq::ErrorCode::Parse, 1}, Bad{"1.5", pq::ErrorCode::Parse, 1},
                       Bad{"0/3", pq::ErrorCode::Parse, 1}, Bad{"3/0", pq::ErrorCode::Parse, 3},
                       Bad{"4:5:", pq::ErrorCode::Parse, 5}, Bad{"4:0:6", pq::ErrorCode::Parse, 3},
                       Bad{"4:5/4", pq::ErrorCode::Parse, 3}, Bad{"4:5 6", pq::ErrorCode::Parse, 3},
                       Bad{"3/2 9223372036854775808", pq::ErrorCode::Overflow, 5}}) {
    CAPTURE(std::string(b.typed));
    const pq::Result<std::vector<Rational>> r = parseRatioList(b.typed);
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().code == b.code);
    CHECK(r.error().location.col == b.col);
    CHECK_FALSE(r.error().message.empty());
  }

  std::string many;
  for (size_t i = 0; i < kMaxJiRatios; ++i) many += "3/2 ";
  CHECK(parseRatioList(many).ok());
  CHECK_FALSE(parseRatioList(many + "3/2").ok());
}

TEST_CASE("ji generate: every kind's default makes a scale that can be a tuning") {
  for (const JiKind k : {JiKind::Harmonics, JiKind::Primodal, JiKind::Fifths, JiKind::FiveLimit, JiKind::Diamond, JiKind::Ratios}) {
    JiRecipe r;
    r.kind = k;
    const ScalaScale s = made(r);
    CHECK_FALSE(s.description.empty());
    CHECK(Scale::make(s).ok());
    CHECK(writeScl(s).ok());
  }
}
