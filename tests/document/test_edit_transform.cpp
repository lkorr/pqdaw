// TF.1: the note transformations (pq/document/edit_transform.h), one by one on a 12-EDO clip: what each makes, that it
// is one undo step, the seeded ones deterministic, pitch moved in tuning steps with identities kept exact, JI members
// keeping their ratio to their anchor. The menu that previews and applies them: tests/views/test_transform_menu.cpp.

#include <doctest/doctest.h>

#include <algorithm>
#include <vector>

#include "note_fix.h"
#include "pq/document/edit_transform.h"

using namespace edit_test;
using note_fix::BendFix;
using pq::kPpq;
using pq::tuning::AnchorKind;
using pq::tuning::PitchId;
using pq::tuning::PitchKind;
using pq::tuning::Rational;

namespace {

constexpr Ticks k16 = kPpq / 4;

struct TFix : BendFix {
  std::vector<Note> chord(std::vector<int32_t> degrees, Ticks start = 0, Ticks length = kPpq) {
    std::vector<Note> out;
    for (const int32_t d : degrees) out.push_back(add(start, PitchId::fromDegree(d), length));
    return out;
  }
  std::vector<Note> notes() const { return {clip().notes.begin(), clip().notes.end()}; }
  // Absolute 12-EDO degrees in clip order.
  std::vector<int32_t> degrees() const {
    std::vector<int32_t> d;
    for (const Note& n : clip().notes) d.push_back(n.pitch.equave() * 12 + n.pitch.degree());
    return d;
  }
  std::vector<Ticks> starts() const {
    std::vector<Ticks> v;
    for (const Note& n : clip().notes) v.push_back(n.start);
    return v;
  }
  std::vector<Ticks> lengths() const {
    std::vector<Ticks> v;
    for (const Note& n : clip().notes) v.push_back(n.length);
    return v;
  }
  std::vector<float> velocities() const {
    std::vector<float> v;
    for (const Note& n : clip().notes) v.push_back(n.velocity);
    return v;
  }
  // Applies t to the whole clip as one undo step (checked) and returns the edit.
  ops::Edit run(const ops::TransformParams& t, const ops::TransformContext& c = {}) {
    auto e = ops::transformNotes(doc(), store.ids(), ref, {}, t, c);
    commit(store, e);  // (checks: one history entry, or none for an edit that changes nothing)
    return *e;
  }
};

ops::TransformParams of(ops::TransformKind k) {
  ops::TransformParams t;
  t.kind = k;
  return t;
}

}  // namespace

TEST_CASE("transform: Arpeggiate — styles, rate, gate, distance in tuning steps, seeded Random, the grid") {
  TFix f;
  f.chord({7, 0, 4});
  ops::TransformParams t = of(ops::TransformKind::Arpeggiate);
  t.arpeggiate.rate = 4;
  const ops::Edit e = f.run(t);
  CHECK(f.degrees() == std::vector<int32_t>{0, 4, 7, 0});
  CHECK(f.starts() == std::vector<Ticks>{0, k16, 2 * k16, 3 * k16});
  CHECK(f.lengths() == std::vector<Ticks>(4, k16));
  CHECK(e.notes.size() == 4);  // the run is the selection
  REQUIRE(f.store.undo());

  t.arpeggiate.style = ops::ArpeggiateParams::Style::UpDown;
  t.arpeggiate.rate = 8;
  f.run(t);
  CHECK(f.degrees() == std::vector<int32_t>{0, 4, 7, 4, 0, 4, 7, 4});
  REQUIRE(f.store.undo());

  // Each pass an octave (12 steps) higher; half-gate notes.
  t.arpeggiate.style = ops::ArpeggiateParams::Style::Up;
  t.arpeggiate.distance = 12;
  t.arpeggiate.gate = 50;
  f.run(t);
  CHECK(f.degrees() == std::vector<int32_t>{0, 4, 7, 12, 16, 19, 24, 28});
  CHECK(f.lengths() == std::vector<Ticks>(8, kPpq / 16));
  for (const Note& n : f.clip().notes) CHECK(n.pitch.kind() == PitchKind::Degree);
  REQUIRE(f.store.undo());

  // Random: the same seed gives the same run, no note twice in a row.
  t.arpeggiate = {};
  t.arpeggiate.style = ops::ArpeggiateParams::Style::Random;
  t.arpeggiate.rate = 16;
  t.arpeggiate.seed = 7;
  f.run(t);
  const std::vector<int32_t> r7 = f.degrees();
  REQUIRE(r7.size() == 16);
  for (size_t i = 1; i < r7.size(); ++i) CHECK(r7[i] != r7[i - 1]);
  REQUIRE(f.store.undo());
  f.run(t);
  CHECK(f.degrees() == r7);
  REQUIRE(f.store.undo());
  t.arpeggiate.seed = 8;
  f.run(t);
  CHECK(f.degrees() != r7);
  REQUIRE(f.store.undo());

  // Rate 0 is the editor's grid; without one it fails.
  t.arpeggiate = {};
  t.arpeggiate.rate = 0;
  CHECK_FALSE(ops::transformNotes(f.doc(), f.store.ids(), f.ref, {}, t).ok());
  const pq::TimeSigMap sigs;
  const pq::Grid g8(pq::GridSpec{pq::GridMode::Fixed, 0, 3, 1, true, false}, sigs, 0.0);  // 1/8
  f.run(t, {&g8, 0});
  CHECK(f.starts() == std::vector<Ticks>{0, kPpq / 2});
}

TEST_CASE("transform: Strum — low to high (or high to low) a 16th apart, ends kept, tension shapes the gaps") {
  TFix f;
  f.chord({4, 0, 7}, kPpq, kPpq);
  ops::TransformParams t = of(ops::TransformKind::Strum);
  t.strum.amount = 100;
  f.run(t);
  for (const Note& n : f.clip().notes) {
    const int32_t d = n.pitch.degree();
    CHECK(n.start == kPpq + (d == 0 ? 0 : d == 4 ? k16 : 2 * k16));
    CHECK(n.start + n.length == 2 * kPpq);
  }
  REQUIRE(f.store.undo());
  t.strum.amount = -100;
  f.run(t);
  for (const Note& n : f.clip().notes) CHECK(n.start == kPpq + (n.pitch.degree() == 7 ? 0 : n.pitch.degree() == 4 ? k16 : 2 * k16));
  REQUIRE(f.store.undo());
  t.strum.amount = 100;
  t.strum.tension = 100;  // x^4: the middle note at 1/16 of the way
  f.run(t);
  for (const Note& n : f.clip().notes)
    if (n.pitch.degree() == 4) CHECK(n.start == kPpq + (2 * k16) / 16);
}

TEST_CASE("transform: Ornament — a flam before each note; grace notes approaching from steps away; chance; never before the clip") {
  TFix f;
  f.add(kPpq, PitchId::fromDegree(4), kPpq);
  f.add(0, PitchId::fromDegree(0), kPpq);  // at the clip's start: nothing fits before it
  ops::TransformParams t = of(ops::TransformKind::Ornament);
  f.run(t);
  REQUIRE(f.clip().notes.size() == 3);
  const Note& flam = *std::next(f.clip().notes.begin());
  CHECK(flam.start == kPpq - k16 / 2);
  CHECK(flam.length == k16 / 2);
  CHECK(flam.pitch == PitchId::fromDegree(4));
  CHECK(flam.velocity == doctest::Approx(70.0f));
  REQUIRE(f.store.undo());

  t.ornament.mode = ops::OrnamentParams::Mode::Grace;
  t.ornament.count = 2;
  t.ornament.pitch = 2;
  t.ornament.position = 100;
  f.run(t);
  CHECK(f.starts() == std::vector<Ticks>{0, kPpq - 2 * k16, kPpq - k16, kPpq});
  CHECK(f.degrees() == std::vector<int32_t>{0, 6, 5, 4});  // two steps above, then one, then the note
  REQUIRE(f.store.undo());

  t.ornament.chance = 0;
  CHECK(f.run(t).empty());
}

TEST_CASE("transform: Recombine — rotate / mirror / shuffle pitch, rhythm, length, velocity; JI members keep theirs") {
  TFix f;
  const int32_t d[] = {0, 2, 4, 7};
  for (int i = 0; i < 4; ++i) {
    Note n = f.add(i * kPpq, PitchId::fromDegree(d[i]), (i + 1) * k16);
    (void)n;
  }
  ops::TransformParams t = of(ops::TransformKind::Recombine);
  f.run(t);  // rotate pitch by one
  CHECK(f.degrees() == std::vector<int32_t>{7, 0, 2, 4});
  REQUIRE(f.store.undo());
  t.recombine.mode = ops::RecombineParams::Mode::Mirror;
  t.recombine.dim = ops::RecombineParams::Dim::Length;
  f.run(t);
  CHECK(f.lengths() == std::vector<Ticks>{4 * k16, 3 * k16, 2 * k16, k16});
  REQUIRE(f.store.undo());
  t.recombine.mode = ops::RecombineParams::Mode::Shuffle;
  t.recombine.dim = ops::RecombineParams::Dim::Pitch;
  t.recombine.seed = 3;
  f.run(t);
  std::vector<int32_t> s3 = f.degrees();
  REQUIRE(f.store.undo());
  f.run(t);
  CHECK(f.degrees() == s3);  // seeded
  std::sort(s3.begin(), s3.end());
  CHECK(s3 == std::vector<int32_t>{0, 2, 4, 7});  // a permutation
  REQUIRE(f.store.undo());
  t.recombine.mode = ops::RecombineParams::Mode::Rotate;
  t.recombine.dim = ops::RecombineParams::Dim::Rhythm;
  t.recombine.rotate = -1;
  f.run(t);
  // Starts rotate one place earlier: degree 0 takes the second start, …, degree 7 the first.
  for (const Note& n : f.clip().notes) {
    const int32_t deg = n.pitch.degree();
    CHECK(n.start == (deg == 0 ? kPpq : deg == 2 ? 2 * kPpq : deg == 4 ? 3 * kPpq : 0));
  }
  REQUIRE(f.store.undo());

  // A JI member (a Ratio on note 0) is left out of a pitch exchange: its ratio to its anchor stays.
  const Note anchor = *f.clip().notes.begin();
  REQUIRE(f.store.dispatch(ops::makeJiGroup(f.doc(), f.store.ids(), f.ref, keyOf(anchor), 4)->command).ok());
  const Note m = f.add(5 * kPpq, PitchId::fromRatio(Rational(5, 4), AnchorKind::Note, anchor.id.value));
  t.recombine = {};
  f.run(t);
  const Note* after = f.clip().notes.findById(m.id);
  REQUIRE(after);
  CHECK(after->pitch == m.pitch);
}

TEST_CASE("transform: Quantize — the grid or a fixed division, amount, ends") {
  TFix f;
  f.add(k16 + 30, PitchId::fromDegree(0), k16 - 50);
  ops::TransformParams t = of(ops::TransformKind::Quantize);
  t.quantize.grid = 4;
  f.run(t);
  CHECK(f.starts() == std::vector<Ticks>{k16});
  CHECK(f.lengths() == std::vector<Ticks>{k16 - 50});
  REQUIRE(f.store.undo());
  t.quantize.amount = 50;
  t.quantize.ends = true;
  f.run(t);
  CHECK(f.starts() == std::vector<Ticks>{k16 + 15});
  CHECK(f.starts()[0] + f.lengths()[0] == 2 * k16 - 10);  // the end 2·k16 − 20 half way to 2·k16
  REQUIRE(f.store.undo());
  t.quantize = {};
  CHECK_FALSE(ops::transformNotes(f.doc(), f.store.ids(), f.ref, {}, t).ok());  // the editor's grid: none
  const pq::TimeSigMap sigs;
  const pq::Grid g16(pq::GridSpec{pq::GridMode::Fixed, 0, 4, 1, true, false}, sigs, 0.0);
  f.run(t, {&g16, 0});
  CHECK(f.starts() == std::vector<Ticks>{k16});
}

TEST_CASE("transform: Span — legato with a gap, staccato, fixed, scaled") {
  TFix f;
  f.add(0, PitchId::fromDegree(0), k16);
  f.add(0, PitchId::fromDegree(4), k16);
  f.add(kPpq, PitchId::fromDegree(7), k16);
  ops::TransformParams t = of(ops::TransformKind::Span);
  f.run(t);
  CHECK(f.lengths() == std::vector<Ticks>{kPpq, kPpq, k16});
  REQUIRE(f.store.undo());
  t.span.gap = 25;
  f.run(t);
  CHECK(f.lengths() == std::vector<Ticks>{3 * k16, 3 * k16, k16});
  REQUIRE(f.store.undo());
  t.span.mode = ops::SpanParams::Mode::Staccato;
  f.run(t);
  CHECK(f.lengths() == std::vector<Ticks>{2 * k16, 2 * k16, k16 / 2});
  REQUIRE(f.store.undo());
  t.span.mode = ops::SpanParams::Mode::Fixed;
  t.span.fixed = 3;
  f.run(t);
  CHECK(f.lengths() == std::vector<Ticks>(3, 3 * k16));
  REQUIRE(f.store.undo());
  t.span.mode = ops::SpanParams::Mode::Scale;
  t.span.scale = 200;
  f.run(t);
  CHECK(f.lengths() == std::vector<Ticks>(3, 2 * k16));
}

TEST_CASE("transform: Connect — passing degrees between line notes on the slots before the next; cents notes on the degree lines") {
  TFix f;
  f.add(0, PitchId::fromDegree(0), kPpq);
  f.add(kPpq, PitchId::fromDegree(4), kPpq);
  ops::TransformParams t = of(ops::TransformKind::Connect);
  f.run(t);  // a 16th rate: three slots, three passing degrees
  CHECK(f.degrees() == std::vector<int32_t>{0, 1, 2, 3, 4});
  CHECK(f.starts() == std::vector<Ticks>{0, k16, 2 * k16, 3 * k16, kPpq});
  CHECK(f.lengths() == std::vector<Ticks>{k16, k16, k16, k16, kPpq});
  REQUIRE(f.store.undo());
  t.connect.rate = 8;  // seven slots: the three passing notes on the last three
  f.run(t);
  CHECK(f.starts() == std::vector<Ticks>{0, 5 * kPpq / 8, 6 * kPpq / 8, 7 * kPpq / 8, kPpq});
  CHECK(f.clip().notes.begin()->length == 5 * kPpq / 8);
  REQUIRE(f.store.undo());
  t.connect.rate = 4;
  t.connect.density = 0;
  CHECK(f.run(t).empty());
}

TEST_CASE("transform: Connect walks a Cents note down the tuning's degree lines") {
  TFix f;
  f.add(0, PitchId::fromCents(400.0), kPpq);
  f.add(kPpq, PitchId::fromCents(0.0), kPpq);
  ops::TransformParams t = of(ops::TransformKind::Connect);
  f.run(t);
  std::vector<double> cents;
  for (const Note& n : f.clip().notes) cents.push_back(n.pitch.cents());
  REQUIRE(cents.size() == 5);
  CHECK(cents[1] == doctest::Approx(300.0));
  CHECK(cents[2] == doctest::Approx(200.0));
  CHECK(cents[3] == doctest::Approx(100.0));
}

TEST_CASE("transform: Velocity — ramp with a curve, seeded random, compress / expand") {
  TFix f;
  for (int i = 0; i < 3; ++i) f.add(i * kPpq, PitchId::fromDegree(i), k16);
  ops::TransformParams t = of(ops::TransformKind::Velocity);
  f.run(t);
  CHECK(f.velocities() == std::vector<float>{40.0f, 80.0f, 120.0f});
  REQUIRE(f.store.undo());
  t.velocity.curve = 50;  // x²
  f.run(t);
  CHECK(f.velocities() == std::vector<float>{40.0f, 60.0f, 120.0f});
  REQUIRE(f.store.undo());
  t.velocity.mode = ops::VelocityParams::Mode::Random;
  f.run(t);
  for (const float v : f.velocities()) CHECK(std::abs(v - 100.0f) <= 20.0f);
  const std::vector<float> r = f.velocities();
  REQUIRE(f.store.undo());
  f.run(t);
  CHECK(f.velocities() == r);
  REQUIRE(f.store.undo());
  f.run(of(ops::TransformKind::Velocity));  // 40, 80, 120 again
  t.velocity.mode = ops::VelocityParams::Mode::Compress;
  t.velocity.amount = 100;
  f.run(t);
  CHECK(f.velocities() == std::vector<float>{80.0f, 80.0f, 80.0f});
  REQUIRE(f.store.undo());
  t.velocity.amount = -50;
  f.run(t);
  CHECK(f.velocities() == std::vector<float>{20.0f, 80.0f, 127.0f});  // 1.5× from the mean, clamped
}

TEST_CASE("transform: Humanize — seeded, within its ranges; zero ranges change nothing") {
  TFix f;
  for (int i = 1; i <= 8; ++i) f.add(i * kPpq, PitchId::fromDegree(i), kPpq / 2);
  const std::vector<Note> before = f.notes();
  ops::TransformParams t = of(ops::TransformKind::Humanize);
  f.run(t);
  const std::vector<Note> once = f.notes();
  bool moved = false;
  for (const Note& n : once) {
    const Note* b = nullptr;
    for (const Note& x : before)
      if (x.id == n.id) b = &x;
    REQUIRE(b);
    CHECK(std::abs(n.start - b->start) <= k16 / 5 + 1);
    CHECK(std::abs(n.velocity - b->velocity) <= 10.0f);
    CHECK(std::abs(n.length - b->length) <= b->length / 10 + 1);
    moved |= n.start != b->start;
  }
  CHECK(moved);
  REQUIRE(f.store.undo());
  f.run(t);
  CHECK(f.notes() == once);
  REQUIRE(f.store.undo());
  t.humanize = {0, 0, 0, 1};
  CHECK(f.run(t).empty());
}

TEST_CASE("transform: Reverse — the notes in reverse time order within the set's span") {
  TFix f;
  f.add(0, PitchId::fromDegree(0), k16);
  f.add(kPpq, PitchId::fromDegree(2), kPpq);
  f.run(of(ops::TransformKind::Reverse));  // span [0, 2 kPpq)
  CHECK(f.degrees() == std::vector<int32_t>{2, 0});
  CHECK(f.starts() == std::vector<Ticks>{0, 2 * kPpq - k16});
}

TEST_CASE("transform: Invert — degrees mirrored, a reference-ratio triad exactly (major → minor), members follow the anchor") {
  TFix f;
  f.chord({0, 4, 7});
  ops::TransformParams t = of(ops::TransformKind::Invert);
  f.run(t);
  std::vector<int32_t> d = f.degrees();
  std::sort(d.begin(), d.end());
  CHECK(d == std::vector<int32_t>{0, 3, 7});
  REQUIRE(f.store.undo());
  t.invert.axis = ops::InvertParams::Axis::Lowest;
  f.run(t);
  d = f.degrees();
  std::sort(d.begin(), d.end());
  CHECK(d == std::vector<int32_t>{-7, -4, 0});
  REQUIRE(f.store.undo());
  for (const Note& n : f.notes()) REQUIRE(f.store.dispatch(RemoveNotes{f.ref, {keyOf(n)}}).ok());

  // 4 : 5 : 6 → 10 : 12 : 15, exact ratios.
  for (const Rational r : {Rational(1), Rational(5, 4), Rational(3, 2)}) f.add(kPpq, PitchId::fromRatio(r));
  t.invert = {};
  f.run(t);
  std::vector<Rational> rs;
  for (const Note& n : f.clip().notes) rs.push_back(n.pitch.ratio());
  std::sort(rs.begin(), rs.end());
  CHECK(rs == std::vector<Rational>{Rational(1), Rational(6, 5), Rational(3, 2)});

  // A JI group: the anchor (degree 0) mirrors with a degree note; the member keeps 5/4 over it.
  TFix g;
  const Note anchor = g.add(0, PitchId::fromDegree(0));
  g.add(0, PitchId::fromDegree(12));
  REQUIRE(g.store.dispatch(ops::makeJiGroup(g.doc(), g.store.ids(), g.ref, keyOf(anchor), 4)->command).ok());
  const Note m = g.add(0, PitchId::fromRatio(Rational(5, 4), AnchorKind::Note, anchor.id.value));
  g.run(t);
  CHECK(g.clip().notes.findById(anchor.id)->pitch == PitchId::fromDegree(0, 1));
  CHECK(g.clip().notes.findById(m.id)->pitch == m.pitch);
  CHECK(g.hz(m.id) == doctest::Approx(g.hz(anchor.id) * 1.25));
}

TEST_CASE("transform: Time ×2 / ×3/2 and transformClips over two clips as one undo step") {
  TFix f;
  f.add(0, PitchId::fromDegree(0), k16);
  f.add(k16, PitchId::fromDegree(1), k16);
  ops::TransformParams t = of(ops::TransformKind::Time);
  f.run(t);
  CHECK(f.starts() == std::vector<Ticks>{0, 2 * k16});
  REQUIRE(f.store.undo());
  t.time = {3, 2};
  f.run(t);
  CHECK(f.starts() == std::vector<Ticks>{0, 3 * k16 / 2});
  REQUIRE(f.store.undo());

  // The lead's clip B (0, 2, 4 at beats 0, 1, 2) and the bass clip, reversed together.
  const ClipRef b{f.lead, f.clipB};
  const ops::TransformTarget targets[] = {{f.ref, {}, 0}, {b, {}, 0}};
  ops::TransformParams rev = of(ops::TransformKind::Reverse);
  const size_t h = f.store.history().cursor();
  auto e = ops::transformClips(f.doc(), f.store.ids(), targets, rev, nullptr);
  REQUIRE(e.ok());
  REQUIRE(f.store.dispatch(e->command).ok());
  CHECK(f.store.history().cursor() == h + 1);
  CHECK(f.degrees() == std::vector<int32_t>{1, 0});
  std::vector<int32_t> bd;
  for (const Note& n : f.Fixture::clip(f.lead, f.clipB).notes) bd.push_back(n.pitch.degree());
  CHECK(bd == std::vector<int32_t>{4, 2, 0});
  REQUIRE(f.store.undo());
  CHECK(f.degrees() == std::vector<int32_t>{0, 1});
}

// ---- TF.2: generators ------------------------------------------------------------------------------------------------

TEST_CASE("generate: Rhythm — a Euclidean pattern over the selection's span on its lowest note, replacing it (or added)") {
  TFix f;
  const Note n = f.add(0, PitchId::fromDegree(2), kPpq);
  const NoteKey sel[] = {keyOf(n)};
  ops::RhythmParams r;
  r.steps = 4;
  r.pulses = 2;
  commit(f.store, ops::rhythmGenerate(f.doc(), f.store.ids(), f.ref, sel, r));
  CHECK(f.starts() == std::vector<Ticks>{0, 2 * k16});  // x . x .
  CHECK(f.degrees() == std::vector<int32_t>{2, 2});
  CHECK(f.lengths() == std::vector<Ticks>{k16 / 2, k16 / 2});
  CHECK(f.velocities() == std::vector<float>{110.0f, 90.0f});  // the turn's first pulse accented
  REQUIRE(f.store.undo());
  commit(f.store, ops::rhythmGenerate(f.doc(), f.store.ids(), f.ref, sel, r, /*replace*/ false));
  CHECK(f.clip().notes.size() == 3);  // the note stays
  REQUIRE(f.store.undo());
  r.steps = 8;
  r.pulses = 3;
  r.rotation = 1;
  r.rate = 8;
  commit(f.store, ops::rhythmGenerate(f.doc(), f.store.ids(), f.ref, sel, r));
  CHECK(f.starts() == std::vector<Ticks>{kPpq / 8, 4 * kPpq / 8, 7 * kPpq / 8});  // the tresillo turned one step later
}

TEST_CASE("generate: nothing selected — the clip's loop brace; Seed is seeded, in its degree range, density 0 / 100") {
  TFix f;
  ops::TransformParams t = of(ops::TransformKind::Seed);
  t.seed.density = 100;
  const ops::Edit e = f.run(t);
  CHECK(f.clip().notes.size() == 16);  // a 16th per slot over the one-bar loop
  CHECK(e.notes.size() == 16);
  for (const int32_t d : f.degrees()) CHECK((d >= 0 && d <= 7));
  for (const Ticks l : f.lengths()) CHECK((l == k16 || l == 2 * k16));
  const std::vector<int32_t> d1 = f.degrees();
  REQUIRE(f.store.undo());
  f.run(t);
  CHECK(f.degrees() == d1);
  REQUIRE(f.store.undo());
  t.seed.seed = 2;
  f.run(t);
  CHECK(f.degrees() != d1);
  REQUIRE(f.store.undo());
  t.seed.density = 0;
  CHECK(f.run(t).empty());
}

TEST_CASE("generate: Stacks — 4:5:6 chords in 12-EDO, walk, seventh, inversion, spread; a MOS stacks its own thirds") {
  TFix f;
  const Note n = f.add(0, PitchId::fromDegree(0), 2 * kPpq);
  const NoteKey sel[] = {keyOf(n)};
  ops::StacksParams s;
  s.walk = 2;
  commit(f.store, ops::stacksGenerate(f.doc(), f.store.ids(), f.ref, sel, s));
  CHECK(f.degrees() == std::vector<int32_t>{0, 4, 7, 2, 6, 9});
  CHECK(f.starts() == std::vector<Ticks>{0, 0, 0, kPpq, kPpq, kPpq});
  REQUIRE(f.store.undo());
  s.walk = 0;
  s.stack = ops::StacksParams::Stack::Seventh;
  s.inversion = 1;
  s.rate = 0;
  CHECK_FALSE(ops::stacksGenerate(f.doc(), f.store.ids(), f.ref, sel, s).ok());  // the grid: none given
  const pq::TimeSigMap sigs;
  const pq::Grid g2(pq::GridSpec{pq::GridMode::Fixed, 0, 1, 1, true, false}, sigs, 0.0);  // 1/2: one chord over 2 beats
  commit(f.store, ops::stacksGenerate(f.doc(), f.store.ids(), f.ref, sel, s, true, {&g2, 0}));
  std::vector<int32_t> d = f.degrees();
  std::sort(d.begin(), d.end());
  CHECK(d == std::vector<int32_t>{4, 7, 10, 12});  // 4:5:6:7, the root up an octave
  REQUIRE(f.store.undo());
  s.inversion = 0;
  s.stack = ops::StacksParams::Stack::Triad;
  s.spread = true;
  s.rate = 0;
  commit(f.store, ops::stacksGenerate(f.doc(), f.store.ids(), f.ref, sel, s, true, {&g2, 0}));
  d = f.degrees();
  std::sort(d.begin(), d.end());
  CHECK(d == std::vector<int32_t>{0, 7, 16});
  REQUIRE(f.store.undo());

  // 5L2s: the scale's own thirds (degrees 0, 2, 4 of the MOS), Degree identities.
  REQUIRE(f.store.dispatch(SetTrackTuning{f.bass, TuningAssignment::mainTuning(f.tMos)}).ok());
  s = {};
  commit(f.store, ops::stacksGenerate(f.doc(), f.store.ids(), f.ref, sel, s));
  std::vector<int32_t> m;
  for (const Note& x : f.clip().notes)
    if (x.start == 0) m.push_back(x.pitch.degree());
  std::sort(m.begin(), m.end());
  CHECK(m == std::vector<int32_t>{0, 2, 4});
}
