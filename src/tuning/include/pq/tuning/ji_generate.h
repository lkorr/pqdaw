#pragma once

// Just intonation scales from a few settings (TW.2a, docs/plans/TW.md section 4): harmonic series segments, primodal sets
// (the overtones h/D of one octave), Pythagorean chains, 5-limit classics, tonality diamonds and typed ratios.
//
// Editing: copy the recipe, change the copy, generateJi(copy). An Error (a setting out of its range, a typing mistake, a
// ratio beyond int64) is a message to show; the old recipe and scale stay. Every call takes microseconds (the largest,
// D 512 with 53 notes, compares about 27 000 numbers), so each step of a drag can make the scale anew.
//
// Ratios are compared exactly, never by their cents. Not RT-safe (allocates).

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/result.h"
#include "pq/tuning/rational.h"
#include "pq/tuning/scala.h"

namespace pq::tuning {

enum class JiKind : uint8_t { Harmonics, Primodal, Fifths, FiveLimit, Diamond, Ratios };

// Harmonics from…to over the lowest (h/from), or under it (from/h). Folded into the octave, or, with repeatAtSpan, as they
// stand and repeating at to/from (under: to/h for h = to…from).
struct JiHarmonics {
  static constexpr int32_t kMaxFrom = 512;
  static constexpr int32_t kMaxSpan = 128;  // to ≤ from + kMaxSpan
  int32_t from = 8;
  int32_t to = 16;
  bool under = false;
  bool repeatAtSpan = false;
  friend bool operator==(const JiHarmonics&, const JiHarmonics&) = default;
};

// The overtones h/D with D ≤ h < 2D: all of them, or the ones nearest to `notes` equal steps of the octave (the rungs).
struct JiPrimodal {
  static constexpr int32_t kMinDenominator = 2;
  static constexpr int32_t kMaxDenominator = 512;
  static constexpr int32_t kMaxDenominatorAll = 128;  // with kAllNotes
  static constexpr int32_t kAllNotes = 0;
  static constexpr int32_t kMinNotes = 2;
  static constexpr int32_t kMaxNotes = 53;
  int32_t denominator = 17;
  int32_t notes = 12;       // kAllNotes, or kMinNotes…kMaxNotes
  int32_t primeLimit = 0;   // the largest prime a leaf may have (JiLeaf::prime); 0: any
  std::vector<int32_t> pins;  // overtones that are always in, ascending, at most one a rung (togglePin); not used by kAllNotes
  friend bool operator==(const JiPrimodal&, const JiPrimodal&) = default;
};

// A chain of 3/2, `below` of its notes under 1/1. int64 holds 39 fifths to either side; more is an Overflow error.
struct JiFifths {
  static constexpr int32_t kMaxNotes = 53;
  int32_t notes = 7;
  int32_t below = 1;  // 0…notes − 1
  friend bool operator==(const JiFifths&, const JiFifths&) = default;
};

enum class JiFiveLimit : uint8_t { Major7, Minor7, Chromatic12 };

struct JiRatios {
  std::string text = "1/1 9/8 5/4 4/3 3/2 5/3 15/8";  // parseRatioList
  Rational equave{2};  // what the ratios are folded into and repeat at (> 1)
  friend bool operator==(const JiRatios&, const JiRatios&) = default;
};

// The chosen kind and the settings of all kinds, so that going back to one finds it as it was left.
struct JiRecipe {
  JiKind kind = JiKind::Harmonics;
  JiHarmonics harmonics;
  JiPrimodal primodal;
  JiFifths fifths;
  JiFiveLimit fiveLimit = JiFiveLimit::Major7;
  int32_t oddLimit = 7;  // Diamond: 5, 7, 9, 11 or 13
  JiRatios ratios;
  friend bool operator==(const JiRecipe&, const JiRecipe&) = default;
};

// One overtone h of a primodal set.
struct JiLeaf {
  int32_t h = 0;
  double cents = 0.0;   // of h/D
  int32_t prime = 1;    // the largest prime factor of h / gcd(h, D); 1 for h = D
  int32_t rung = -1;    // the equal step it stands for (its aim is rung · 1200 / notes cents); −1: none, or kAllNotes
  bool picked = false;  // in the scale
  bool pinned = false;
};

// Every leaf D ≤ h < 2D, ascending. Empty for a denominator out of range; none picked for a number of notes out of range.
// Rung 0 is h = D; pins take their rungs next; then each free rung, upwards, takes the nearest unused leaf whose prime is
// allowed (the lower one of two as near). A rung that finds none stays empty.
std::vector<JiLeaf> primodalLeaves(const JiPrimodal& p);

// The scale of recipe.kind with a one-line description ("Primodal /17, 12 notes"): ascending from the implicit 1/1, each
// ratio once, the equave last. Only the chosen kind's settings are checked. Errors: InvalidArgument, Parse, Overflow.
Result<ScalaScale> generateJi(const JiRecipe& recipe);

// Pins overtone h to its rung in place of the pin there, or frees it. False, and nothing changed: h is 1/1 or no leaf, or
// there are no rungs (kAllNotes).
bool togglePin(JiPrimodal& p, int32_t h);
// These two free the pins, which belong to the rungs of one denominator and one number of notes. The same value again
// changes nothing. generateJi checks the range.
void setDenominator(JiPrimodal& p, int32_t denominator);
void setNotes(JiPrimodal& p, int32_t notes);

// Ratios as typed and in that order, not folded: "1/1 9/8 5/4" (separated by blanks, commas, semicolons or line breaks; a
// whole number n is n/1), or a chord "4:5:6:7", each number over the first. Errors: Parse, or Overflow for a number beyond
// int64; Error::location.col is where in the text (1-based bytes).
inline constexpr size_t kMaxJiRatios = 512;
Result<std::vector<Rational>> parseRatioList(std::string_view text);

}  // namespace pq::tuning
