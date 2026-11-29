// VP.1: MIDI clip mode (model.h "MIDI clip mode", pq/document/clip_mode.h): Key identities, the mode invariant, Hz ↔ MIDI
// conversion (lossless back, Ratio anchors / JI groups / curves kept), Key resolution through the track's note input map
// (every InputKeyMap, a .kbm, the tuning signal), paste conversion, the file, MIDI import as MIDI clips and export.
#include <doctest/doctest.h>

#include <cmath>
#include <string>
#include <vector>

#include "note_fix.h"
#include "pq/document/clip_mode.h"
#include "pq/document/input_map.h"
#include "pq/document/midi_export.h"
#include "pq/document/midi_file.h"
#include "pq/document/midi_import.h"
#include "pq/document/midi_key.h"

using namespace note_fix;
using pq::tuning::PitchKind;
using pq::tuning::Rational;

static_assert(sizeof(PitchId) == 24);
static_assert(sizeof(Note) == 64);

namespace {

struct ModeFix : BendFix {
  NoteClip clipNow() const { return clip(); }
  NoteClipMode mode() const { return clip().mode; }
  void convert(NoteClipMode to, uint32_t* clamped = nullptr) { commit(store, ops::convertClipMode(doc(), ref, to, clamped)); }
  void input(NoteInputMode m, InputKeyMap k) { REQUIRE(store.dispatch(SetNoteInput{bass, NoteInput{m, k}}).ok()); }
  InputPitchMapPtr map() const {
    auto m = buildInputPitchMap(doc(), bass, track(bass).noteInput, nullptr, &clip());
    REQUIRE(m.ok());
    return *m;
  }
  const Note& byId(NoteId id) const {
    const Note* n = clip().notes.findById(id);
    REQUIRE(n != nullptr);
    return *n;
  }
};

double centsBetween(double a, double b) { return 1200.0 * std::log2(b / a); }

}  // namespace

TEST_CASE("clip mode (VP.1): Key identities — layout, equality, validation, resolution with a key Hz") {
  const PitchId k = PitchId::fromKey(61, -12.5f);
  CHECK(k.kind() == PitchKind::Key);
  CHECK(k.key() == 61);
  CHECK(k.keyOffsetCents() == -12.5f);
  CHECK(k == PitchId::fromKey(61, -12.5f));
  CHECK_FALSE(k == PitchId::fromKey(61));
  CHECK_FALSE(k == PitchId::fromKey(62, -12.5f));
  CHECK_FALSE(PitchId::fromKey(0) == PitchId::fromDegree(0));
  Note n;
  n.id = NoteId{1};
  n.pitch = PitchId::fromKey(127, 3.0f);
  CHECK(validateNote(n).ok());
  n.pitch = PitchId::fromKey(128);
  CHECK_FALSE(validateNote(n).ok());
  n.pitch = PitchId::fromKey(-1);
  CHECK_FALSE(validateNote(n).ok());
  n.pitch = PitchId::fromKey(60, std::nanf(""));
  CHECK_FALSE(validateNote(n).ok());
  // The tuning module resolves a key from the Hz the caller supplies (the document's key map).
  const pq::tuning::Tuning t;
  CHECK_FALSE(pq::tuning::resolveHzDouble(PitchId::fromKey(60), t, {}).has_value());
  pq::tuning::ResolveContext rc;
  rc.keyHz = 440.0;
  CHECK(*pq::tuning::resolveHzDouble(PitchId::fromKey(69, 1200.0f), t, rc) == doctest::Approx(880.0).epsilon(1e-12));
  // A key's MIDI key is its own (never re-derived from the Hz).
  CHECK(midiKeyOf(PitchId::fromKey(33, 45.0f), std::nullopt, 1000.0, DegreeKeyMap(nullptr)) == 33);
}

TEST_CASE("clip mode (VP.1): the invariant — a MIDI clip holds only keys, an Hz clip none; the commands refuse a mix") {
  ModeFix f;
  const Note d = f.add(0, PitchId::fromDegree(2));
  CHECK_FALSE(f.store.dispatch(AddNotes{f.ref, {[&] {
                Note k = d;
                k.id = f.store.ids().note();
                k.pitch = PitchId::fromKey(60);
                return k;
              }()}})
                  .ok());
  f.convert(NoteClipMode::Midi);
  CHECK(f.mode() == NoteClipMode::Midi);
  const Note& k = f.byId(d.id);
  REQUIRE(k.pitch.kind() == PitchKind::Key);
  CHECK(k.pitch.key() == 62);  // 12-EDO, Keys input, the Tuning key map: degree 2 = key 62
  CHECK(k.pitch.keyOffsetCents() == doctest::Approx(0.0).epsilon(1e-6));
  // A degree into the MIDI clip: refused by the command, converted by the builder (a paste / a drawn note).
  Note deg;
  deg.id = f.store.ids().note();
  deg.start = kPpq;
  deg.pitch = PitchId::fromDegree(7);
  CHECK_FALSE(f.store.dispatch(AddNotes{f.ref, {deg}}).ok());
  CHECK_FALSE(f.store.dispatch(MoveNote{f.ref, keyOf(k), 0, PitchId::fromDegree(1)}).ok());
  const ops::Edit e = *ops::addNotes(f.doc(), f.store.ids(), f.ref, std::vector<Note>{deg});
  commit(f.store, e);
  REQUIRE(e.notes.size() == 1);
  CHECK(f.byId(e.notes[0].id).pitch == PitchId::fromKey(67));
  // Up / Down on a key: one key, Shift an octave of 12; the detune kept.
  CHECK(ops::stepPitch(PitchId::fromKey(60, 5.0f), 1, ops::StepUnit::Grid, {}) == PitchId::fromKey(61, 5.0f));
  CHECK(ops::stepPitch(PitchId::fromKey(60), -1, ops::StepUnit::Equave, {}) == PitchId::fromKey(48));
  CHECK_FALSE(ops::stepPitch(PitchId::fromKey(127), 1, ops::StepUnit::Grid, {}).has_value());
  // Converting an already-MIDI clip changes nothing.
  CHECK(ops::convertClipMode(f.doc(), f.ref, NoteClipMode::Midi)->empty());
}

TEST_CASE("clip mode (VP.1): Hz → MIDI → Hz is lossless — Degree, Ratio (reference and note anchored), Cents, a JI group "
          "with a written member and warps, curves and a vibrato; each key sounds at the note's pitch") {
  ModeFix f;
  const Note a = f.add(0, PitchId::fromDegree(4, -1), 4 * kPpq);                          // anchor
  const Note m = f.add(kPpq, PitchId::fromRatio(Rational(3, 2), pq::tuning::AnchorKind::Note, a.id.value), 2 * kPpq);
  const Note r = f.add(2 * kPpq, PitchId::fromRatio(Rational(7, 4)));                        // reference Ratio
  const Note c = f.add(3 * kPpq, PitchId::fromCents(386.3137));                              // Cents
  const Note hi = f.add(4 * kPpq, PitchId::fromDegree(11, 3));                               // high degree
  const Note low = f.add(5 * kPpq, PitchId::fromCents(-8000.0));                             // below key 0
  // JI: a group on the anchor, the member written as a degree, a warp into JI.
  const JiGroupId g = f.store.ids().jiGroup();
  REQUIRE(f.store.dispatch(SetJiGroups{f.ref, {JiGroup{g, a.id, 4, {JiWarp{0, kPpq, GlideShape{}, true}}, true}}}).ok());
  REQUIRE(f.store.dispatch(SetNotesWritten{f.ref, {NoteWritten{m.id, PitchId::fromDegree(7, -1)}}}).ok());
  NoteCurves nc;
  nc.note = r.id;
  nc.pitch = {Breakpoint{0, 0.0f, 0.0f, {}}, Breakpoint{kPpq / 2, 50.0f, 0.0f, {}}};
  nc.vibrato = NoteVibrato{20.0f, 5.0f, NoteVibrato::RateUnit::Hz, 0, 0, 0, 0};
  REQUIRE(f.store.dispatch(SetNoteCurves{f.ref, {nc}}).ok());
  const NoteClip before = f.clipNow();
  const ClipPitches hzBefore = f.pitches(before);

  uint32_t clamped = 99;
  f.convert(NoteClipMode::Midi, &clamped);
  const NoteClip midi = f.clipNow();
  CHECK(midi.mode == NoteClipMode::Midi);
  CHECK(clamped == 1);  // the note below key 0
  CHECK(midi.groups == before.groups);    // kept untouched (shared)
  CHECK(midi.written == before.written);
  CHECK(midi.curves == before.curves);
  REQUIRE(midi.converted);
  CHECK(midi.converted->size() == before.notes.size());
  const ClipPitches hzMidi = f.pitches(midi);
  REQUIRE(hzMidi.notes.size() == hzBefore.notes.size());
  const InputPitchMapPtr map = f.map();
  for (size_t i = 0; i < hzBefore.notes.size(); ++i) {
    const NoteId id = hzBefore.notes[i].note;
    CAPTURE(id.value);
    const Note& k = f.byId(id);
    REQUIRE(k.pitch.kind() == PitchKind::Key);
    REQUIRE(hzMidi.notes[i].hz.has_value());
    // Each key sounds where the note started (the member: its warp state at its start, here JI).
    CHECK(std::fabs(centsBetween(*hzBefore.notes[i].hz, *hzMidi.notes[i].hz)) < 1e-3);
    if (id == low.id) {
      CHECK(k.pitch.key() == 0);
      continue;
    }
    CHECK(std::fabs(k.pitch.keyOffsetCents()) <= 50.0f + 1e-3f);  // the nearest key (12-TET map: within a half step)
    const NoteConverted* w = findNoteConverted(midi, id);
    REQUIRE(w != nullptr);
    CHECK(w->asKey == k.pitch);
  }
  CHECK(f.byId(hi.id).pitch == PitchId::fromKey(60 + 11 + 36));
  CHECK(f.byId(c.id).pitch.key() == 64);
  f.roundTrips();  // mode, keys and the converted table in the file

  f.convert(NoteClipMode::Hz);
  NoteClip back = f.clipNow();
  CHECK(back.mode == NoteClipMode::Hz);
  CHECK_FALSE(back.converted);
  CHECK(back == before);  // every identity exactly as it was, groups / written / curves included
  const ClipPitches hzBack = f.pitches(back);
  for (size_t i = 0; i < hzBefore.notes.size(); ++i) CHECK(*hzBack.notes[i].hz == *hzBefore.notes[i].hz);
  CHECK(hzBack.warped.size() == hzBefore.warped.size());
}

TEST_CASE("clip mode (VP.1): a note edited while MIDI comes back as its key's identity; the others exactly; a member "
          "whose anchor moved keeps its ratio to the moved anchor") {
  ModeFix f;
  const Note a = f.add(0, PitchId::fromDegree(0), 4 * kPpq);
  const Note m = f.add(kPpq, PitchId::fromRatio(Rational(5, 4), pq::tuning::AnchorKind::Note, a.id.value));
  const Note x = f.add(2 * kPpq, PitchId::fromCents(180.0));
  const Note y = f.add(3 * kPpq, PitchId::fromRatio(Rational(3, 2)));
  f.convert(NoteClipMode::Midi);
  // Move the anchor up a key, detune x, leave y alone.
  const Note& ak = f.byId(a.id);
  REQUIRE(f.store.dispatch(MoveNote{f.ref, keyOf(ak), ak.start, PitchId::fromKey(ak.pitch.key() + 1)}).ok());
  const Note& xk = f.byId(x.id);
  REQUIRE(f.store.dispatch(MoveNote{f.ref, keyOf(xk), xk.start, PitchId::fromKey(xk.pitch.key(), 25.0f)}).ok());
  // A new key note drawn while MIDI.
  Note fresh;
  fresh.id = f.store.ids().note();
  fresh.start = 3 * kPpq + kPpq / 2;
  fresh.pitch = PitchId::fromKey(57);
  REQUIRE(f.store.dispatch(AddNotes{f.ref, {fresh}}).ok());
  f.convert(NoteClipMode::Hz);
  CHECK(f.byId(a.id).pitch == PitchId::fromDegree(1));  // Keys input: the key's degree
  CHECK(f.byId(m.id).pitch == m.pitch);                 // original: still 5/4 of its (moved) anchor
  CHECK(f.hz(m.id) == doctest::Approx(f.hz(a.id) * 1.25).epsilon(1e-12));
  CHECK(f.byId(y.id).pitch == y.pitch);
  CHECK(f.byId(fresh.id).pitch == PitchId::fromDegree(9, -1));
  // A detuned degree is frozen at its pitch: key 62 (degree 2) + 25 ¢.
  const Note& xb = f.byId(x.id);
  REQUIRE(xb.pitch.kind() == PitchKind::Cents);
  CHECK(xb.pitch.cents() == doctest::Approx(225.0).epsilon(1e-9));
  // Hz input: an edited key comes back as its frozen Hz.
  f.input(NoteInputMode::Hz, InputKeyMap::Tuning);
  f.convert(NoteClipMode::Midi);
  const Note& yk = f.byId(y.id);
  REQUIRE(f.store.dispatch(MoveNote{f.ref, keyOf(yk), yk.start, PitchId::fromKey(yk.pitch.key() - 12)}).ok());
  f.convert(NoteClipMode::Hz);
  const Note& yb = f.byId(y.id);
  REQUIRE(yb.pitch.kind() == PitchKind::Cents);
  CHECK(yb.pitch.cents() == doctest::Approx(-500.0).epsilon(1e-9));  // key 55 = degree −5
}

TEST_CASE("clip mode (VP.1): every key map — keys sound where the notes were, each on its nearest mapped key; "
          "MIDI → Hz exact") {
  for (const NoteInputMode mode : {NoteInputMode::Keys, NoteInputMode::Hz})
    for (const InputKeyMap km : {InputKeyMap::Tuning, InputKeyMap::Consecutive, InputKeyMap::TwelveTetNearest, InputKeyMap::TwelveTetHz})
      for (const bool scala : {false, true}) {
        CAPTURE(static_cast<int>(mode));
        CAPTURE(static_cast<int>(km));
        CAPTURE(scala);
        ModeFix f;
        if (scala) REQUIRE(f.store.dispatch(SetTrackTuning{f.bass, TuningAssignment::mainTuning(f.tScale)}).ok());
        f.input(mode, km);
        for (int i = 0; i < 12; ++i) f.add(i * kPpq, PitchId::fromCents(-1300.0 + 217.3 * i));
        const NoteClip before = f.clipNow();
        const ClipPitches hzBefore = f.pitches(before);
        f.convert(NoteClipMode::Midi);
        const ClipPitches hzMidi = f.pitches(f.clip());
        const InputPitchMapPtr map = f.map();
        size_t i = 0;
        for (const Note& n : f.clip().notes) {
          CAPTURE(i);
          REQUIRE(n.pitch.kind() == PitchKind::Key);
          REQUIRE(hzMidi.notes[i].hz.has_value());
          CHECK(std::fabs(centsBetween(*hzBefore.notes[i].hz, *hzMidi.notes[i].hz)) < 1e-3);
          // No mapped key is nearer than the chosen one.
          const InputPitch& chosen = map->at(static_cast<uint8_t>(n.pitch.key()));
          REQUIRE(chosen.mapped);
          const double off = std::fabs(centsBetween(chosen.hz, *hzBefore.notes[i].hz));
          for (uint32_t k = 0; k < InputPitchMap::kKeys; ++k)
            if (map->at(static_cast<uint8_t>(k)).mapped)
              CHECK(std::fabs(centsBetween(map->at(static_cast<uint8_t>(k)).hz, *hzBefore.notes[i].hz)) >= off - 1e-9);
          ++i;
        }
        f.convert(NoteClipMode::Hz);
        CHECK(f.clipNow() == before);
      }
}

TEST_CASE("clip mode (VP.1): a Keys-input key follows the tuning signal as a Degree (degree / equave from the map); "
          "an Hz-input key as the frozen Hz the same key plays live") {
  ModeFix f;
  REQUIRE(f.store.dispatch(SetTrackTuning{f.bass, TuningAssignment::mainTuning(f.tMos)}).ok());  // 5L2s: a signal
  f.add(0, PitchId::fromDegree(3, 1));
  f.add(kPpq, PitchId::fromDegree(1));
  f.convert(NoteClipMode::Midi);
  // Detune the second key: it still follows as its key's degree (the offset rides on the static ratio).
  const Note second = f.noteAt(f.clip(), kPpq);
  REQUIRE(f.store.dispatch(MoveNote{f.ref, keyOf(second), kPpq, PitchId::fromKey(second.pitch.key(), 30.0f)}).ok());
  const InputPitchMapPtr map = f.map();
  auto tp = resolveTrackPitches(f.doc(), f.bass);
  REQUIRE(tp.ok());
  const ClipPitches& cp = tp->clips.at(static_cast<size_t>(findClipIndex(f.track(f.bass), f.ref.clip)));
  REQUIRE(cp.notes.size() == 2);
  size_t i = 0;
  for (const Note& n : f.clip().notes) {
    const NotePitch& np = cp.notes[i++];
    const InputPitch& k = map->at(static_cast<uint8_t>(n.pitch.key()));
    CHECK(np.follow == PitchFollow::Degree);
    CHECK(np.signal == f.tMos);
    CHECK(np.degree == k.degree);
    CHECK(np.equave == k.equave);
    CHECK(*np.hz == doctest::Approx(k.hz * std::exp2(n.pitch.keyOffsetCents() / 1200.0)).epsilon(1e-12));
  }
  CHECK(cp.notes[0].degree == 3);
  CHECK(cp.notes[0].equave == 1);
  CHECK(cp.notes[0].keyDegree == doctest::Approx(10.0));  // undetuned: the map's exact absolute degree
  // Hz input: the key's frozen Hz, following as live input's (Reference: it keeps its ratio to the reference).
  f.input(NoteInputMode::Hz, InputKeyMap::Tuning);
  tp = resolveTrackPitches(f.doc(), f.bass);
  REQUIRE(tp.ok());
  const InputPitchMapPtr hzMap = f.map();
  const ClipPitches& cq = tp->clips.at(static_cast<size_t>(findClipIndex(f.track(f.bass), f.ref.clip)));
  const Note& first = *f.clip().notes.begin();
  CHECK(cq.notes[0].follow == hzMap->at(static_cast<uint8_t>(first.pitch.key())).follow);
  CHECK(*cq.notes[0].hz == hzMap->at(static_cast<uint8_t>(first.pitch.key())).hz);
}

TEST_CASE("clip mode (VP.1): paste between modes converts; deleting a note drops its record; a clone re-points the "
          "records; consolidating clips of two modes is refused") {
  ModeFix f;
  const Note a = f.add(0, PitchId::fromDegree(0), 2 * kPpq);
  const Note m = f.add(kPpq, PitchId::fromRatio(Rational(3, 2), pq::tuning::AnchorKind::Note, a.id.value));
  const std::vector<Note> copied = {a, m};
  // A second, MIDI clip on the same track.
  ClipPtr c2 = makeClip(f.store.ids(), 8 * kBar, kBar, {}, "M");
  REQUIRE(f.store.dispatch(AddClip{f.bass, c2}).ok());
  const ClipRef midiRef{f.bass, c2->id};
  commit(f.store, ops::convertClipMode(f.doc(), midiRef, NoteClipMode::Midi));
  const ops::Edit pasted = *ops::addNotes(f.doc(), f.store.ids(), midiRef, copied);
  commit(f.store, pasted);
  const NoteClip& mc = f.Fixture::clip(f.bass, c2->id);
  REQUIRE(mc.notes.size() == 2);
  for (const NoteKey& k : pasted.notes) CHECK(mc.notes.findById(k.id)->pitch.kind() == PitchKind::Key);
  CHECK(mc.notes.findById(pasted.notes[0].id)->pitch == PitchId::fromKey(60));
  CHECK(mc.notes.findById(pasted.notes[1].id)->pitch.key() == 67);  // the member resolved through the pasted anchor
  CHECK(mc.notes.findById(pasted.notes[1].id)->pitch.keyOffsetCents() == doctest::Approx(1.955).epsilon(1e-3));
  CHECK_FALSE(mc.groups);
  // Back into the Hz clip: the keys' identities.
  std::vector<Note> keys(mc.notes.begin(), mc.notes.end());
  const ops::Edit back = *ops::addNotes(f.doc(), f.store.ids(), f.ref, keys);
  commit(f.store, back);
  CHECK(f.byId(back.notes[0].id).pitch == PitchId::fromDegree(0));
  CHECK(f.byId(back.notes[1].id).pitch.kind() == PitchKind::Cents);
  // Records: deleting a note drops its record; a duplicated clip re-points them (an anchored original included).
  f.convert(NoteClipMode::Midi);
  REQUIRE(f.clip().converted);
  const size_t records = f.clip().converted->size();
  commit(f.store, ops::deleteNotes(f.doc(), f.ref, std::vector<NoteKey>{back.notes[0]}));
  CHECK(f.clip().converted->size() == records - 1);
  const ops::Edit dup = *ops::duplicateClips(f.doc(), f.store.ids(), std::vector<ClipRef>{f.ref});
  commit(f.store, dup);
  REQUIRE(dup.clips.size() == 1);
  const NoteClip& d = f.Fixture::clip(f.bass, dup.clips[0].clip);
  CHECK(d.mode == NoteClipMode::Midi);
  REQUIRE(d.converted);
  for (const NoteConverted& w : *d.converted) {
    CHECK(d.notes.findById(w.note) != nullptr);
    if (const NoteId an = noteAnchorOf(w.original); an.valid()) CHECK(d.notes.findById(an) != nullptr);
  }
  commit(f.store, ops::convertClipMode(f.doc(), dup.clips[0], NoteClipMode::Hz));
  const NoteClip& dh = f.Fixture::clip(f.bass, dup.clips[0].clip);
  size_t anchored = 0;
  for (const Note& n : dh.notes)
    if (const NoteId an = noteAnchorOf(n.pitch); an.valid()) {
      CHECK(dh.notes.findById(an) != nullptr);
      ++anchored;
    }
  CHECK(anchored == 1);
  // Consolidate refuses a mix of modes.
  const auto mixed = ops::consolidateClips(f.doc(), f.store.ids(), std::vector<ClipRef>{dup.clips[0], midiRef});
  REQUIRE_FALSE(mixed.ok());
  CHECK(mixed.error().message.find("modes") != std::string::npos);
}

TEST_CASE("clip mode (VP.1): MIDI import as MIDI clips keeps the keys (an absolute-pitch file: key + offset); MIDI "
          "export writes a MIDI clip's own keys (MPE: with the bend to its pitch)") {
  ModeFix f;
  MidiTrack t;
  t.noteOn(0, 0, 61, 100);
  t.noteOff(480, 0, 61);
  t.pitchBend(480, 0, 8192 + 2048);  // +50 ¢
  t.noteOn(480, 0, 64, 90);
  t.noteOff(960, 0, 64);
  MidiFile file;
  file.format = 0;
  file.division = MidiDivision{480, 0, 0};
  file.tracks = {t};
  auto parsed = parseMidiFile(writeMidiFile(file));
  REQUIRE(parsed.ok());
  const MidiNotes notes = resolveNotes(*parsed);
  ops::ImportMidiOptions o;
  o.format = 0;
  o.division = parsed->division;
  o.target = f.lead;
  o.at = 0;
  o.asMidiClip = true;
  commit(f.store, ops::importMidi(f.doc(), f.store.ids(), notes, o));
  const Track& lead = f.track(f.lead);
  const NoteClip* imported = nullptr;
  for (const ClipSlot& s : lead.clips)
    if (s.clip && s.clip->mode == NoteClipMode::Midi) imported = s.clip.get();
  REQUIRE(imported != nullptr);
  std::vector<Note> got(imported->notes.begin(), imported->notes.end());
  REQUIRE(got.size() == 2);
  CHECK(got[0].pitch == PitchId::fromKey(61));
  CHECK(got[1].pitch.key() == 64);
  CHECK(got[1].pitch.keyOffsetCents() == doctest::Approx(50.0).epsilon(1e-3));
  // Export: every mode writes keys 61 and 64; MPE bends the second +50 ¢ above key 64's pitch in the track's map
  // (31-EDO, Keys: key 64 = degree 4 = 154.8 ¢ above C3, so the bend reaches 154.8 + 50 ¢ above key 60's 12-TET).
  const ClipRef ref{f.lead, imported->id};
  for (const MidiExportMode mode : {MidiExportMode::TwelveEdo, MidiExportMode::Degrees, MidiExportMode::Mpe}) {
    CAPTURE(static_cast<int>(mode));
    ExportMidiOptions eo;
    eo.mode = mode;
    auto bytes = exportMidi(f.doc(), std::vector<ClipRef>{ref}, eo);
    REQUIRE(bytes.ok());
    auto back = parseMidiFile(*bytes);
    REQUIRE(back.ok());
    const MidiNotes out = resolveNotes(*back);
    REQUIRE(out.notes.size() == 2);
    CHECK(out.notes[0].key == 61);
    CHECK(out.notes[1].key == 64);
    if (mode == MidiExportMode::Mpe) {
      auto cp = resolveClipPitches(f.doc(), f.lead, imported->id);
      REQUIRE(cp.ok());
      const double want = centsBetween(twelveTetHz(64.0), *cp->notes[1].hz);
      CHECK(std::fabs(out.notes[1].cents - want) < 0.3);  // 14 bits at ±48 semitones
    }
  }
}
