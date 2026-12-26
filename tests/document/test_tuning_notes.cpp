// TW.1 (docs/plans/TW.md 3): the notes through a change of their tuning (doc::TuningNotes).
//   Another number of notes: every Degree note at the nearest pitch (against a brute-force search by Hz: MOS, 3/1, a scale
//   out of order), a pitch that still exists exactly, of two as near the lower. One session: steps do not add up; edits,
//   undo, a retuning and Keep number in between; a drag. The same number: a note keeps its number, one command.
//   Touched and not: take lanes, written identities of a JI group, MIDI clips, Ratio / Cents notes, other tunings, tracks
//   that pick by key, frozen tracks. Every step goes through edit_test::commit: one undo step, undone to the same snapshot.

#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "note_fix.h"
#include "pq/document/clip_mode.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/document/tuning_notes.h"
#include "pq/tuning/edo.h"
#include "pq/tuning/ji.h"
#include "pq/tuning/scala.h"

using namespace note_fix;
using pq::tuning::PitchKind;
using pq::tuning::Rational;

namespace {

TuningDef edo(uint32_t n, const Rational& equave = Rational{2}, double referenceHz = pq::tuning::kDefaultReferenceHz) {
  TuningDef d;
  d.system = pq::tuning::Edo::make(n, equave).value();
  d.referenceHz = referenceHz;
  return d;
}

// The ratios as a scale: its degrees 1 …, the last the equave.
TuningDef scaleOf(const std::vector<Rational>& ratios) {
  pq::tuning::ScalaScale s;
  s.description = "test";
  for (const Rational& r : ratios) s.pitches.push_back(pq::tuning::ScalaPitch::fromRatio(r));
  auto d = makeScaleDef(std::move(s), std::nullopt);
  REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
  return std::move(d).value();
}

// lo … hi over lo: hi / lo is the equave.
TuningDef harmonics(uint32_t lo, uint32_t hi) {
  std::vector<Rational> r = pq::tuning::harmonicSegment(lo, hi);
  r.erase(r.begin());
  return scaleOf(r);
}

double hzOf(const pq::tuning::Tuning& t, const PitchId& p) {
  const NotePitch r = resolvePitch(p, t, TuningId{1});
  REQUIRE(r.hz.has_value());
  return *r.hz;
}

// The pitch of `def` nearest to `hz` (of two as near the lower), by trying every one within some equaves.
double nearestHz(const TuningDef& def, double hz) {
  const pq::tuning::Tuning t = buildTuning(def).value();
  double best = 0.0, dist = std::numeric_limits<double>::infinity();
  for (int32_t e = -12; e <= 12; ++e)
    for (int32_t d = 0; d < static_cast<int32_t>(notesPerEquave(def)); ++d) {
      const double at = hzOf(t, PitchId::fromDegree(d, e));
      const double c = std::abs(centsOf(hz, at));
      if (c < dist - 1e-6 || (c < dist + 1e-6 && at < best)) {
        dist = c;
        best = at;
      }
    }
  return best;
}

struct Fix : BendFix {
  TuningNotes notes;

  // Kick's clip away from the 12-EDO: Bass's clip "N" is the only one in it.
  Fix() { REQUIRE(store.dispatch(SetTrackTuning{kick, TuningAssignment::mainTuning(t31)}).ok()); }

  ops::Edit step(const TuningDef& to, NotesRule rule = NotesRule::KeepPitch) {
    const auto e = notes.change(doc(), t12, to, rule);
    commit(store, e);
    notes.applied(doc());
    CHECK(findTuning(doc(), t12)->def == to);
    return *e;
  }
  // A note per degree, a beat apart.
  void addDegrees(const std::vector<int32_t>& degrees) {
    Ticks at = 0;
    for (const int32_t d : degrees) {
      add(at, PitchId::fromDegree(d));
      at += kPpq;
    }
  }
  std::vector<PitchId> pitches() const {
    std::vector<PitchId> out;
    for (const Note& n : clip().notes) out.push_back(n.pitch);
    return out;
  }
  std::vector<double> allHz() const {
    std::vector<double> out;
    for (const Note& n : clip().notes) out.push_back(hz(n.id));
    return out;
  }
  // Every note is at the pitch of `def` nearest to where it was.
  void checkNearest(const std::vector<double>& was, const TuningDef& def) const {
    const std::vector<double> is = allHz();
    REQUIRE(is.size() == was.size());
    for (size_t i = 0; i < is.size(); ++i) {
      INFO("note " << i);
      CHECK(std::abs(centsOf(nearestHz(def, was[i]), is[i])) < 1e-3);
    }
  }
  void repitch(size_t i, PitchId to) {
    std::vector<Note> all(clip().notes.begin(), clip().notes.end());
    Note n = all.at(i);
    n.pitch = to;
    REQUIRE(store.dispatch(UpdateNotes{ref, {NoteUpdate{keyOf(all[i]), n}}}).ok());
  }
};

const std::vector<int32_t> kChromatic{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};

}  // namespace

TEST_CASE("tuning notes: 12 -> 31 -> 12 is exact; 31 has the nearest pitches, the lower of two as near; the report") {
  Fix f;
  f.addDegrees(kChromatic);
  f.add(12 * kPpq, PitchId::fromDegree(7, -2));
  f.add(13 * kPpq, PitchId::fromDegree(-24));  // (a degree outside its equave: tools may write one)
  const std::vector<PitchId> before = f.pitches();
  const std::vector<double> hz = f.allHz();
  const ClipPtr lead = f.track(f.lead).clips.front().clip;

  const ops::Edit e = f.step(edo(31));
  CHECK(e.tunings == std::vector<TuningId>{f.t12});
  CHECK(e.batch().commands.size() == 2);  // the tuning, the one clip in it
  CHECK(f.track(f.lead).clips.front().clip == lead);  // in 31-EDO: the same object
  f.checkNearest(hz, edo(31));
  std::vector<PitchId> is = f.pitches();
  CHECK(is[4] == PitchId::fromDegree(10));
  CHECK(is[6] == PitchId::fromDegree(15));  // 600 cents: as near to 15 as to 16
  CHECK(is[7] == PitchId::fromDegree(18));
  CHECK(is[12] == PitchId::fromDegree(18, -2));
  CHECK(is[13] == PitchId::fromDegree(0, -2));
  CHECK(f.notes.report().notes == 14);
  CHECK(f.notes.report().moved == 12);  // all but the two at the reference's pitch class
  CHECK(f.notes.report().maxCents == doctest::Approx(600.0 / 31.0));
  CHECK(f.notes.report().shared == 0);

  f.step(edo(12));
  CHECK(f.pitches() == before);
  CHECK(f.notes.report().notes == 14);
  CHECK(f.notes.report().moved == 0);
}

TEST_CASE("tuning notes: 12 -> 5 -> 31 -> 12 in one session does not add up; without the session it does") {
  Fix f;
  f.addDegrees(kChromatic);
  const std::vector<PitchId> before = f.pitches();
  const std::vector<double> hz = f.allHz();
  f.step(edo(5));
  f.checkNearest(hz, edo(5));
  f.step(edo(31));
  f.checkNearest(hz, edo(31));  // from where they began, not from 5
  f.step(edo(12));
  CHECK(f.pitches() == before);

  f.step(edo(5));
  f.notes = TuningNotes{};  // the window closed and opened again
  f.step(edo(12));
  CHECK_FALSE(f.pitches() == before);
}

TEST_CASE("tuning notes: notes that fall together are reported, only where they sound together") {
  Fix f;
  f.add(0, PitchId::fromDegree(4), 2 * kPpq);
  f.add(kPpq, PitchId::fromDegree(5), kPpq);      // 400 and 500 cents: both 480 in 5-EDO, the second while the first sounds
  f.add(2 * kPpq, PitchId::fromDegree(4), kPpq);  // after them
  f.add(2 * kPpq + kPpq / 2, PitchId::fromDegree(4), kPpq);  // it was the same pitch before too
  f.step(edo(5));
  CHECK(f.notes.report().moved == 4);
  CHECK(f.notes.report().maxCents == doctest::Approx(80.0));
  CHECK(f.notes.report().shared == 1);
}

TEST_CASE("tuning notes: the same number of notes keeps the numbers, touches no note and begins a new session") {
  Fix f;
  f.addDegrees(kChromatic);
  const std::vector<PitchId> before = f.pitches();
  const ClipPtr clip = f.track(f.bass).clips.front().clip;
  // Another scale of twelve, a stretched equave, a MOS of twelve.
  std::vector<Rational> twelve;
  for (int64_t k = 13; k <= 24; ++k) twelve.push_back(Rational(k, 12));
  pq::tuning::MosParams m;
  m.n = 12;
  m.generator = 701.0;
  TuningDef mos;
  mos.system = m;
  for (const TuningDef& to : {scaleOf(twelve), mos, edo(12, Rational{3})}) {
    CHECK(f.step(to).batch().commands.size() == 1);
    CHECK(f.track(f.bass).clips.front().clip == clip);
    CHECK(f.notes.report().notes == 0);
  }

  // A retuning within a session: what comes next counts from the retuned notes.
  f.step(edo(12));
  f.step(edo(31));
  const double semitoneUp = pq::tuning::kDefaultReferenceHz * std::exp2(1.0 / 12.0);
  f.step(edo(31, Rational{2}, semitoneUp));
  f.step(edo(12));
  const std::vector<PitchId> after = f.pitches();
  for (size_t i = 0; i < after.size(); ++i)
    CHECK(after[i] == (i == 11 ? PitchId::fromDegree(0, 1) : PitchId::fromDegree(static_cast<int32_t>(i) + 1)));
  CHECK_FALSE(after == before);
}

TEST_CASE("tuning notes: a changed reference pitch counts, the pitches are compared as Hz") {
  Fix f;
  f.addDegrees({0, 3, 7});
  const std::vector<double> hz = f.allHz();
  const TuningDef to = edo(24, Rational{2}, 2.0 * pq::tuning::kDefaultReferenceHz);
  f.step(to);
  f.checkNearest(hz, to);
  CHECK(f.pitches() == std::vector<PitchId>{PitchId::fromDegree(0, -1), PitchId::fromDegree(6, -1), PitchId::fromDegree(14, -1)});
  CHECK(f.notes.report().moved == 0);
}

TEST_CASE("tuning notes: harmonics 8 ... 16 to 8 ... 17 moves no pitch that is still there") {
  Fix f;
  f.step(harmonics(8, 16));  // (no note yet)
  f.addDegrees({0, 1, 2, 3, 4, 5, 6, 7});
  f.add(8 * kPpq, PitchId::fromDegree(0, 1));  // 16/8
  const std::vector<double> hz = f.allHz();
  f.step(harmonics(8, 17));
  const std::vector<double> is = f.allHz();
  for (size_t i = 0; i < hz.size(); ++i) CHECK(std::abs(centsOf(hz[i], is[i])) < 1e-6);
  CHECK(f.pitches().back() == PitchId::fromDegree(8));  // the equave is 17/8 now
  CHECK(f.notes.report().moved == 0);
}

TEST_CASE("tuning notes: an equave of 3/1, a MOS and a scale that is not in pitch order (against trying every pitch)") {
  Fix f;
  f.addDegrees(kChromatic);
  f.add(12 * kPpq, PitchId::fromDegree(5, 1));
  f.add(13 * kPpq, PitchId::fromDegree(10, -2));
  const std::vector<PitchId> before = f.pitches();
  const std::vector<double> hz = f.allHz();
  TuningDef mos;
  mos.system = pq::tuning::MosParams{};  // 7 notes
  for (const TuningDef& to : {edo(13, Rational{3}), scaleOf({Rational(7, 4), Rational(9, 8), Rational(3, 2), Rational(5, 4), Rational(2)}),
                              scaleOf({Rational(5, 2), Rational(9, 8), Rational(9, 8), Rational(2)}), mos}) {
    f.step(to);
    f.checkNearest(hz, to);
  }
  // Two degrees at one pitch: the first of them (9/8 is degree 2 and 3 of the third tuning).
  f.step(scaleOf({Rational(5, 2), Rational(9, 8), Rational(9, 8), Rational(2)}));
  CHECK(f.pitches()[2] == PitchId::fromDegree(2));
  f.step(edo(12));
  CHECK(f.pitches() == before);
}

TEST_CASE("tuning notes: a note edited or drawn in between starts from its new place, the others from where they began") {
  Fix f;
  f.addDegrees({3, 4, 7});
  f.step(edo(5));
  f.repitch(1, PitchId::fromDegree(3));                        // 720 cents
  const Note drawn = f.add(3 * kPpq, PitchId::fromDegree(4));  // 960
  f.step(edo(31));
  CHECK(f.pitches() == std::vector<PitchId>{PitchId::fromDegree(8), PitchId::fromDegree(19), PitchId::fromDegree(18), PitchId::fromDegree(25)});
  f.step(edo(12));
  CHECK(f.pitches() == std::vector<PitchId>{PitchId::fromDegree(3), PitchId::fromDegree(7), PitchId::fromDegree(7), PitchId::fromDegree(10)});
  // Back in the tuning they were edited in, they have the numbers they were given there.
  f.step(edo(5));
  CHECK(f.pitches()[1] == PitchId::fromDegree(3));
  CHECK(f.noteAt(f.clip(), drawn.start).pitch == PitchId::fromDegree(4));
}

TEST_CASE("tuning notes: undo in between begins a new session from what the document holds; redo goes on") {
  Fix f;
  f.addDegrees(kChromatic);
  const std::vector<PitchId> before = f.pitches();
  f.step(edo(31));
  const std::vector<PitchId> in31 = f.pitches();
  f.step(edo(5));
  REQUIRE(f.store.undo());
  REQUIRE(f.store.undo());
  CHECK(f.pitches() == before);
  f.step(edo(31));
  CHECK(f.pitches() == in31);
  f.step(edo(12));
  CHECK(f.pitches() == before);
  // Undone and redone, the document is where the session left it.
  f.step(edo(5));
  REQUIRE(f.store.undo());
  REQUIRE(f.store.redo());
  f.step(edo(12));
  CHECK(f.pitches() == before);
  // A step that was worked out but not dispatched changes nothing.
  REQUIRE(f.notes.change(f.doc(), f.t12, edo(5), NotesRule::KeepPitch).ok());
  f.step(edo(31));
  CHECK(f.pitches() == in31);
}

TEST_CASE("tuning notes: Keep number leaves the notes alone; the next change starts from there") {
  Fix f;
  f.addDegrees({0, 2, 4});
  const std::vector<PitchId> before = f.pitches();
  CHECK(f.step(edo(5), NotesRule::KeepNumber).batch().commands.size() == 1);
  CHECK(f.pitches() == before);
  CHECK(f.notes.report().notes == 0);
  f.step(edo(12));  // 0, 480, 960
  CHECK(f.pitches() == std::vector<PitchId>{PitchId::fromDegree(0), PitchId::fromDegree(5), PitchId::fromDegree(10)});
}

TEST_CASE("tuning notes: a drag — back at its number the notes have the numbers it began with; cancelled; a retuning") {
  Fix f;
  f.addDegrees(kChromatic);
  const std::vector<PitchId> before = f.pitches();
  const auto dragTo = [&](const TuningDef& to) {
    const auto e = f.notes.change(f.doc(), f.t12, to, NotesRule::KeepPitch);
    REQUIRE(e.ok());
    REQUIRE(f.store.dispatch(e->command).ok());
    f.notes.applied(f.doc());
  };
  f.step(edo(31));
  const std::vector<PitchId> in31 = f.pitches();
  const std::vector<double> hz = f.allHz();

  // Through other sizes and a stretch of its own size, cancelled.
  REQUIRE(f.store.beginGesture("drag").ok());
  f.notes.beginGesture(f.doc(), f.t12);
  dragTo(edo(30));
  dragTo(edo(31, Rational{3}));
  CHECK(f.pitches() == in31);
  dragTo(edo(29));
  REQUIRE(f.store.cancelGesture().ok());
  f.notes.cancelGesture();
  CHECK(f.pitches() == in31);
  f.step(edo(12));
  CHECK(f.pitches() == before);  // the session is the one from before the drag

  // Committed at the number it began with, with another equave: a retuning.
  f.step(edo(31));
  const size_t h = f.store.history().cursor();
  REQUIRE(f.store.beginGesture("drag").ok());
  f.notes.beginGesture(f.doc(), f.t12);
  dragTo(edo(17));
  dragTo(edo(31, Rational{3}));
  REQUIRE(f.store.commitGesture().ok());
  f.notes.commitGesture(f.doc());
  CHECK(f.store.history().cursor() == h + 1);
  CHECK(f.pitches() == in31);
  const std::vector<double> stretched = f.allHz();
  CHECK_FALSE(stretched == hz);
  f.step(edo(12));
  f.checkNearest(stretched, edo(12));

  // Committed at another number: the session goes on.
  const std::vector<PitchId> now = f.pitches();
  REQUIRE(f.store.beginGesture("drag").ok());
  f.notes.beginGesture(f.doc(), f.t12);
  dragTo(edo(11));
  dragTo(edo(7));
  REQUIRE(f.store.commitGesture().ok());
  f.notes.commitGesture(f.doc());
  CHECK(f.notes.report().notes == 12);
  f.step(edo(12));
  CHECK(f.pitches() == now);
}

TEST_CASE("tuning notes: take lanes go along, in their place, the audition take still played") {
  Fix f;
  f.addDegrees({0, 4, 7});
  const std::vector<PitchId> before = f.pitches();
  const std::vector<ClipSlot> clips = f.track(f.bass).clips;
  const auto first = ops::addTakeLane(f.doc(), f.store.ids(), f.bass, clips, "One");
  commit(f.store, first);
  commit(f.store, ops::addTakeLane(f.doc(), f.store.ids(), f.bass, clips, "Two"));
  const LaneId two = f.track(f.bass).takes.at(1)->id;
  commit(f.store, ops::setAuditionTake(f.doc(), f.bass, two));
  const std::vector<TakeLanePtr> lanes = f.track(f.bass).takes;
  const auto pitchesOf = [&](size_t lane) {
    std::vector<PitchId> out;
    for (const Note& n : f.track(f.bass).takes.at(lane)->clips.at(0).clip->notes) out.push_back(n.pitch);
    return out;
  };

  f.step(edo(31));
  const std::vector<PitchId> want{PitchId::fromDegree(0), PitchId::fromDegree(10), PitchId::fromDegree(18)};
  CHECK(f.pitches() == want);
  REQUIRE(f.track(f.bass).takes.size() == 2);
  for (size_t i = 0; i < 2; ++i) {
    CHECK(pitchesOf(i) == want);
    CHECK(f.track(f.bass).takes[i]->id == lanes[i]->id);
    CHECK(f.track(f.bass).takes[i]->name == lanes[i]->name);
    CHECK(f.track(f.bass).takes[i]->clips.at(0).id == lanes[i]->clips.at(0).id);
  }
  CHECK(f.track(f.bass).auditionTake == two);
  f.step(edo(12));
  CHECK(f.pitches() == before);
  for (size_t i = 0; i < 2; ++i) CHECK(*f.track(f.bass).takes[i] == *lanes[i]);
  f.roundTrips();
}

TEST_CASE("tuning notes: a JI group keeps its ratios; its anchor and what its members were written as go along") {
  Fix f;
  std::vector<NoteKey> chord;
  for (const int32_t d : {2, 6, 9}) chord.push_back(keyOf(f.add(0, PitchId::fromDegree(d))));
  commit(f.store, ops::tuneToJi(f.doc(), f.store.ids(), f.ref, chord));
  const std::vector<PitchId> tuned = f.pitches();
  const auto written = [&] {
    std::vector<PitchId> out;
    for (const NoteWritten& w : notesWrittenOf(f.clip())) out.push_back(w.written);
    return out;
  };
  const std::vector<PitchId> wrote = written();
  REQUIRE(wrote == std::vector<PitchId>{PitchId::fromDegree(6), PitchId::fromDegree(9)});
  REQUIRE(tuned[0] == PitchId::fromDegree(2));
  REQUIRE(tuned[1].kind() == PitchKind::Ratio);

  f.step(edo(31));
  CHECK(f.pitches()[0] == PitchId::fromDegree(5));
  CHECK(f.pitches()[1] == tuned[1]);
  CHECK(f.pitches()[2] == tuned[2]);
  CHECK(written() == std::vector<PitchId>{PitchId::fromDegree(15), PitchId::fromDegree(23)});
  CHECK(f.notes.report().notes == 1);
  f.step(edo(12));
  CHECK(f.pitches() == tuned);
  CHECK(written() == wrote);
}

TEST_CASE("tuning notes: Ratio and Cents notes, MIDI clips and clips in other tunings are the same objects after") {
  Fix f;
  f.add(0, PitchId::fromRatio(Rational(5, 4)));
  f.add(kPpq, PitchId::fromCents(333.0));
  const ClipPtr free = f.track(f.bass).clips.front().clip;
  const ClipPtr lead = f.track(f.lead).clips.front().clip;
  CHECK(f.step(edo(31)).batch().commands.size() == 1);
  CHECK(f.track(f.bass).clips.front().clip == free);
  CHECK(f.track(f.lead).clips.front().clip == lead);
  f.step(edo(12));

  // Keys.
  Fix g;
  g.addDegrees({0, 4, 7});
  auto midi = ops::convertClipMode(g.doc(), g.ref, NoteClipMode::Midi);
  commit(g.store, midi);
  const ClipPtr keys = g.track(g.bass).clips.front().clip;
  REQUIRE(keys->mode == NoteClipMode::Midi);
  g.step(edo(31));
  CHECK(g.track(g.bass).clips.front().clip == keys);
}

TEST_CASE("tuning notes: tracks that pick by key keep their notes (a drum kit, a Sampler in Slice mode)") {
  Fix f;
  const auto trackWith = [&](std::string_view module, DeviceId& group) {
    const auto made = ops::createTrack(f.doc(), f.store.ids(), TrackKind::Midi, {}, std::string(module));
    REQUIRE(made.ok());
    REQUIRE(f.store.dispatch(made->command).ok());
    const TrackId t = made->tracks.at(0);
    std::vector<DeviceId> heads;
    for (const Device* x : mainPath(f.doc(), *findTrackPtr(f.doc(), t)).blocks) heads.push_back(x->id);
    if (!heads.empty()) {
      const auto gone = ops::deleteDevices(f.doc(), heads);
      REQUIRE(gone.ok());
      REQUIRE(f.store.dispatch(gone->command).ok());
    }
    group = test_blocks::addModule(f.store, t, module, 0);
    IdSource& ids = f.store.ids();
    REQUIRE(f.store.dispatch(AddClip{t, makeClip(ids, 0, kBar, {doctest_fixture::makeNote(ids, 0, 1), doctest_fixture::makeNote(ids, kPpq, 4)})}).ok());
    return t;
  };
  DeviceId kitGroup, samplerGroup;
  const TrackId kit = trackWith("drum_sampler", kitGroup);
  const TrackId sampler = trackWith("sampler", samplerGroup);
  CHECK(picksByKey(f.doc(), f.track(kit)));
  CHECK_FALSE(picksByKey(f.doc(), f.track(sampler)));
  CHECK_FALSE(picksByKey(f.doc(), f.track(f.bass)));
  const auto clipOf = [&](TrackId t) { return f.track(t).clips.front().clip; };
  const ClipPtr drums = clipOf(kit), notes = clipOf(sampler);

  f.step(edo(31));
  CHECK(clipOf(kit) == drums);
  CHECK_FALSE(clipOf(sampler) == notes);  // it plays pitches
  f.step(edo(12));
  CHECK(*clipOf(sampler) == *notes);

  commit(f.store, ops::setMetaSetting(f.doc(), ops::samplerEngineOf(f.doc(), samplerGroup), "", "sampler", "mode", 2.0));  // Slice
  CHECK(picksByKey(f.doc(), f.track(sampler)));
  const ClipPtr slices = clipOf(sampler);
  f.step(edo(31));
  CHECK(clipOf(sampler) == slices);
}

TEST_CASE("tuning notes: a frozen track's notes go along with its tuning; an edit of them is still refused") {
  Fix f;
  f.addDegrees({0, 4, 7});
  const std::vector<PitchId> before = f.pitches();
  const std::vector<ClipSlot> clips = f.track(f.bass).clips;
  commit(f.store, ops::addTakeLane(f.doc(), f.store.ids(), f.bass, clips, "One"));
  REQUIRE(f.store.dispatch(SetTrackFrozen{f.bass, true}).ok());
  f.step(edo(31));
  CHECK(f.pitches()[1] == PitchId::fromDegree(10));
  CHECK(f.track(f.bass).takes.at(0)->clips.at(0).clip->notes.begin()->pitch == PitchId::fromDegree(0));
  CHECK(f.track(f.bass).frozen);
  f.step(edo(12));
  CHECK(f.pitches() == before);

  const Note n = *f.clip().notes.begin();
  Note other = n;
  other.pitch = PitchId::fromDegree(1);
  CHECK_FALSE(f.store.dispatch(UpdateNotes{f.ref, {NoteUpdate{keyOf(n), other}}}).ok());
  // Anything but the degree, beside a change of the tuning.
  other = n;
  other.velocity = 1.0f;
  CHECK_FALSE(f.store.dispatch(Batch{"both", {SetTuningDef{f.t12, edo(5)}, UpdateNotes{f.ref, {NoteUpdate{keyOf(n), other}}}}}).ok());
  other = n;
  other.pitch = PitchId::fromCents(100.0);
  CHECK_FALSE(f.store.dispatch(Batch{"both", {SetTuningDef{f.t12, edo(5)}, UpdateNotes{f.ref, {NoteUpdate{keyOf(n), other}}}}}).ok());
}

TEST_CASE("tuning notes: a tuning that is not there, a definition that does not build") {
  Fix f;
  CHECK_FALSE(f.notes.change(f.doc(), TuningId{999999}, edo(5), NotesRule::KeepPitch).ok());
  TuningDef bad = edo(5);
  bad.referenceHz = -1.0;
  CHECK_FALSE(f.notes.change(f.doc(), f.t12, bad, NotesRule::KeepPitch).ok());
}
