// VP.1: a note clip in the other mode (pq/document/clip_mode.h).
#include "pq/document/clip_mode.h"

#include <algorithm>
#include <unordered_set>

#include "pq/document/input_map.h"
#include "pq/document/pitch_resolve.h"

namespace pq::doc {

namespace {

Result<InputPitchMapPtr> keyMap(const Project& p, const TrackPath& path, const NoteClip& c) {
  const Track& t = trackAt(p, path);
  return buildInputPitchMap(p, t.id, t.noteInput, nullptr, &c);
}

// Hz → Midi of every note of `c`: out[i] the Key of the i-th note in clip order (its pitch where it starts) and whether
// it was clamped (or did not resolve: key 60).
struct KeyOf {
  tuning::PitchId key;
  bool clamped = false;
};
std::vector<KeyOf> keysOf(const Project& p, const TrackPath& path, const NoteClip& c, const InputPitchMap& map) {
  const ClipPitches cp = resolveClipPitches(p, path, c);
  std::vector<KeyOf> out;
  out.reserve(cp.notes.size());
  for (const NotePitch& np : cp.notes) {
    const std::optional<KeyPitch> k = np.hz ? map.nearestKey(*np.hz) : std::nullopt;
    out.push_back(k ? KeyOf{tuning::PitchId::fromKey(k->key, k->offsetCents), k->clamped} : KeyOf{tuning::PitchId::fromKey(60), true});
  }
  return out;
}

}  // namespace

Result<ClipInMode> clipInMode(const Project& p, const TrackPath& path, const NoteClip& c, NoteClipMode to) {
  ClipInMode out{withNotes(c, c.notes), 0};
  if (c.mode == to) return out;
  Result<InputPitchMapPtr> map = keyMap(p, path, c);
  if (!map) return std::move(map).error();
  std::vector<Note> notes;
  notes.reserve(c.notes.size());
  for (const Note& n : c.notes) notes.push_back(n);
  if (to == NoteClipMode::Midi) {
    const std::vector<KeyOf> keys = keysOf(p, path, c, **map);
    NoteConvertedList converted;
    converted.reserve(notes.size());
    for (size_t i = 0; i < notes.size(); ++i) {
      converted.push_back(NoteConverted{notes[i].id, notes[i].pitch, keys[i].key});
      notes[i].pitch = keys[i].key;
      out.clamped += keys[i].clamped ? 1 : 0;
    }
    std::sort(converted.begin(), converted.end(), [](const NoteConverted& a, const NoteConverted& b) { return a.note < b.note; });
    out.clip.converted = converted.empty() ? nullptr : std::make_shared<const NoteConvertedList>(std::move(converted));
  } else {
    std::vector<NoteId> ids;  // the clip's note ids, sorted: is an original's anchor still a note of the clip?
    ids.reserve(notes.size());
    for (const Note& n : notes) ids.push_back(n.id);
    std::sort(ids.begin(), ids.end());
    for (Note& n : notes) {
      const NoteConverted* w = findNoteConverted(c, n.id);
      const NoteId anchor = w != nullptr ? noteAnchorOf(w->original) : NoteId{};
      if (w != nullptr && w->asKey == n.pitch && (!anchor.valid() || std::binary_search(ids.begin(), ids.end(), anchor)))
        n.pitch = w->original;  // untouched since Hz → Midi: exactly what it was
      else
        n.pitch = (*map)->keyIdentity(n.pitch.key(), n.pitch.keyOffsetCents());
    }
    out.clip.converted = nullptr;
  }
  Result<NoteSeq> seq = NoteSeq::fromNotes(std::move(notes));  // same starts and ids
  if (!seq) return std::move(seq).error();
  out.clip.notes = std::move(seq.value());
  out.clip.mode = to;
  return out;
}

Result<std::vector<Note>> notesForClip(const Project& p, const TrackPath& path, const NoteClip& target,
                                       std::span<const Note> notes, uint32_t* clamped) {
  std::vector<Note> out(notes.begin(), notes.end());
  if (std::ranges::all_of(out, [&](const Note& n) { return pitchFitsMode(n.pitch, target.mode); })) return out;
  Result<InputPitchMapPtr> map = keyMap(p, path, target);
  if (!map) return std::move(map).error();
  if (target.mode == NoteClipMode::Hz) {
    for (Note& n : out)
      if (!pitchFitsMode(n.pitch, target.mode)) n.pitch = (*map)->keyIdentity(n.pitch.key(), n.pitch.keyOffsetCents());
    return out;
  }
  // Into a Midi clip: the notes that are not keys, resolved together with the target's own notes (a note anchored to
  // one of them, or to another given note, resolves through it; the key map gives the keys their pitch). A given note
  // without a usable id of its own — a drawn note, a repeated id, the id of a target note — gets a probe id.
  NoteClip probe;
  probe.tuning = target.tuning;
  probe.mode = NoteClipMode::Midi;
  std::vector<size_t> at;       // the converted notes' indices in `out`
  std::vector<NoteId> probeId;  // and their ids in the probe
  uint32_t next = 1;
  std::unordered_set<uint32_t> seen;
  std::vector<Note> hz;
  hz.reserve(target.notes.size() + out.size());
  for (const Note& n : target.notes) {
    hz.push_back(n);
    seen.insert(n.id.value);
    next = std::max(next, n.id.value + 1);
  }
  for (const Note& n : out) next = std::max(next, n.id.value + 1);
  for (size_t i = 0; i < out.size(); ++i) {
    if (pitchFitsMode(out[i].pitch, target.mode)) continue;
    Note m = out[i];
    if (!m.id.valid() || !seen.insert(m.id.value).second) {
      m.id = NoteId{next++};
      seen.insert(m.id.value);
    }
    at.push_back(i);
    probeId.push_back(m.id);
    hz.push_back(m);
  }
  Result<NoteSeq> seq = NoteSeq::fromNotes(std::move(hz));
  if (!seq) return std::move(seq).error();
  probe.notes = std::move(seq.value());
  probe.curves = target.curves;  // a target note's curve moves where a note anchored to it starts
  const std::vector<KeyOf> keys = keysOf(p, path, probe, **map);
  std::vector<std::pair<NoteId, KeyOf>> byId;  // the probe is in (start, id) order
  byId.reserve(keys.size());
  size_t i = 0;
  for (const Note& n : probe.notes) byId.emplace_back(n.id, keys[i++]);
  std::sort(byId.begin(), byId.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
  for (size_t k = 0; k < at.size(); ++k) {
    const auto it = std::lower_bound(byId.begin(), byId.end(), probeId[k], [](const auto& e, NoteId id) { return e.first < id; });
    const KeyOf got = it != byId.end() && it->first == probeId[k] ? it->second : KeyOf{tuning::PitchId::fromKey(60), true};
    out[at[k]].pitch = got.key;
    if (clamped != nullptr && got.clamped) ++*clamped;
  }
  return out;
}

}  // namespace pq::doc
