#include "pq/tuning/ji_generate.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <span>
#include <system_error>
#include <utility>

#include "pq/tuning/ji.h"

namespace pq::tuning {

namespace {

Error invalid(std::string message) { return Error{ErrorCode::InvalidArgument, std::move(message), {}}; }
Error tooLarge() { return Error{ErrorCode::Overflow, "a ratio of this scale is too large to be kept exact", {}}; }

std::string ratioText(const Rational& r) { return std::to_string(r.num()) + "/" + std::to_string(r.den()); }

std::string notesText(size_t n) { return std::to_string(n) + (n == 1 ? " note" : " notes"); }

// Ratios folded into [1, equave) → sorted, each once, from 1/1 (added if it is not there).
void normalise(std::vector<Rational>& notes) {
  notes.push_back(Rational{1});
  std::sort(notes.begin(), notes.end());
  notes.erase(std::unique(notes.begin(), notes.end()), notes.end());
}

// `notes` ascending from 1/1 and below the equave.
ScalaScale scaleOf(std::span<const Rational> notes, const Rational& equave, std::string description) {
  ScalaScale s;
  s.description = std::move(description);
  s.pitches.reserve(notes.size());
  for (const Rational& r : notes.subspan(1)) s.pitches.push_back(ScalaPitch::fromRatio(r));
  s.pitches.push_back(ScalaPitch::fromRatio(equave));
  return s;
}

Result<ScalaScale> harmonics(const JiHarmonics& p) {
  if (p.from < 1 || p.from > JiHarmonics::kMaxFrom)
    return invalid("the first harmonic must be 1 to " + std::to_string(JiHarmonics::kMaxFrom));
  if (p.to < p.from || p.to > p.from + JiHarmonics::kMaxSpan)
    return invalid("the last harmonic must be " + std::to_string(p.from) + " to " +
                   std::to_string(p.from + JiHarmonics::kMaxSpan));
  std::string name = std::string(p.under ? "Subharmonics " : "Harmonics ") + std::to_string(p.from) + " to " +
                     std::to_string(p.to);
  const uint32_t lo = static_cast<uint32_t>(p.from);
  const uint32_t hi = static_cast<uint32_t>(p.to);
  if (p.repeatAtSpan) {
    if (p.from == p.to) return invalid("a scale cannot repeat at 1/1: the last harmonic must be above the first");
    std::vector<Rational> notes = p.under ? subharmonicSegment(lo, hi) : harmonicSegment(lo, hi);
    const Rational equave = notes.back();
    notes.pop_back();
    return scaleOf(notes, equave, std::move(name) + ", repeating at " + ratioText(equave));
  }
  std::vector<Rational> notes;
  notes.reserve(static_cast<size_t>(hi - lo) + 2);
  for (int64_t h = p.from; h <= p.to; ++h) {
    const std::optional<Rational> r = octaveReduce(p.under ? Rational(p.from, h) : Rational(h, p.from));
    if (!r) return tooLarge();
    notes.push_back(*r);
  }
  normalise(notes);
  return scaleOf(notes, Rational{2}, std::move(name));
}

bool validNotes(int32_t notes) { return notes >= JiPrimodal::kMinNotes && notes <= JiPrimodal::kMaxNotes; }
bool validDenominator(int32_t d) { return d >= JiPrimodal::kMinDenominator && d <= JiPrimodal::kMaxDenominator; }

double leafCents(int32_t h, int32_t denominator) { return cents(Rational(h, denominator)); }

// The rung a leaf above 1/1 belongs to: the nearest, but never the 1/1 at either end.
int32_t rungOf(double leafCentsValue, int32_t notes) {
  const int32_t j = static_cast<int32_t>(std::lround(leafCentsValue * notes / 1200.0));
  return std::clamp(j, 1, notes - 1);
}

Result<ScalaScale> primodal(const JiPrimodal& p) {
  if (!validDenominator(p.denominator))
    return invalid("the denominator must be " + std::to_string(JiPrimodal::kMinDenominator) + " to " +
                   std::to_string(JiPrimodal::kMaxDenominator));
  if (p.notes == JiPrimodal::kAllNotes) {
    if (p.denominator > JiPrimodal::kMaxDenominatorAll)
      return invalid("all notes are possible up to /" + std::to_string(JiPrimodal::kMaxDenominatorAll) +
                     "; above it choose a number of notes");
  } else if (!validNotes(p.notes)) {
    return invalid("the number of notes must be " + std::to_string(JiPrimodal::kMinNotes) + " to " +
                   std::to_string(JiPrimodal::kMaxNotes));
  }
  if (p.primeLimit < 0 || p.primeLimit == 1) return invalid("the largest prime must be 2 or more, or 0 for any");
  std::vector<Rational> notes;
  for (const JiLeaf& l : primodalLeaves(p))
    if (l.picked) notes.emplace_back(l.h, p.denominator);
  std::string name = "Primodal /" + std::to_string(p.denominator) + ", " + notesText(notes.size());
  if (p.primeLimit != 0) name += ", primes up to " + std::to_string(p.primeLimit);
  return scaleOf(notes, Rational{2}, std::move(name));  // leaves ascend from D/D, each h once
}

Result<ScalaScale> fifths(const JiFifths& p) {
  if (p.notes < 1 || p.notes > JiFifths::kMaxNotes)
    return invalid("the number of notes must be 1 to " + std::to_string(JiFifths::kMaxNotes));
  if (p.below < 0 || p.below >= p.notes)
    return invalid("the notes below 1/1 must be 0 to " + std::to_string(p.notes - 1));
  std::vector<Rational> notes;
  notes.reserve(static_cast<size_t>(p.notes) + 1);
  // Folded at every step, so the chain reaches as far as its folded ratios fit.
  const auto stack = [&notes](const Rational& step, int32_t count) {
    Rational at{1};
    for (int32_t i = 0; i < count; ++i) {
      const std::optional<Rational> next = mul(at, step);
      const std::optional<Rational> folded = next ? octaveReduce(*next) : std::nullopt;
      if (!folded) return false;
      at = *folded;
      notes.push_back(at);
    }
    return true;
  };
  if (!stack(Rational(3, 2), p.notes - 1 - p.below) || !stack(Rational(2, 3), p.below)) return tooLarge();
  normalise(notes);
  std::string name = "Pythagorean, " + notesText(notes.size());
  if (p.below > 0) name += ", " + std::to_string(p.below) + " below 1/1";
  return scaleOf(notes, Rational{2}, std::move(name));
}

Result<ScalaScale> fiveLimit(JiFiveLimit which) {
  static constexpr std::array<Rational, 7> kMajor = {Rational(1),    Rational(9, 8), Rational(5, 4), Rational(4, 3),
                                                     Rational(3, 2), Rational(5, 3), Rational(15, 8)};
  static constexpr std::array<Rational, 7> kMinor = {Rational(1),    Rational(9, 8), Rational(6, 5), Rational(4, 3),
                                                     Rational(3, 2), Rational(8, 5), Rational(9, 5)};
  static constexpr std::array<Rational, 12> kChromatic = {
      Rational(1),      Rational(16, 15), Rational(9, 8), Rational(6, 5), Rational(5, 4), Rational(4, 3),
      Rational(45, 32), Rational(3, 2),   Rational(8, 5), Rational(5, 3), Rational(9, 5), Rational(15, 8)};
  switch (which) {
    case JiFiveLimit::Major7: return scaleOf(kMajor, Rational{2}, "5-limit major, 7 notes");
    case JiFiveLimit::Minor7: return scaleOf(kMinor, Rational{2}, "5-limit minor, 7 notes");
    case JiFiveLimit::Chromatic12: return scaleOf(kChromatic, Rational{2}, "5-limit, 12 notes");
  }
  return invalid("unknown 5-limit scale");
}

Result<ScalaScale> diamond(int32_t oddLimit) {
  if (oddLimit < 5 || oddLimit > 13 || oddLimit % 2 == 0) return invalid("the odd limit must be 5, 7, 9, 11 or 13");
  std::vector<Rational> notes;
  for (int32_t a = 1; a <= oddLimit; a += 2)
    for (int32_t b = 1; b <= oddLimit; b += 2) {
      const std::optional<Rational> r = octaveReduce(Rational(a, b));
      if (!r) return tooLarge();
      notes.push_back(*r);
    }
  normalise(notes);
  return scaleOf(notes, Rational{2}, "Tonality diamond, odd limit " + std::to_string(oddLimit));
}

Result<ScalaScale> typedRatios(const JiRatios& p) {
  if (!(p.equave > Rational{1})) return invalid("the interval of repetition must be above 1/1");
  Result<std::vector<Rational>> typed = parseRatioList(p.text);
  if (!typed) return std::move(typed).error();
  std::vector<Rational> notes = std::move(typed).value();
  for (Rational& r : notes) {
    const std::optional<Rational> folded = reduceToEquave(r, p.equave);
    if (!folded) return tooLarge();
    r = *folded;
  }
  normalise(notes);
  std::string name = "Just ratios, " + notesText(notes.size());
  if (p.equave != Rational{2}) name += ", repeating at " + ratioText(p.equave);
  return scaleOf(notes, p.equave, std::move(name));
}

bool isBlank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool isSeparator(char c) { return isBlank(c) || c == ',' || c == ';'; }

// A whole number above 0 that is all of `digits`; `col` is where it stands in the text.
Result<int64_t> wholeNumber(std::string_view digits, size_t col) {
  const SourceLocation at{{}, 1, static_cast<uint32_t>(col)};
  const bool number = !digits.empty() && std::all_of(digits.begin(), digits.end(), [](char c) { return c >= '0' && c <= '9'; });
  if (!number)
    return Error{ErrorCode::Parse,
                 digits.empty() ? std::string("a number is missing (write 5/4 or 4:5:6)")
                                : "\"" + std::string(digits) + "\" is not a whole number (write 5/4 or 4:5:6)",
                 at};
  int64_t v = 0;
  if (std::from_chars(digits.data(), digits.data() + digits.size(), v).ec != std::errc{})
    return Error{ErrorCode::Overflow, "\"" + std::string(digits) + "\" is too large", at};
  if (v == 0) return Error{ErrorCode::Parse, "a ratio cannot have a 0", at};
  return v;
}

Error tooMany(size_t col) {
  return Error{ErrorCode::Parse, "at most " + std::to_string(kMaxJiRatios) + " ratios", SourceLocation{{}, 1, static_cast<uint32_t>(col)}};
}

Result<std::vector<Rational>> parseChord(std::string_view text) {
  std::vector<Rational> out;
  int64_t first = 0;
  size_t start = 0;
  while (true) {
    const size_t colon = std::min(text.find(':', start), text.size());
    size_t a = start, b = colon;
    while (a < b && isBlank(text[a])) ++a;
    while (b > a && isBlank(text[b - 1])) --b;
    if (out.size() == kMaxJiRatios) return tooMany(a + 1);
    const Result<int64_t> v = wholeNumber(text.substr(a, b - a), a + 1);
    if (!v) return v.error();
    if (first == 0) first = *v;
    out.emplace_back(*v, first);
    if (colon == text.size()) return out;
    start = colon + 1;
  }
}

}  // namespace

std::vector<JiLeaf> primodalLeaves(const JiPrimodal& p) {
  std::vector<JiLeaf> leaves;
  const int32_t d = p.denominator;
  if (!validDenominator(d)) return leaves;
  leaves.reserve(static_cast<size_t>(d));
  for (int32_t h = d; h < 2 * d; ++h) {
    JiLeaf l;
    l.h = h;
    l.cents = leafCents(h, d);
    l.prime = static_cast<int32_t>(largestPrimeFactor(static_cast<uint64_t>(h / std::gcd(h, d))));
    leaves.push_back(l);
  }
  const auto allowed = [&p](const JiLeaf& l) { return p.primeLimit == 0 || l.prime <= p.primeLimit; };  // h = D: prime 1
  if (p.notes == JiPrimodal::kAllNotes) {
    for (JiLeaf& l : leaves) l.picked = allowed(l);
    return leaves;
  }
  if (!validNotes(p.notes)) return leaves;

  std::array<bool, static_cast<size_t>(JiPrimodal::kMaxNotes)> filled{};
  const auto take = [&filled](JiLeaf& l, int32_t rung) {
    l.picked = true;
    l.rung = rung;
    filled[static_cast<size_t>(rung)] = true;
  };
  take(leaves.front(), 0);
  for (const int32_t h : p.pins) {
    if (h <= d || h >= 2 * d) continue;
    JiLeaf& l = leaves[static_cast<size_t>(h - d)];
    const int32_t rung = rungOf(l.cents, p.notes);
    if (filled[static_cast<size_t>(rung)]) continue;
    take(l, rung);
    l.pinned = true;
  }
  for (int32_t rung = 1; rung < p.notes; ++rung) {
    if (filled[static_cast<size_t>(rung)]) continue;
    const double aim = rung * 1200.0 / p.notes;
    // Two leaves can be exactly as near (16/12 and 18/12 around 600 cents), which their rounded cents do not show.
    constexpr double kSame = 1e-9;
    JiLeaf* best = nullptr;
    double bestDistance = std::numeric_limits<double>::infinity();
    for (JiLeaf& l : leaves) {
      if (l.cents - aim > bestDistance) break;  // ascending: only farther ones follow
      if (l.picked || !allowed(l)) continue;
      const double distance = std::abs(l.cents - aim);
      if (distance < bestDistance - kSame) {
        best = &l;
        bestDistance = distance;
      }
    }
    if (best) take(*best, rung);
  }
  return leaves;
}

Result<ScalaScale> generateJi(const JiRecipe& recipe) {
  switch (recipe.kind) {
    case JiKind::Harmonics: return harmonics(recipe.harmonics);
    case JiKind::Primodal: return primodal(recipe.primodal);
    case JiKind::Fifths: return fifths(recipe.fifths);
    case JiKind::FiveLimit: return fiveLimit(recipe.fiveLimit);
    case JiKind::Diamond: return diamond(recipe.oddLimit);
    case JiKind::Ratios: return typedRatios(recipe.ratios);
  }
  return invalid("unknown kind of just intonation scale");
}

bool togglePin(JiPrimodal& p, int32_t h) {
  const int32_t d = p.denominator;
  if (!validDenominator(d) || !validNotes(p.notes) || h <= d || h >= 2 * d) return false;
  if (std::erase(p.pins, h) > 0) return true;
  const int32_t rung = rungOf(leafCents(h, d), p.notes);
  std::erase_if(p.pins, [&](int32_t pin) { return pin <= d || pin >= 2 * d || rungOf(leafCents(pin, d), p.notes) == rung; });
  p.pins.insert(std::lower_bound(p.pins.begin(), p.pins.end(), h), h);
  return true;
}

void setDenominator(JiPrimodal& p, int32_t denominator) {
  if (p.denominator == denominator) return;
  p.denominator = denominator;
  p.pins.clear();
}

void setNotes(JiPrimodal& p, int32_t notes) {
  if (p.notes == notes) return;
  p.notes = notes;
  p.pins.clear();
}

Result<std::vector<Rational>> parseRatioList(std::string_view text) {
  if (text.find(':') != std::string_view::npos) return parseChord(text);
  std::vector<Rational> out;
  size_t i = 0;
  while (true) {
    while (i < text.size() && isSeparator(text[i])) ++i;
    if (i == text.size()) break;
    const size_t start = i;
    while (i < text.size() && !isSeparator(text[i])) ++i;
    if (out.size() == kMaxJiRatios) return tooMany(start + 1);
    const std::string_view word = text.substr(start, i - start);
    const size_t slash = word.find('/');
    const Result<int64_t> n = wholeNumber(word.substr(0, slash), start + 1);
    if (!n) return n.error();
    int64_t den = 1;
    if (slash != std::string_view::npos) {
      const Result<int64_t> d = wholeNumber(word.substr(slash + 1), start + slash + 2);
      if (!d) return d.error();
      den = *d;
    }
    out.emplace_back(*n, den);
  }
  if (out.empty())
    return Error{ErrorCode::Parse, "type ratios like 1/1 9/8 5/4, or a chord like 4:5:6:7", SourceLocation{{}, 1, 1}};
  return out;
}

}  // namespace pq::tuning
