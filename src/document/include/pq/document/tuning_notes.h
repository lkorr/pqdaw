#pragma once

// TW.1 (docs/plans/TW.md 3): what becomes of the notes when a tuning becomes another one.
//
//   Same number of notes per equave   a note keeps its number (hardness, mode, a retuned ratio: the scale morphs).
//   Another number                    each note goes to the nearest pitch of the new tuning, compared as Hz (a changed
//                                     reference counts); of two as near the lower. A pitch that still exists is hit exactly.
//
// A TuningNotes is one SESSION of trying tunings (a window, a drag). Every step is worked out from where the notes were
// when it began, so steps do not add up: 12 → 5 → 31 → 12 ends where it started. It begins anew, from the notes as they
// are, once a change kept the number of notes (they were retuned on purpose), numbers were asked to stay, or the
// document holds another definition than the session wrote (undo, another view). A note that was edited meanwhile starts
// from its new place.
//
// Touched: the Degree notes of every clip that plays in the tuning (effectiveTuningRef; take lanes too) and the written
// Degree identities of JI group members (NoteClip::written). Not touched: Ratio and Cents notes, MIDI clips (they hold
// keys), and the tracks whose instrument picks what it plays by key (picksByKey): another drum would play.
//
//   TuningNotes notes;
//   auto e = notes.change(*store.current(), tuning, def, NotesRule::KeepPitch);
//   if (e && store.dispatch(e->command)) notes.applied(*store.current());
//
// Not RT code (UI thread). A change of the number of notes costs O(notes in the tuning), plus one search of the scale for
// each degree in use; a clip without a Degree note is not copied. Any other change looks at no note.

#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/document/model.h"

namespace pq::doc {

// KeepNumber: every change leaves the notes their numbers.
enum class NotesRule : uint8_t { KeepPitch, KeepNumber };

// How many notes an equave of the tuning has.
int64_t notesPerEquave(const TuningDef& def) noexcept;

// The track's instrument picks what it plays by a note's key (60 + its number, midi_key.h): it has a drum kit (pads with
// a Pad Key, drum_kit.h) or a Sampler in Slice mode.
bool picksByKey(const Project& p, const Track& t);

// What the session's steps have come to, against where its notes began.
struct NotesReport {
  uint32_t notes = 0;     // Degree notes that were looked at (0: the last step touched none)
  uint32_t moved = 0;     // … that sound at another pitch now
  double maxCents = 0.0;  // the largest of these moves
  uint32_t shared = 0;    // … that begin while another note sounds that had another pitch before and has the same one now
};

class TuningNotes {
public:
  // The edit that gives tuning `id` the definition `to`: one batch of SetTuningDef, then what the notes need (UpdateNotes
  // and SetNotesWritten per clip; a take lane is replaced by its new self). A batch of the one SetTuningDef: no note
  // changes. The session goes on only with applied(). Errors: no such tuning, a definition that does not build.
  Result<ops::Edit> change(const Project& now, TuningId id, const TuningDef& to, NotesRule rule,
                           std::string_view label = "Change Tuning");
  // The last change() is in the document `now`.
  void applied(const Project& now);

  // Around the changes of one drag (one gesture of the store). Inside it a change that keeps the number of notes does
  // not begin a new session, and one that comes back to the number the drag began with gives the notes the numbers they
  // had then. A drag that ends with the number it began with, in another definition, is a retuning: a new session.
  void beginGesture(const Project& now, TuningId id);
  void commitGesture(const Project& now);
  void cancelGesture();  // the document is as before the drag

  const NotesReport& report() const noexcept { return state_.report; }

private:
  // A Degree identity (8 bytes: a session has some per note).
  struct Degree {
    int32_t degree = 0, equave = 0;
    friend bool operator==(const Degree&, const Degree&) noexcept = default;
  };
  struct Rec {
    uint32_t note = 0;
    uint32_t base = 0;  // `first` is a degree of bases[base]
    Degree first, last;  // where it began, what the session last wrote
  };
  struct ClipRecs {
    std::vector<Rec> notes, written;  // sorted by note
  };
  struct Base;  // a tuning notes began in
  struct State {
    TuningId tuning;
    std::optional<TuningDef> def;  // what the document held after the last step
    std::vector<std::shared_ptr<const Base>> bases;
    std::unordered_map<uint32_t, ClipRecs> clips;  // by clip id
    NotesReport report;
  };
  enum class Pending : uint8_t { None, Keep, Restart, Replace };
  class Step;

  bool holds(const State& s, TuningId id, const TuningDef& def) const noexcept;

  State state_;
  std::optional<State> gesture_;  // as the open drag began
  Pending pending_ = Pending::None;
  TuningId pendingTuning_;
  State next_;  // Pending::Replace
};

}  // namespace pq::doc
